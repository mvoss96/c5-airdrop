/*
 * Firmware: the stick starts, picks a random address and follows the AWDL meshes in
 * range. It transmits (MIFs, TCP data, mDNS answers) only while the connection task says
 * it may: a PC program has a session and has set a country (docs/plan.md, M4). The PC
 * program talks to it over the USB protocol (connections.cpp); the status below reaches
 * it as Info log lines when it asks for them.
 */
#include <array>
#include <cstdio>
#include <cstring>
#include <optional>

#include "awdl_frame.hpp"
#include "awdl_sched.hpp"
#include "awdl_sync.hpp"
#include "ble.hpp"
#include "connections.hpp"
#include "driver/gpio.h"
#include "echo.hpp"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mdns.hpp"
#include "messages.hpp"
#include "netif.hpp"
#include "radio.hpp"
#include "store.hpp"
#include "usb.hpp"

using namespace c5;

namespace {

const char *TAG = "app";

constexpr int64_t kLedHoldUs = 300'000;         // LED stays on this long after a data frame

constexpr int64_t kStatusUs = 2'000'000;
#ifdef CONFIG_C5_CHANNEL_HOP
constexpr bool kChannelHop = true;
#else
constexpr bool kChannelHop = false;
#endif
constexpr int64_t kMdnsGapUs = 100'000;         // at most one mDNS answer per 100 ms
constexpr int kDataBudget = 8;                  // data frames per pass, so MIFs keep their time
// Data frames kept for another attempt, 1.5 KB each; the C5 has less heap. A kept frame is
// not overwritten before its TX result came: with 4 slots overwritten freely, none of 28
// failed frames on the C5 was sent again (lessons.md).
constexpr int kSentKept = 4;
constexpr int kMaxSends = 5;                    // sends per data frame, the first included
// A frame waiting to be sent again keeps its slot this long; new frames wait meanwhile.
// Longer than one AWDL cycle (1.05 s), so it gets the receiver's next visit.
constexpr int64_t kKeepUs = 2'000'000;
// A frame handed to the driver keeps its slot until its TX result, at most this long.
constexpr int64_t kResultUs = 200'000;

// A data frame handed to the driver, kept so it can be sent again when the driver gives
// up on it. TCP repairs a lost segment only after a long timeout when the receiver comes
// by once per AWDL cycle (lessons.md).
struct Sent {
    // first and word aligned: the frame goes to esp_wifi_80211_tx() from here
    alignas(4) uint8_t frame[awdl::kDataHdrLen + netif::kMtu];
    size_t len = 0;                             // 0: slot unused
    uint16_t seq = 0;                           // AWDL sequence number
    uint8_t sends = 0;
    bool again = false;                         // the driver gave up: send once more
    bool waiting = false;                       // with the driver, no TX result yet
    int64_t first_us = 0;                       // first send
    int64_t sent_us = 0;                        // last handed to the driver
    awdl::Mac dst{};
};


// Sends the scheduler's MIFs while transmitting is allowed.
class MifSender : public awdl::MifSink {
public:
    void send_mif(const uint8_t *frame, size_t len) override
    {
        if (messages::ready() && radio::send(frame, len, radio::Rate::Mif)) {
            messages::counters().mifs.fetch_add(1, std::memory_order_relaxed);
        }
    }
};

std::optional<awdl::State> s_state;
MifSender s_sink;
mdns::Ipv6 s_ll;                                // our link-local address
int64_t s_listening_us;
int64_t s_locked_us;
Sent s_sent[kSentKept];
int s_sent_next = 0;
uint32_t s_resent = 0;                          // data frames sent again
uint32_t s_data_sent = 0;                       // data frames handed to the driver

void log_memory(const char *when)
{
    ESP_LOGI(TAG, "%s: internal heap free %u, min %u, largest block %u", when,
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
             static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)));
}

// Channel hopping (CONFIG_C5_CHANNEL_HOP), only on a dual-band chip at home on 44: while
// we send to a peer (TCP ACKs count), its own sequence, so we are where it is in every
// slot; otherwise 44 everywhere. A Mac put five slots on 149 when we announced 149
// (lessons.md).
constexpr int64_t kFollowUs = 1'500'000;
awdl::Mac s_follow{};                           // the peer we last sent data to ...
int64_t s_follow_us = -kFollowUs;               // ... and when

