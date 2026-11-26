/*
 * Connection task; see connections.hpp. It also accepts Apple devices on the AirDrop port
 * and passes receiver list and radio state from the radio task on to the PC.
 *
 * One select() waits for USB input and for the sockets together, so neither waits for a
 * timeout while the other has data.
 * Data from the PC is queued per connection and written to the non-blocking socket when it
 * has room; credit goes back to the PC only for bytes the socket took, so the credit rule
 * keeps the queue within the connection's window (link_session.hpp). A queue that makes no progress for
 * kStallUs ends the connection. TCP retransmissions pause for 1.5 s and longer on a lossy
 * link; a blocking send with a 1 s limit ended transfers there (lessons.md). Sockets are
 * read only as far as the PC has granted credit, so lwIP's TCP window closes towards the
 * peer instead of data piling up on the stick.
 */
#include "connections.hpp"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <fcntl.h>
#include <unistd.h>

#include "ble.hpp"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "sdkconfig.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "link_codec.hpp"
#include "link_session.hpp"
#include "messages.hpp"
#include "lwip/sockets.h"
#include "netif.hpp"
#include "radio.hpp"
#include "store.hpp"
#include "usb.hpp"

namespace c5::connections {

namespace {

using link::ConnId;
using link::ConnResult;

const char *TAG = "conn";

constexpr uint32_t kUsbSendTimeoutMs = 500;
constexpr int64_t kConnectTimeoutUs = 5'000'000;
// Queued data that the socket takes none of for this long: Timeout. Longer than the
// PC's 10 s wait for credit, so the PC decides first.
constexpr int64_t kStallUs = 15'000'000;
// Longest wait for USB or socket input; only the time limits need the loop sooner.
constexpr int kWaitMs = 10;
constexpr int kReadsPerPass = 8;                // socket reads per select(), see read_socket

struct Sock {
    int fd = -1;
    ConnId id = 0;
    bool connecting = false;
    int64_t deadline = 0;
    bool failed = false;                        // conn_open failed at once; report it
    bool shut = false;                          // the PC sent Done: shut down once queue is empty
    uint32_t queued = 0;                        // bytes in queue not yet taken by the socket
    int64_t stall_since = 0;                    // last progress while queued > 0
    // kRxWindow bytes, taken from the heap with the first data from the PC, and
    // kRxWindowBulk once the connection gets that window: six fixed queues cost the C5 the
    // heap its Wi-Fi driver needs to transmit (lessons.md).
    uint8_t *queue = nullptr;
    uint32_t capacity = 0;

    void clear()
    {
        std::free(queue);
        *this = Sock{};
    }
};

class StickImpl final : public link::Stick {
public:
    void send(const uint8_t *frame, size_t len) override
    {
        if (tx_failed) {
            return;                             // the session ends after this pass
        }
        const int64_t t0 = esp_timer_get_time();
        if (!usb::send(frame, len, kUsbSendTimeoutMs)) {
            tx_failed = true;
        }
        usb_send_us += esp_timer_get_time() - t0;
    }

    void session_changed(bool active) override
    {
        if (!active) {
            log_lowest = link::LogLevel::Warning;
        }
        usb::set_log(active, log_lowest);
        session_active = active;
        update_ready();
        if (active) {
            messages::request_snapshot();
        }
        ESP_LOGW(TAG, "session %s", active ? "started" : "ended");
    }

    // Transmit only while a PC program has a session and has set a country (plan, M4).
    void update_ready()
    {
        char cc[3];
        messages::set_ready(session_active && store::country(cc));
    }

    link::HelloReply board() override;
    void conn_open(ConnId id, const link::Ipv6 &addr, uint16_t port) override;
    ConnResult conn_write(ConnId id, const uint8_t *data, size_t len) override;
    void conn_shutdown(ConnId id) override;
    void conn_close(ConnId id) override;
    void set_setting(const link::Set &req, link::Value &answer) override;
    void get_setting(const link::Get &req, link::Value &answer) override;
    size_t stats(uint8_t areas, uint8_t *out, size_t cap) override;

