// The PC side of the USB protocol: a session with one stick, connections with credit,
// requests, and finding sticks (docs/plan.md, "USB protocol"). Messages, framing and
// credit come from the firmware's code (firmware/core).
#pragma once
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "link_codec.hpp"
#include "link_credit.hpp"
#include "link_msg.hpp"
#include "serial.hpp"

namespace c5::pc {

using namespace std::chrono_literals;
using Millis = std::chrono::milliseconds;

constexpr uint16_t kUsbVid = 0x303A;            // Espressif USB Serial/JTAG, every C5
constexpr uint16_t kUsbPid = 0x1001;
constexpr uint32_t kPcRxWindow = 256 * 1024;    // credit the PC grants each connection
constexpr auto kPingAfter = 1000ms;             // nothing sent for this long: send a ping
constexpr auto kGoneAfter = 3000ms;             // nothing received for this long: stick gone

// The session or a connection failed.
class LinkError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Nothing arrived, or no credit came, within the time given.
class LinkTimeout : public LinkError {
public:
    using LinkError::LinkError;
};

class Link;

// One TCP connection carried over the stick.
class Conn {
public:
    link::ConnId id() const { return id_; }

    // Send all of data, waiting for credit. Throws LinkError on timeout or when closed.
    void send(std::span<const uint8_t> data, Millis timeout = 10s);
    // The bytes received so far, waiting for some; empty once the peer sent Done.
    // Throws LinkError on timeout or when the connection was aborted.
    std::vector<uint8_t> recv(Millis timeout = 10s);
    // No more data from this side.
    void done();
    void abort(link::ConnResult reason = link::ConnResult::Timeout);

    bool closed() const;
    link::ConnResult result() const;

private:
    friend class Link;
    Conn(Link &link, link::ConnId id) : link_(link), id_(id) {}

    Link &link_;
    link::ConnId id_;
    link::Ipv6 addr_{};
    link::TxCredit tx_;
    link::RxCredit rx_credit_;
    std::vector<uint8_t> rx_;
    bool peer_done_ = false;
    bool own_done_ = false;
    bool closed_ = false;
    std::optional<link::ConnResult> result_;    // Connected result, or Abort reason
};                                              // guarded by the Link's mutex

class Link : private link::FrameSink {
public:
    Link(std::string port, std::string program);
    ~Link();
    Link(const Link &) = delete;
    Link &operator=(const Link &) = delete;

    // Open the port and start a session. Throws LinkError.
    link::HelloReply open(Millis timeout = 2s);
    // (Re)start the session on an open port; ends all connections.
    link::HelloReply hello(Millis timeout = 2s);
    // Close the port without telling the stick, like a program that ends.
    void close();

    bool active() const;
    std::string lost() const;                   // why the session ended, if it did
    const link::HelloReply &reply() const { return reply_; }
    const std::string &port() const { return port_; }

    double ping(Millis timeout = 1s);           // round trip in milliseconds
    std::map<link::StatKey, uint32_t> stats(uint8_t areas = 0x0f);
    link::Value set(link::SettingKey key, std::span<const uint8_t> value);
    link::Value get(link::SettingKey key);
    void set_country(std::string_view cc);      // throws if refused
    void set_channel(uint8_t channel);          // throws if refused
    void set_led(link::LedMode mode);           // throws if refused
    void set_led_pin(uint8_t pin);              // throws if refused
    uint8_t led_pin();                          // the stick's LED setting, or link::kNoLedPin
    void set_log_level(link::LogLevel lowest);
    void wake();

    // The next connection an Apple device opened, or nullptr after timeout.
    std::shared_ptr<Conn> accept(Millis timeout);
    std::shared_ptr<Conn> connect(const link::Ipv6 &addr, uint16_t port, Millis timeout = 6s);
    // Abort the connections we opened to addr, also one connect() still waits for; its
    // caller gets a LinkError.
    void abort_to(const link::Ipv6 &addr);

    std::vector<link::ReceiverEntry> receivers() const;
    // Called on the keepalive thread for each log line of the stick, up to 100 ms late;
    // set before open(). It may be slow: the reader thread never waits for it.
    std::function<void(link::LogLevel, std::string_view)> log_sink;

    // For tests: send any frame, and take the next message of a type from the inbox.
    void send_frame(link::MsgType type, std::span<const uint8_t> payload, bool force = false);
    void send_raw(std::span<const uint8_t> bytes, bool force = false);
    std::vector<uint8_t> wait_for(link::MsgType type, Millis timeout = 2s);
    uint64_t pongs() const;
    void set_active_for_test(bool active);
    size_t inbox_size() const;
    void clear_inbox();

private:
    friend class Conn;

    template <class M>
    void send_msg(const M &m, bool force = false)
    {
        uint8_t payload[link::kMaxPayload];
        send_frame(M::kType, {payload, link::encode(m, payload)}, force);
    }
    void on_frame(link::MsgType type, const uint8_t *payload, size_t len) override;
    void on_corrupted() override;
    void handle(link::MsgType type, const uint8_t *p, size_t n);
    void end(const std::string &reason);
    void close_conn(Conn &c, link::ConnResult reason);
    void read_loop();
    void keepalive_loop();

    std::string port_;
    std::string program_;
    SerialPort serial_;
    link::FrameReceiver frames_;

    mutable std::mutex mu_;                     // guards everything below
    std::condition_variable cv_;
    std::map<link::ConnId, std::shared_ptr<Conn>> conns_;
    std::vector<std::shared_ptr<Conn>> incoming_;
    std::vector<std::pair<link::MsgType, std::vector<uint8_t>>> inbox_;
    std::vector<link::ReceiverEntry> receivers_;
    link::HelloReply reply_{};
    bool have_reply_ = false;
    bool active_ = false;
    std::string lost_;
    uint64_t pongs_ = 0;
    uint16_t next_conn_ = 1;
    std::chrono::steady_clock::time_point last_rx_, last_tx_;
    uint32_t data_read_ = 0;                    // Data bytes read in this session
    uint32_t data_confirmed_ = 0;               // of these, confirmed to the stick (Received)
    // Frames the reader thread sends after releasing the mutex; log lines the keepalive
    // thread hands to log_sink.
    std::vector<std::vector<uint8_t>> pending_tx_;
    std::vector<std::pair<link::LogLevel, std::string>> pending_logs_;

    std::mutex write_mu_;
    std::mutex request_mu_;                     // one request with an answer at a time
    bool stop_ = false;
    std::thread reader_, keepalive_;
};

// A port with the stick's USB ID and what answering it showed.
struct FoundPort {
    std::string port;
    enum class Status { Stick, Busy, Unknown } status;
    std::optional<link::HelloReply> reply;
};

// The four stages of docs/plan.md: USB ID, skip ports in use, handshake, report the rest
// as unknown Espressif devices.
std::vector<FoundPort> find_sticks(Millis timeout = 1500ms);
// The same for one port.
FoundPort probe_port(const std::string &port, Millis timeout = 1500ms);

// The value of a setting as text, e.g. a country code.
std::string value_text(const link::Value &v);

}  // namespace c5::pc