// The peer to follow now, or nullptr.
const awdl::Mac *follow(int64_t now)
{
    return kChannelHop && now - s_follow_us < kFollowUs ? &s_follow : nullptr;
}

void update_sequence(awdl::State &s, int64_t now)
{
    if (!kChannelHop || s.channel() != 44) {
        return;
    }
    awdl::ChannelSeq seq;
    seq.fill(44);
    const awdl::Mac *f = follow(now);
    if (const awdl::Peer *p = f ? s.find_peer(*f) : nullptr) {
        for (int i = 0; i < awdl::kSlots; i++) {
            const uint8_t c = p->chanseq[i];
            seq[i] = c == 6 || c == 44 || c == 149 ? c : 44;
        }
    }
    if (seq != s.sequence()) {
        s.set_sequence(seq);
    }
}

void log_status(int64_t now)
{
    awdl::State &s = *s_state;
    const radio::Stats rs = radio::stats();
    ESP_LOGI(TAG, "%s | rx action %lu dropped %lu data %lu to us %lu mdns %lu lost %lu | tx ok "
             "%lu fail %lu refused %lu dropped %lu resent %lu, MIFs %lu, mDNS answers %lu | "
             "listening at "
             "%lld ms, first lock at %lld ms",
             messages::ready() ? "ready" : "listening", static_cast<unsigned long>(rs.action),
             static_cast<unsigned long>(rs.dropped), static_cast<unsigned long>(rs.data),
             static_cast<unsigned long>(rs.to_us), static_cast<unsigned long>(rs.mdns),
             static_cast<unsigned long>(netif::rx_lost()), static_cast<unsigned long>(rs.tx_ok),
             static_cast<unsigned long>(rs.tx_fail), static_cast<unsigned long>(rs.tx_refused),
             static_cast<unsigned long>(netif::dropped()), static_cast<unsigned long>(s_resent),
             static_cast<unsigned long>(messages::counters().mifs.load()),
             static_cast<unsigned long>(messages::counters().mdns_replies.load()),
             s_listening_us / 1000, s_locked_us / 1000);
    radio::log_rates();
    for (size_t i = 0; i < s.meshes().size(); i++) {
        const awdl::Mesh &m = s.meshes()[i];
        if (!m.used || now - m.last_us > awdl::kPeerTimeoutUs) {
            continue;
        }
        uint32_t phase = 0;
        const bool locked = m.have_aw_base && m.gauge.phase(phase);
        ESP_LOGI(TAG, "  mesh %u master %02x:%02x:%02x:%02x:%02x:%02x lock %d phase %lu mask 0x%04x",
                 static_cast<unsigned>(i), m.master[0], m.master[1], m.master[2], m.master[3],
                 m.master[4], m.master[5], locked, static_cast<unsigned long>(phase),
                 awdl::mesh_mask(s, m, now));
    }
    for (const awdl::Peer &p : s.peers()) {
        if (!p.used || now - p.last_us > awdl::kPeerTimeoutUs) {
            continue;
        }
        char seq[3 * awdl::kSlots + 1];
        size_t pos = 0;
        for (uint8_t c : p.chanseq) {
            pos += static_cast<size_t>(
                std::snprintf(seq + pos, sizeof(seq) - pos, c ? "%u " : "- ", c));
        }
        ESP_LOGI(TAG, "  %02x:%02x:%02x:%02x:%02x:%02x %-14.14s rssi %d ver %02x/%u %s master "
                 "%02x%02x seq %s",
                 p.addr[0], p.addr[1], p.addr[2], p.addr[3], p.addr[4], p.addr[5],
                 p.name.data(), p.rssi, p.version, p.devclass, p.airdrop_on ? "AIRDROP" : "-",
                 p.sync_master[4], p.sync_master[5], seq);
        char hex[2 * 48 + 1];
        auto to_hex = [&hex](const uint8_t *d, size_t n) {
            for (size_t i = 0; i < n; i++) {
                std::snprintf(&hex[2 * i], 3, "%02x", d[i]);
            }
            hex[2 * n] = 0;
            return hex;
        };
        ESP_LOGI(TAG, "    %02x%02x tlvs %08lx sub %02x sync %s", p.addr[4], p.addr[5],
                 static_cast<unsigned long>(p.tlv_types), p.subtypes,
                 to_hex(p.sync.data(), p.sync_len));
    }
    log_memory("memory");
}