    void log_level(link::LogLevel lowest) override
    {
        log_lowest = lowest;
        usb::set_log(true, lowest);
    }

    // The radio task sends the BLE wake, after a new AWDL address when no connection is
    // open: a Mac took no address back as a peer that it had served shortly before
    // (lessons.md).
    void wake() override
    {
        bool open = false;
        for (const Sock &s : socks) {
            open |= s.fd >= 0;
        }
        messages::request_wake(!open);
        // Connects the PC sends right after the wake must not meet the radio while it
        // restarts with the new address (they failed with EHOSTUNREACH).
        for (int i = 0; i < 50 && !messages::is_wake_done(); i++) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }

    void reboot() override
    {
        esp_restart();
    }

    Sock *find(ConnId id)
    {
        for (Sock &s : socks) {
            if (s.fd >= 0 && s.id == id) {
                return &s;
            }
        }
        return nullptr;
    }

    awdl::Mac mac{};
    bool tx_failed = false;
    bool session_active = false;
    // time and byte counters for the statistics
    uint32_t loops = 0;
    int64_t select_us = 0, usb_send_us = 0, write_us = 0;
    uint32_t bytes_to_pc = 0, bytes_from_pc = 0;
    link::LogLevel log_lowest = link::LogLevel::Warning;
    Sock socks[link::kMaxConns];
};

StickImpl s_stick;
link::Session s_session(s_stick);
int s_listen = -1;                              // AirDrop port, for Apple devices
link::FrameReceiver s_rx;
uint8_t s_buf[link::kMaxData];

link::ResetReason map_reset(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON:
        return link::ResetReason::PowerOn;
    case ESP_RST_SW:
        return link::ResetReason::Software;
    case ESP_RST_PANIC:
        return link::ResetReason::Panic;
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:
        return link::ResetReason::Watchdog;
    case ESP_RST_BROWNOUT:
        return link::ResetReason::Brownout;
    default:
        return link::ResetReason::Other;
    }
}

link::HelloReply StickImpl::board()
{
    link::HelloReply r;
    unsigned v[3] = {0, 0, 0};
    std::sscanf(esp_app_get_description()->version, "%u.%u.%u", &v[0], &v[1], &v[2]);
    r.firmware = {static_cast<uint8_t>(v[0]), static_cast<uint8_t>(v[1]),
                  static_cast<uint8_t>(v[2])};
#if CONFIG_SPIRAM
#endif
    uint32_t flash = 0;
    esp_flash_get_size(nullptr, &flash);
    r.flash_mb = static_cast<uint8_t>(flash >> 20);
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    r.chip_revision = chip.revision;
    r.awdl_mac = mac;
    r.reset_reason = map_reset(esp_reset_reason());
    return r;
}

Sock *free_sock()
{
    for (Sock &c : s_stick.socks) {
        if (c.fd < 0 && !c.failed) {
            return &c;
        }
    }
    return nullptr;
}

void StickImpl::conn_open(ConnId id, const link::Ipv6 &addr, uint16_t port)
{
    Sock *s = free_sock();
    if (!s) {
        return;                                 // cannot happen: the session counts slots
    }
    s->clear();
    s->id = id;
    s->deadline = esp_timer_get_time() + kConnectTimeoutUs;
    sockaddr_in6 sa = {};
    sa.sin6_family = AF_INET6;
    sa.sin6_port = htons(port);
    std::memcpy(&sa.sin6_addr, addr.data(), 16);
    if (addr[0] == 0xfe && (addr[1] & 0xc0) == 0x80) {
        sa.sin6_scope_id = netif::index();      // link-local: the AWDL interface
    }
    const int fd = socket(AF_INET6, SOCK_STREAM, 0);
    if (fd < 0) {
        ESP_LOGW(TAG, "connect: no socket (errno %d)", errno);
        s->failed = true;
        return;
    }
    fcntl(fd, F_SETFL, O_NONBLOCK);
    s->fd = fd;
    if (connect(fd, reinterpret_cast<sockaddr *>(&sa), sizeof(sa)) != 0 &&
        errno != EINPROGRESS) {
        ESP_LOGW(TAG, "connect to port %u failed (errno %d)", port, errno);
        close(fd);
        s->fd = -1;
        s->failed = true;
        return;
    }
    s->connecting = true;                       // reported when the socket is writable
}

ConnResult StickImpl::conn_write(ConnId id, const uint8_t *data, size_t len)
{
    Sock *s = find(id);
    if (!s) {
        return ConnResult::Unreachable;
    }
    if (s->queued + len > link::kRxWindowBulk) {
        return ConnResult::ProtocolViolation;   // cannot happen: the credit rule limits it
    }
    if (s->queued + len > s->capacity) {
        const uint32_t cap = s->queued + len > link::kRxWindow ? link::kRxWindowBulk
                                                                : link::kRxWindow;
        auto *q = static_cast<uint8_t *>(std::realloc(s->queue, cap));
        if (!q) {
            return ConnResult::Unreachable;
        }
        s->queue = q;
        s->capacity = cap;
    }
    if (s->queued == 0) {
        s->stall_since = esp_timer_get_time();
    }
    std::memcpy(s->queue + s->queued, data, len);
    s->queued += static_cast<uint32_t>(len);
    bytes_from_pc += len;
    return ConnResult::Ok;
}

void StickImpl::conn_shutdown(ConnId id)
{
    if (Sock *s = find(id)) {
        if (s->queued == 0) {
            shutdown(s->fd, SHUT_WR);
        } else {
            s->shut = true;                     // write_socket shuts down after the queue
        }
    }
}

void StickImpl::conn_close(ConnId id)
{
    for (Sock &s : socks) {
        if (s.id == id && (s.fd >= 0 || s.failed)) {
            if (s.fd >= 0) {
                close(s.fd);
            }
            s.clear();
        }
    }
}

void StickImpl::set_setting(const link::Set &req, link::Value &answer)
{
    if (req.key == link::SettingKey::Channel) {
        uint8_t opclass;
        if (req.len != 1 || !awdl::channel_opclass(req.value[0], opclass)) {
            answer.result = link::SettingResult::BadValue;
            return;
        }
        messages::set_channel(req.value[0]);
        answer.result = link::SettingResult::Ok;
        answer.len = 1;
        answer.value[0] = req.value[0];
        return;
    }
    if (req.key == link::SettingKey::Led) {
        if (req.len != 1 || req.value[0] > static_cast<uint8_t>(link::LedMode::On)) {
            answer.result = link::SettingResult::BadValue;
            return;
        }
        messages::set_led(static_cast<link::LedMode>(req.value[0]));
        answer.result = link::SettingResult::Ok;
        answer.len = 1;
        answer.value[0] = req.value[0];
        return;
    }
    if (req.key == link::SettingKey::LedPin) {
        const uint8_t pin = req.len == 1 ? req.value[0] : 0;
        if (req.len != 1 || (pin != link::kNoLedPin && !link::led_pin_allowed(pin)) ||
            !store::set_led_pin(pin)) {
            answer.result = link::SettingResult::BadValue;
            return;
        }
        messages::set_led_pin(pin);
        answer.result = link::SettingResult::Ok;
        answer.len = 1;
        answer.value[0] = pin;
        return;
    }
    if (req.key != link::SettingKey::Country) {
        answer.result = link::SettingResult::UnknownKey;
        return;
    }
    const bool letters = req.len == 2 && req.value[0] >= 'A' && req.value[0] <= 'Z' &&
                         req.value[1] >= 'A' && req.value[1] <= 'Z';
    char cc[3] = {static_cast<char>(req.value[0]), static_cast<char>(req.value[1]), 0};
    if (!letters || !store::set_country(cc) || !radio::set_country(cc)) {
        answer.result = link::SettingResult::BadValue;
        return;
    }
    update_ready();
    answer.result = link::SettingResult::Ok;
    answer.len = 2;
    answer.value[0] = req.value[0];
    answer.value[1] = req.value[1];
}

void StickImpl::get_setting(const link::Get &req, link::Value &answer)
{
    if (req.key == link::SettingKey::Channel) {
        answer.result = link::SettingResult::Ok;
        answer.len = 1;
        answer.value[0] = messages::channel();
        return;
    }
    if (req.key == link::SettingKey::Led) {
        answer.result = link::SettingResult::Ok;
        answer.len = 1;
        answer.value[0] = static_cast<uint8_t>(messages::led());
        return;
    }
    if (req.key == link::SettingKey::LedPin) {
        answer.result = link::SettingResult::Ok;
        answer.len = 1;
        answer.value[0] = messages::led_pin();
        return;
    }
    if (req.key != link::SettingKey::Country) {
        answer.result = link::SettingResult::UnknownKey;
        return;
    }
    char cc[3] = "";
    answer.result = link::SettingResult::Ok;
    if (store::country(cc)) {                   // never set: empty value
        answer.len = 2;
        answer.value[0] = static_cast<uint8_t>(cc[0]);
        answer.value[1] = static_cast<uint8_t>(cc[1]);
    }
}

size_t StickImpl::stats(uint8_t areas, uint8_t *out, size_t cap)
{
    using link::StatKey;
    using link::StatsArea;
    size_t n = 0;
    if (areas & static_cast<uint8_t>(StatsArea::Radio)) {
        const radio::Stats r = radio::stats();
        n = link::put_stat(out, n, cap, StatKey::RxAction, r.action);
        n = link::put_stat(out, n, cap, StatKey::RxDropped, r.dropped);
        n = link::put_stat(out, n, cap, StatKey::RxData, r.data);
        n = link::put_stat(out, n, cap, StatKey::RxToUs, r.to_us);
        n = link::put_stat(out, n, cap, StatKey::RxMdns, r.mdns);
        n = link::put_stat(out, n, cap, StatKey::TxOk, r.tx_ok);
        n = link::put_stat(out, n, cap, StatKey::TxFail, r.tx_fail);
        n = link::put_stat(out, n, cap, StatKey::TxRefused, r.tx_refused);
        n = link::put_stat(out, n, cap, StatKey::TxMifs, messages::counters().mifs.load());
        n = link::put_stat(out, n, cap, StatKey::MdnsReplies,
                           messages::counters().mdns_replies.load());
        n = link::put_stat(out, n, cap, StatKey::NetTxDropped, netif::dropped());
        n = link::put_stat(out, n, cap, StatKey::NetRxLost, netif::rx_lost());
    }
    if (areas & static_cast<uint8_t>(StatsArea::Memory)) {
        n = link::put_stat(out, n, cap, StatKey::HeapFree,
                           heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        n = link::put_stat(out, n, cap, StatKey::HeapMin,
                           heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
        n = link::put_stat(out, n, cap, StatKey::HeapLargest,
                           heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    }
    if (areas & static_cast<uint8_t>(StatsArea::Cpu)) {
        n = link::put_stat(out, n, cap, StatKey::UptimeMs,
                           static_cast<uint32_t>(esp_timer_get_time() / 1000));
        static TaskStatus_t tasks[24];
        const UBaseType_t count = uxTaskGetSystemState(tasks, 24, nullptr);
        auto run_time = [&](const char *name) -> uint32_t {
            for (UBaseType_t i = 0; i < count; i++) {
                if (std::strncmp(tasks[i].pcTaskName, name, std::strlen(name)) == 0) {
                    return static_cast<uint32_t>(tasks[i].ulRunTimeCounter);
                }
            }
            return 0;
        };
        n = link::put_stat(out, n, cap, StatKey::IdleUs, run_time("IDLE"));
        n = link::put_stat(out, n, cap, StatKey::RadioTaskUs, run_time("radio"));
        n = link::put_stat(out, n, cap, StatKey::ConnTaskUs, run_time("conn"));
        n = link::put_stat(out, n, cap, StatKey::TcpipTaskUs, run_time("tcpip"));
        n = link::put_stat(out, n, cap, StatKey::WifiTaskUs, run_time("wifi"));
    }
    if (areas & static_cast<uint8_t>(StatsArea::Link)) {
        n = link::put_stat(out, n, cap, StatKey::UsbTimeouts, usb::timeouts());
        n = link::put_stat(out, n, cap, StatKey::Loops, loops);
        n = link::put_stat(out, n, cap, StatKey::SelectMs, static_cast<uint32_t>(select_us / 1000));
        n = link::put_stat(out, n, cap, StatKey::UsbSendMs,
                           static_cast<uint32_t>(usb_send_us / 1000));
        n = link::put_stat(out, n, cap, StatKey::SocketWriteMs,
                           static_cast<uint32_t>(write_us / 1000));
        n = link::put_stat(out, n, cap, StatKey::BytesToPc, bytes_to_pc);
        n = link::put_stat(out, n, cap, StatKey::BytesFromPc, bytes_from_pc);
    }
    return n;
}

ConnResult connect_error(int err)
{
    switch (err) {
    case ECONNREFUSED:
        return ConnResult::Refused;
    case ETIMEDOUT:
        return ConnResult::Timeout;
    default:
        return ConnResult::Unreachable;
    }
}

// Pass what a readable socket holds to the PC, as far as the PC's credit allows, in up to
// kReadsPerPass blocks. One select() through the VFS costs more CPU than the data it
// reports; with one block per pass the task used 31 % CPU for 570 KB/s.
void read_socket(Sock &s)
{
    const ConnId id = s.id;
    for (int i = 0; i < kReadsPerPass; i++) {
        const uint32_t room = s_session.may_read(id);
        if (room == 0 || s.fd < 0 || s.id != id) {
            return;                             // no credit, or the connection ended
        }
        const int n = recv(s.fd, s_buf, room < sizeof(s_buf) ? room : sizeof(s_buf),
                           MSG_DONTWAIT);
        if (n > 0) {
            s_stick.bytes_to_pc += static_cast<uint32_t>(n);
            s_session.from_peer(id, s_buf, static_cast<size_t>(n));
            continue;
        }
        if (n == 0) {
            s_session.from_peer(id, nullptr, 0);
        } else if (errno != EAGAIN && errno != EWOULDBLOCK) {
            s_session.peer_failed(id, ConnResult::Unreachable);
        }
        return;
    }
}

// Write as much of the queue as the socket takes and grant it back to the PC.
void write_socket(Sock &s, int64_t now)
{
    const int64_t t0 = esp_timer_get_time();
    const int w = ::send(s.fd, s.queue, s.queued, MSG_DONTWAIT);
    s_stick.write_us += esp_timer_get_time() - t0;
    if (w < 0) {
        if (errno != EAGAIN && errno != EWOULDBLOCK) {
            s_session.peer_failed(s.id, ConnResult::Unreachable);
        }
        return;
    }
    s.queued -= static_cast<uint32_t>(w);
    std::memmove(s.queue, s.queue + w, s.queued);
    s.stall_since = now;
    if (s.queued == 0 && s.shut) {
        shutdown(s.fd, SHUT_WR);
        s.shut = false;
    }
    s_session.written(s.id, static_cast<uint32_t>(w));
}

// An Apple device connected: give it a number and tell the PC, or close it when there is
// no session or no free slot.
void accept_incoming()
{
    sockaddr_in6 peer = {};
    socklen_t plen = sizeof(peer);
    const int fd = accept(s_listen, reinterpret_cast<sockaddr *>(&peer), &plen);
    if (fd < 0) {
        return;
    }
    link::Ipv6 addr;
    std::memcpy(addr.data(), &peer.sin6_addr, 16);
    awdl::Mac mac{};
    netif::mac_for(addr.data(), mac);
    Sock *s = free_sock();
    const ConnId id = s ? s_session.incoming(addr, mac) : 0;
    if (!id) {
        close(fd);
        return;
    }
    s->clear();
    s->fd = fd;
    s->id = id;
    fcntl(fd, F_SETFL, O_NONBLOCK);
}

// Wait until USB input, an incoming connection or a socket is ready, at most kWaitMs;
// finish connects and read sockets as far as the PC's credit allows.
void serve_sockets(int64_t now)
{
    fd_set rf, wf;
    FD_ZERO(&rf);
    FD_ZERO(&wf);
    const int usb_fd = usb::select_fd();
    FD_SET(usb_fd, &rf);
    int maxfd = usb_fd;
    if (s_listen >= 0) {
        FD_SET(s_listen, &rf);
        maxfd = s_listen > maxfd ? s_listen : maxfd;
    }
    for (Sock &s : s_stick.socks) {
        if (s.failed) {
            s.failed = false;
            s_session.opened(s.id, ConnResult::Unreachable);
            continue;
        }
        if (s.fd < 0) {
            continue;
        }
        if (s.connecting && now > s.deadline) {
            s_session.opened(s.id, ConnResult::Timeout);
            continue;
        }
        if (s.queued > 0 && now - s.stall_since > kStallUs) {
            s_session.peer_failed(s.id, ConnResult::Timeout);
            continue;
        }
        const bool want_read = !s.connecting && s_session.may_read(s.id) > 0;
        const bool want_write = s.connecting || s.queued > 0;
        if (want_read) {
            FD_SET(s.fd, &rf);
        }
        if (want_write) {
            FD_SET(s.fd, &wf);
        }
        if (!want_read && !want_write) {
            continue;
        }
        maxfd = s.fd > maxfd ? s.fd : maxfd;
    }
    timeval tv = {0, kWaitMs * 1000};
    const int64_t t0 = esp_timer_get_time();
    const int ready = select(maxfd + 1, &rf, &wf, nullptr, &tv);
    s_stick.select_us += esp_timer_get_time() - t0;
    if (ready <= 0) {
        return;
    }
    if (s_listen >= 0 && FD_ISSET(s_listen, &rf)) {
        accept_incoming();
    }
    for (Sock &s : s_stick.socks) {
        if (s.fd < 0) {
            continue;
        }
        const ConnId id = s.id;
        if (s.connecting && FD_ISSET(s.fd, &wf)) {
            int err = 0;
            socklen_t elen = sizeof(err);
            getsockopt(s.fd, SOL_SOCKET, SO_ERROR, &err, &elen);
            if (err == 0) {
                s.connecting = false;           // the socket stays non-blocking
            } else {
                ESP_LOGW(TAG, "connect failed (error %d)", err);
            }
            s_session.opened(id, err == 0 ? ConnResult::Ok : connect_error(err));
            continue;
        }
        if (s.queued > 0 && FD_ISSET(s.fd, &wf)) {
            write_socket(s, now);
        }
        if (s.fd >= 0 && s.id == id && FD_ISSET(s.fd, &rf)) {
            read_socket(s);
        }
    }
}

void listen_airdrop()
{
    s_listen = socket(AF_INET6, SOCK_STREAM, 0);
    sockaddr_in6 sa = {};
    sa.sin6_family = AF_INET6;
    sa.sin6_port = htons(awdl::kAirdropPort);
    if (s_listen < 0 || bind(s_listen, reinterpret_cast<sockaddr *>(&sa), sizeof(sa)) != 0 ||
        listen(s_listen, 4) != 0) {
        ESP_LOGE(TAG, "cannot listen on port %u", awdl::kAirdropPort);
        if (s_listen >= 0) {
            close(s_listen);
        }
        s_listen = -1;
    }
}

void task(void *)
{
    static uint8_t in[512];
    listen_airdrop();
    while (true) {
        size_t n;
        while ((n = usb::read(in, sizeof(in))) > 0) {
            s_rx.feed(in, n, s_session);
        }
        const int64_t now = esp_timer_get_time();
        s_stick.loops++;
        s_session.poll(now);
        if (s_stick.tx_failed) {
            s_stick.tx_failed = false;
            s_session.drop();                   // the PC does not take frames any more
        }
        link::Receivers receivers;
        if (messages::take(receivers)) {
            s_session.report(receivers);
        }
        link::RadioState state;
        if (messages::take(state)) {
            s_session.report(state);
        }
        serve_sockets(now);
    }
}

}  // namespace

void start(const awdl::Mac &mac)
{
    s_stick.mac = mac;
    xTaskCreate(task, "conn", 6144, nullptr, 5, nullptr);
}

}  // namespace c5::connections
