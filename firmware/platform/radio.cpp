/*
 * Wi-Fi radio for AWDL; see radio.hpp.
 */
#include "radio.hpp"

#include <atomic>
#include <cstdio>
#include <cstring>

#include "bootloader_random.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/ringbuf.h"
#include "netif.hpp"

namespace c5::radio {

namespace {

const char *TAG = "radio";

constexpr uint8_t kAppleVendor[4] = {0x7f, 0x00, 0x17, 0xf2};

constexpr uint16_t kMdnsPort = 5353;

RingbufHandle_t s_ring;
uint8_t s_channel = 0;                      // the channel listened on
Mac s_mac;
std::atomic<uint32_t> s_action{0}, s_dropped{0}, s_data{0}, s_to_us{0}, s_mdns{0};
std::atomic<uint32_t> s_tx_ok{0}, s_tx_fail{0}, s_tx_refused{0};
struct TxResult {
    uint16_t seq;
    bool ok;
};
QueueHandle_t s_results;                         // TX results of our data frames (TxResult)
Rate s_rate;
bool s_rate_set = false;

bool is_awdl_action(const uint8_t *pl, uint16_t len)
{
    return len >= 40 && pl[0] == 0xd0 && std::memcmp(&pl[24], kAppleVendor, 4) == 0;
}

bool is_awdl_data(const uint8_t *pl, uint16_t len)
{
    return len >= 40 && (pl[0] & 0x0c) == 0x08 &&
           std::memcmp(&pl[16], awdl::kBssid.data(), 6) == 0;
}

// Is this multicast IPv6 packet a UDP datagram to the mDNS port?
bool is_mdns(const uint8_t *ip, size_t len)
{
    return len >= 48 && ip[6] == 17 && (ip[42] << 8 | ip[43]) == kMdnsPort;
}

void queue(const wifi_promiscuous_pkt_t *pkt, uint16_t len, RxKind kind);

// Wi-Fi task context: data to us goes to lwIP; action frames and mDNS queries are copied
// into the ring for the radio task. Returns at once.
void rx_cb(void *buf, wifi_promiscuous_pkt_type_t)
{
    const auto *pkt = static_cast<const wifi_promiscuous_pkt_t *>(buf);
    const uint8_t *pl = pkt->payload;
    const uint16_t len = pkt->rx_ctrl.sig_len;
    if (is_awdl_data(pl, len)) {
        s_data.fetch_add(1, std::memory_order_relaxed);
        const size_t off = awdl::data_ip6_offset(pl, len);
        if (!off) {
            return;
        }
        if (std::memcmp(&pl[4], s_mac.data(), 6) == 0) {
            s_to_us.fetch_add(1, std::memory_order_relaxed);
            Mac src;
            std::memcpy(src.data(), &pl[10], 6);
            netif::input(&pl[off], len - off, src);
        } else if ((pl[4] & 0x01) && is_mdns(&pl[off], len - off)) {
            s_mdns.fetch_add(1, std::memory_order_relaxed);
            queue(pkt, len, RxKind::Mdns);
        }
        return;
    }
    if (is_awdl_action(pl, len)) {
        s_action.fetch_add(1, std::memory_order_relaxed);
        queue(pkt, len, RxKind::Action);
    }
}

void queue(const wifi_promiscuous_pkt_t *pkt, uint16_t len, RxKind kind)
{
    if (len > kMaxFrame) {
        len = kMaxFrame;
    }
    void *item = nullptr;
    if (xRingbufferSendAcquire(s_ring, &item, sizeof(RxFrame) + len, 0) != pdTRUE) {
        s_dropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    RxFrame hdr;
    hdr.rx_ts = pkt->rx_ctrl.timestamp;
    hdr.local_us = esp_timer_get_time();
    hdr.rssi = static_cast<int8_t>(pkt->rx_ctrl.rssi);
    hdr.kind = kind;
    hdr.len = len;
    std::memcpy(item, &hdr, sizeof(hdr));
    std::memcpy(static_cast<uint8_t *>(item) + sizeof(hdr), pkt->payload, len);
    xRingbufferSendComplete(s_ring, item);
}

// Frames sent per PHY rate, as the driver reports it (wifi_phy_rate_t), since the last
// log_rates().
std::atomic<uint32_t> s_rate_count[32];

void tx_done(const esp_80211_tx_info_t *info)
{
    (info->tx_status == WIFI_SEND_SUCCESS ? s_tx_ok : s_tx_fail)
        .fetch_add(1, std::memory_order_relaxed);
    // One of our data frames (awdl::build_data_hdr): pass its AWDL sequence number and
    // result on, so the sending task frees its slot or sends it once more.
    const uint8_t *d = info->data;
    const bool ours = d && d[0] == 0x08 && d[32] == 0x03 && d[33] == 0x04;
    if (ours) {
        const TxResult r = {static_cast<uint16_t>(d[awdl::kDataSeqOffset] |
                                                  d[awdl::kDataSeqOffset + 1] << 8),
                            info->tx_status == WIFI_SEND_SUCCESS};
        xQueueSend(s_results, &r, 0);
    }
    if (static_cast<unsigned>(info->rate) < 32) {
        s_rate_count[info->rate].fetch_add(1, std::memory_order_relaxed);
    }
}

#define TRY(call)                                                                   \
    do {                                                                            \
        esp_err_t err_ = (call);                                                    \
        if (err_ != ESP_OK) {                                                       \
            ESP_LOGE(TAG, "%s: %s", #call, esp_err_to_name(err_));                  \
            return false;                                                           \
        }                                                                           \
    } while (0)

// Set our address and start the radio in promiscuous mode on channel. The driver takes
// a new MAC only while stopped.
bool start_wifi(const Mac &mac, uint8_t channel)
{
    // The STA never connects: it gives raw TX an interface and makes the chip ACK unicast
    // frames to our address (lessons.md: a soft AP sent deauths instead).
    TRY(esp_wifi_set_mac(WIFI_IF_STA, mac.data()));
    TRY(esp_wifi_start());
    TRY(esp_wifi_set_band_mode(WIFI_BAND_MODE_AUTO));      // only after start (lessons.md)
    TRY(esp_wifi_set_ps(WIFI_PS_NONE));
    TRY(esp_wifi_register_80211_tx_cb(tx_done));
    // Highest power the driver allows (unit 0.25 dBm, 84 = 20 dBm); it applies the
    // country and chip limits itself.
    esp_wifi_set_max_tx_power(84);

    wifi_promiscuous_filter_t filter = {};
    filter.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA;
    TRY(esp_wifi_set_promiscuous_filter(&filter));
    TRY(esp_wifi_set_promiscuous_rx_cb(rx_cb));
    TRY(esp_wifi_set_promiscuous(true));
    TRY(esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE));
    s_channel = channel;
    return true;
}

}  // namespace

Mac random_address()
{
    Mac mac;
    // The radio is off, so its noise cannot feed the generator yet; the bootloader's
    // entropy source can, and must be switched off again before Wi-Fi starts.
    bootloader_random_enable();
    esp_fill_random(mac.data(), mac.size());
    bootloader_random_disable();
    mac[0] = static_cast<uint8_t>((mac[0] | 0x02) & 0xfe);    // locally administered, unicast
    return mac;
}

bool start(const Mac &mac, const char *country, uint8_t channel)
{
    s_mac = mac;
    s_ring = xRingbufferCreate(kRingBytes, RINGBUF_TYPE_NOSPLIT);
    s_results = xQueueCreate(64, sizeof(TxResult));
    if (!s_ring || !s_results) {
        ESP_LOGE(TAG, "no memory for the ring buffer");
        return false;
    }
    TRY(esp_netif_init());
    TRY(esp_event_loop_create_default());
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    TRY(esp_wifi_init(&cfg));
    TRY(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    TRY(esp_wifi_set_mode(WIFI_MODE_STA));
    TRY(esp_wifi_set_country_code(country, false));
    if (!start_wifi(mac, channel)) {
        return false;
    }
    ESP_LOGI(TAG, "listening on channel %u, country %.2s, address %02x:%02x:%02x:%02x:%02x:%02x",
             channel, country, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return true;
}

Mac new_address()
{
    Mac mac;
    esp_fill_random(mac.data(), mac.size());    // the running radio feeds the generator
    mac[0] = static_cast<uint8_t>((mac[0] | 0x02) & 0xfe);
    return mac;
}

bool change_address(const Mac &mac)
{
    TRY(esp_wifi_set_promiscuous(false));
    TRY(esp_wifi_stop());
    s_mac = mac;
    s_rate_set = false;
    if (!start_wifi(mac, s_channel)) {
        return false;
    }
    ESP_LOGI(TAG, "new address %02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3],
             mac[4], mac[5]);
    return true;
}

const RxFrame *receive(uint32_t wait_ms, const uint8_t *&data)
{
    size_t size = 0;
    void *item = xRingbufferReceive(s_ring, &size, pdMS_TO_TICKS(wait_ms));
    if (!item) {
        return nullptr;
    }
    const auto *frame = static_cast<const RxFrame *>(item);
    data = static_cast<const uint8_t *>(item) + sizeof(RxFrame);
    return frame;
}

void release(const RxFrame *frame)
{
    vRingbufferReturnItem(s_ring, const_cast<RxFrame *>(frame));
}

bool set_country(const char *country)
{
    TRY(esp_wifi_set_country_code(country, false));
    esp_wifi_set_max_tx_power(84);
    return true;
}

bool set_channel(uint8_t channel)
{
    TRY(esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE));
    s_channel = channel;
    s_rate_set = false;                         // MIFs use another mode on the other band
    ESP_LOGW(TAG, "channel %u", channel);
    return true;
}

bool hop(uint8_t channel)
{
    TRY(esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE));
    if ((channel > 14) != (s_channel > 14)) {
        s_rate_set = false;                     // MIFs use another mode on the other band
    }
    s_channel = channel;
    return true;
}

bool send(const uint8_t *frame, size_t len, Rate rate)
{
    // The rate is a driver setting, so it changes only when the kind of frame changes.
    if (!s_rate_set || rate != s_rate) {
        wifi_tx_rate_config_t cfg = {};
        if (rate == Rate::Mif) {
            // 6 Mbit/s OFDM: 802.11a on 5 GHz, 802.11g on 2.4 GHz
            cfg.phymode = s_channel > 14 ? WIFI_PHY_MODE_11A : WIFI_PHY_MODE_11G;
            cfg.rate = WIFI_PHY_RATE_6M;
        } else {
            cfg.phymode = WIFI_PHY_MODE_HT20;
            cfg.rate = WIFI_PHY_RATE_MCS4_LGI;
        }
        const esp_err_t err = esp_wifi_config_80211_tx(WIFI_IF_STA, &cfg);
        if (err == ESP_OK) {
            s_rate = rate;
            s_rate_set = true;
        } else {
            static int64_t logged_us = 0;       // at most once a second
            if (const int64_t now = esp_timer_get_time(); now - logged_us > 1'000'000) {
                logged_us = now;
                ESP_LOGW(TAG, "transmit rate %d not set: %s", static_cast<int>(cfg.rate),
                         esp_err_to_name(err));
            }
        }
    }
    if (esp_wifi_80211_tx(WIFI_IF_STA, frame, static_cast<int>(len), true) != ESP_OK) {
        s_tx_refused.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    return true;
}

bool next_result(uint16_t &seq, bool &ok)
{
    TxResult r;
    if (xQueueReceive(s_results, &r, 0) != pdTRUE) {
        return false;
    }
    seq = r.seq;
    ok = r.ok;
    return true;
}

void log_rates()
{
    char line[160];
    int n = 0;
    for (unsigned r = 0; r < 32 && n < static_cast<int>(sizeof(line)) - 16; r++) {
        if (const uint32_t c = s_rate_count[r].exchange(0, std::memory_order_relaxed)) {
            n += std::snprintf(line + n, sizeof(line) - n, " 0x%02x:%lu", r,
                               static_cast<unsigned long>(c));
        }
    }
    if (n) {
        ESP_LOGI(TAG, "tx rates (rate:frames)%s", line);
    }
}

Stats stats()
{
    constexpr auto r = std::memory_order_relaxed;
    return Stats{s_action.load(r), s_dropped.load(r), s_data.load(r), s_to_us.load(r),
                 s_mdns.load(r),   s_tx_ok.load(r),   s_tx_fail.load(r), s_tx_refused.load(r)};
}

}  // namespace c5::radio