// Log once when the first mesh's phase is locked.
void note_first_lock(int64_t now)
{
    if (s_locked_us) {
        return;
    }
    for (const awdl::Mesh &m : s_state->meshes()) {
        uint32_t phase;
        if (m.used && m.have_aw_base && m.gauge.phase(phase)) {
            s_locked_us = now;
            ESP_LOGI(TAG, "first mesh locked %lld ms after start, %lld ms after listening",
                     now / 1000, (now - s_listening_us) / 1000);
            return;
        }
    }
}

// Take the TX results: free the slots of acknowledged frames, mark the ones the driver
// gave up on for another send.
void take_results()
{
    uint16_t seq;
    bool ok;
    while (radio::next_result(seq, ok)) {
        for (Sent &x : s_sent) {
            if (x.len && x.seq == seq) {
                x.waiting = false;
                x.again = !ok && x.sends < kMaxSends;
            }
        }
    }
}

// A kept frame to send again whose receiver listens now, or nullptr.
Sent *resend_now(awdl::State &s)
{
    for (Sent &x : s_sent) {
        if (x.again && awdl::may_send(s, x.dst)) {
            return &x;
        }
    }
    return nullptr;
}

// Send queued IPv6 packets whose receiver listens now, frames the driver gave up on
// first. First in, first out: a packet waiting for its receiver's slot holds back the
// ones behind it. Without permission to transmit the queue is emptied.
void send_data(awdl::State &s)
{
    static netif::Tx pending;
    static bool have_pending = false;
    if (!messages::ready()) {
        if (have_pending) {
            netif::release(pending);
            have_pending = false;
        }
        netif::Tx t;
        while (netif::next_tx(t)) {
            netif::release(t);
        }
        uint16_t seq;
        bool ok;
        while (radio::next_result(seq, ok)) {
        }
        for (Sent &x : s_sent) {
            x.len = 0;
            x.again = false;
            x.waiting = false;
        }
        return;
    }
    take_results();
    for (int budget = kDataBudget; budget > 0; budget--) {
        if (Sent *x = resend_now(s)) {
            if (!radio::send(x->frame, x->len, radio::Rate::Data)) {
                return;                         // try again next pass
            }
            x->again = false;
            x->waiting = true;
            x->sent_us = esp_timer_get_time();
            x->sends++;
            s_resent++;
            s_data_sent++;
            continue;
        }
        if (!have_pending && !netif::next_tx(pending)) {
            return;
        }
        have_pending = true;
        if (!awdl::may_send(s, pending.dst)) {
            return;
        }
        Sent &n = s_sent[s_sent_next];          // overwrites the oldest kept frame
        const int64_t now = esp_timer_get_time();
        if (n.again && now - n.first_us < kKeepUs) {
            return;                             // it still waits to be sent again
        }
        if (n.waiting && now - n.sent_us < kResultUs) {
            return;                             // its TX result has not come yet
        }
        n.len = netif::build(pending, n.frame);
        n.again = false;
        n.waiting = true;
        n.sent_us = now;
        if (!radio::send(n.frame, n.len, radio::Rate::Data)) {
            n.len = 0;
            n.waiting = false;
            return;                             // try again next pass
        }
        n.seq = static_cast<uint16_t>(n.frame[awdl::kDataSeqOffset] |
                                      n.frame[awdl::kDataSeqOffset + 1] << 8);
        n.dst = pending.dst;
        s_follow = pending.dst;
        s_follow_us = now;
        n.sends = 1;
        n.first_us = now;
        s_data_sent++;
        s_sent_next = (s_sent_next + 1) % kSentKept;
        netif::release(pending);                // the driver has copied the frame
        have_pending = false;
    }
}

// Answer an mDNS query about us, unicast to the asker's MAC (lessons.md).
void answer_mdns(const awdl::State &s, const uint8_t *d, size_t len)
{
    static int64_t last_answer = -kMdnsGapUs;
    static uint8_t reply[600];
    const size_t off = awdl::data_ip6_offset(d, len);
    if (!messages::ready() || !off || len < off + 48) {
        return;
    }
    const uint8_t *dns = d + off + 48;          // IPv6 (40) and UDP (8) headers
    if (mdns::classify_query(dns, len - off - 48, s.instance()) != mdns::QueryVerdict::Answer) {
        return;
    }
    const int64_t now = esp_timer_get_time();
    if (now - last_answer < kMdnsGapUs) {
        return;
    }
    last_answer = now;
    const size_t n = mdns::build_reply(reply, sizeof(reply), s_ll, s.instance(), awdl::kAirdropPort);
    awdl::Mac src;
    std::memcpy(src.data(), &d[10], 6);
    if (n) {
        netif::send_ip6(src, reply, n);
        messages::counters().mdns_replies.fetch_add(1, std::memory_order_relaxed);
    }
}

// Light the LED as the PC program chose: off, while data frames go to or come from a
// peer, or always; an active-low LED gets the inverted level. A pin no longer used for it
// goes back to its reset state.
void update_led(int64_t now)
{
    static uint32_t last_count = 0;
    static int64_t last_us = -kLedHoldUs;
    static bool on = false;
    static uint8_t setting = link::kNoLedPin;
    static gpio_num_t pin = GPIO_NUM_NC;
    static uint32_t off_level = 0;
    if (const uint8_t want = messages::led_pin(); want != setting) {
        if (pin != GPIO_NUM_NC) {
            gpio_reset_pin(pin);
        }
        setting = want;
        pin = setting == link::kNoLedPin ? GPIO_NUM_NC : static_cast<gpio_num_t>(link::led_gpio(setting));
        off_level = link::led_active_low(setting) ? 1 : 0;
        on = false;
        if (pin != GPIO_NUM_NC) {
            gpio_reset_pin(pin);
            gpio_set_direction(pin, GPIO_MODE_OUTPUT);
            gpio_set_level(pin, off_level);
        }
    }
    if (pin == GPIO_NUM_NC) {
        return;
    }
    const uint32_t count = radio::stats().to_us + s_data_sent;
    if (count != last_count) {
        last_count = count;
        last_us = now;
    }
    const link::LedMode mode = messages::led();
    const bool want = mode == link::LedMode::On ||
                      (mode == link::LedMode::Traffic && now - last_us < kLedHoldUs);
    if (want != on) {
        on = want;
        gpio_set_level(pin, on ? off_level ^ 1 : off_level);
    }
}

// Tell the connection task about receivers and radio state when they change, or when it
// asks again.
void report(awdl::State &s, int64_t now, bool receivers_changed)
{
    static link::RadioState last{};
    const bool snapshot = messages::take_snapshot_request();
    if (receivers_changed || snapshot) {
        awdl::Receiver list[link::kMaxReceivers];
        link::Receivers r;
        r.count = static_cast<uint8_t>(s.receivers(list, link::kMaxReceivers));
        for (size_t i = 0; i < r.count; i++) {
            r.list[i].mac = list[i].addr;
            r.list[i].rssi = list[i].rssi;
        }
        messages::post(r);
    }
    link::RadioState st;
    st.mode = messages::ready() ? link::RadioMode::Ready : link::RadioMode::Listening;
    st.channel = s.channel();
    for (const awdl::Peer &p : s.peers()) {
        st.devices += p.used && now - p.last_us <= awdl::kPeerTimeoutUs;
    }
    if (snapshot || st.mode != last.mode || st.devices != last.devices ||
        st.channel != last.channel) {
        last = st;
        ESP_LOGI(TAG, "radio state: %s, channel %u, %u devices",
                 st.mode == link::RadioMode::Ready ? "ready" : "listening", st.channel,
                 st.devices);
        messages::post(st);
    }
}

// A new AWDL address for us: radio, IPv6 interface, the address our mDNS answers name,
// and the MIFs. Only while no connection is open.
void take_new_address(awdl::State &s)
{
    const awdl::Mac mac = radio::new_address();
    if (!radio::change_address(mac)) {
        return;
    }
    netif::set_address(mac);
    s_ll = {0xfe, 0x80, 0, 0, 0, 0, 0, 0, static_cast<uint8_t>(mac[0] ^ 0x02), mac[1], mac[2],
            0xff, 0xfe, mac[3], mac[4], mac[5]};
    s.set_mac(mac);
}

// Takes received frames into the state, runs the scheduler and sends. Priority 10: above
// the connection work, below lwIP (18) and the Wi-Fi driver (lessons.md).
void radio_task(void *)
{
    awdl::State &s = *s_state;
    int64_t next_status = esp_timer_get_time() + kStatusUs;
    while (true) {
        bool changed = false;
        const uint8_t *data = nullptr;
        if (const radio::RxFrame *f = radio::receive(1, data)) {
            if (f->kind == radio::RxKind::Mdns) {
                answer_mdns(s, data, f->len);
            } else {
                awdl::Action a;
                changed = awdl::parse_action(data, f->len, a) &&
                          s.on_action(a, f->rx_ts, f->local_us, f->rssi);
            }
            radio::release(f);
        }
        const int64_t now = esp_timer_get_time();
        const uint8_t want = messages::channel();
        uint8_t opclass;
        if (want != s.channel() && awdl::channel_opclass(want, opclass) &&
            radio::set_channel(want)) {
            s.set_channel(want, opclass);
            s.set_tuned(want);
            update_sequence(s, now);
        }
        bool new_address = false;
        if (messages::take_wake_request(new_address)) {
            if (new_address) {
                take_new_address(s);
            }
            messages::wake_done();
            ble::wake();
        }
        changed |= s.expire(now);
        update_sequence(s, now);
        awdl::sched_tick(s, now, s_sink);
        if (const uint8_t ch = awdl::hop_channel(s, follow(now)); ch != s.tuned() && radio::hop(ch)) {
            s.set_tuned(ch);
        }
        send_data(s);
        update_led(now);
        report(s, now, changed);
        note_first_lock(now);
        if (now >= next_status) {
            next_status = now + kStatusUs;
            log_status(now);
        }
    }
}

}  // namespace

extern "C" void app_main(void)
{
    usb::start();
    messages::init();
    ESP_LOGI(TAG, "c5-airdrop firmware %s", esp_app_get_description()->version);
    store::init();
    if (const uint8_t pin = store::led_pin(); pin != link::kNoLedPin && link::led_setting_allowed(pin)) {
        messages::set_led_pin(pin);         // never set, or unusable: no LED
    }
    char country[3] = "DE";                 // never set: listen where we measured
    store::country(country);
    // 44; the PC program may choose another (plan, decision 7)
    const uint8_t channel = 44;
    uint8_t opclass = 0;
    awdl::channel_opclass(channel, opclass);
    messages::set_channel(channel);
    const awdl::Mac mac = radio::random_address();
    if (!radio::start(mac, country, channel)) {
        return;
    }
    s_listening_us = esp_timer_get_time();
    ESP_LOGI(TAG, "listening %lld ms after start", s_listening_us / 1000);
    netif::start(mac);
    s_ll = {0xfe, 0x80, 0, 0, 0, 0, 0, 0, static_cast<uint8_t>(mac[0] ^ 0x02), mac[1], mac[2],
            0xff, 0xfe, mac[3], mac[4], mac[5]};        // fe80::EUI-64, as netif assigns it
    s_state.emplace(mac, channel, opclass);
    update_sequence(*s_state, esp_timer_get_time());
    xTaskCreate(radio_task, "radio", 6144, nullptr, 10, nullptr);
    ble::start();
    connections::start(mac);
    echo::start();
    log_memory("after start");
}
