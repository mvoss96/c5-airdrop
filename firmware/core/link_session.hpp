/*
 * The stick's side of the USB protocol: handshake, sign of life, connections with credit,
 * requests and the error rules (docs/plan.md, "USB protocol").
 *
 * The session only decides. It reads frames and time and tells the stick what to do
 * through the Stick interface: send a frame, open or close a socket, hand data on. The
 * connection task implements Stick on the C5; the unit tests use a fake.
 */
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

#include "link_codec.hpp"
#include "link_credit.hpp"
#include "link_msg.hpp"

namespace c5::link {

constexpr size_t kMaxConns = 6;
constexpr int64_t kSessionTimeoutUs = 3'000'000;    // no frame for this long: PC is gone
// USB receive buffer on the stick. With 16 KB the windows were 2 KB and sending to a Mac
// reached 507 KB/s: the PC waited for credit (lessons.md).
constexpr uint32_t kUsbRxBuffer = 32768;
// Credit the stick grants each connection. One connection at a time that uses its whole
// grant, such as a file upload, gets kRxWindowBulk instead: with 4.7 KB per connection
// sending to a Mac reached about 600 KB/s, with 9.5 KB about 670 KB/s (lessons.md). All
// grants together stay below the USB receive buffer, with room left for control frames:
// the driver drops what does not fit.
constexpr uint32_t kRxWindow = 3072;
constexpr uint32_t kRxWindowBulk = 10240;
static_assert((kMaxConns - 1) * kRxWindow + kRxWindowBulk + 4096 <= kUsbRxBuffer);
// Data bytes to the PC that its reader has not confirmed yet (Received).
// Windows' USB serial driver buffers 16 KB while the PC program does not read and then
// drops a packet (lessons.md); this keeps what can pile up there below that, with room
// for frame overhead and log lines.
constexpr uint32_t kUsbUnconfirmed = 14336;

// What the session needs from the stick.
class Stick {
public:
    virtual void send(const uint8_t *frame, size_t len) = 0;
    virtual void session_changed(bool active) = 0;
    // Board data for the handshake answer; the session fills in versions and "accepted".
    virtual HelloReply board() = 0;

    // Open a TCP connection; report the result with Session::opened().
    virtual void conn_open(ConnId id, const Ipv6 &addr, uint16_t port) = 0;
    // Queue data for the connection's socket and report what reached the socket with
    // Session::written(). The credit rule keeps at most kRxWindowBulk bytes queued. Anything
    // but Ok aborts the connection.
    virtual ConnResult conn_write(ConnId id, const uint8_t *data, size_t len) = 0;
    // No more data towards the peer, once the queued data has gone out.
    virtual void conn_shutdown(ConnId id) = 0;
    virtual void conn_close(ConnId id) = 0;         // release the socket; may be called twice

    virtual void set_setting(const Set &req, Value &answer) = 0;
    virtual void get_setting(const Get &req, Value &answer) = 0;
    // Write statistics entries of the given StatsArea bits; returns the length.
    virtual size_t stats(uint8_t areas, uint8_t *out, size_t cap) = 0;
    virtual void log_level(LogLevel lowest) = 0;
    virtual void wake() = 0;
    virtual void reboot() = 0;

protected:
    ~Stick() = default;
};

class Session final : public FrameSink {
public:
    explicit Session(Stick &stick) : stick_(stick) {}

    // Frames from the PC (via FrameReceiver).
    void on_frame(MsgType type, const uint8_t *payload, size_t len) override;
    void on_corrupted() override;

    // Call after all USB input read so far has been fed. Ends the session after
    // kSessionTimeoutUs without a frame.
    void poll(int64_t now);

    // Result of Stick::conn_open.
    void opened(ConnId id, ConnResult result);
    // An Apple device connected. Returns its number, or 0 if there is no session or no
    // free slot; then the caller closes the socket.
    ConnId incoming(const Ipv6 &addr, const Mac &mac);
    // How many bytes may be read from the connection's socket and passed to the PC now:
    // limited by the PC's credit and by kUsbUnconfirmed.
    uint32_t may_read(ConnId id) const;
    // Bytes read from the socket (at most may_read); len 0: the peer closed its side.
    void from_peer(ConnId id, const uint8_t *data, size_t len);
    // n bytes queued by Stick::conn_write reached the socket; grants them back to the PC.
    void written(ConnId id, uint32_t n);
    // The socket failed; tells the PC and closes the connection.
    void peer_failed(ConnId id, ConnResult reason);

    // End the session because the PC no longer takes frames (USB send timed out).
    void drop();

    // Tell the PC; nothing is sent without a session.
    void report(const Receivers &r);
    void report(const RadioState &s);

    bool active() const { return active_; }
    size_t open_conns() const;

    // Counters for the statistics.
    uint32_t frames_rx() const { return frames_rx_; }
    uint32_t frames_tx() const { return frames_tx_; }
    uint32_t corrupted() const { return corrupted_; }
    uint32_t protocol_errors() const { return protocol_errors_; }
    uint32_t timeouts() const { return timeouts_; }

private:
    enum class State : uint8_t { Free, Opening, Open };

    struct Conn {
        State state = State::Free;
        ConnId id = 0;
        bool pc_done = false;               // the PC sent Done
        bool peer_done = false;             // the peer closed its side; we sent Done
        TxCredit tx;                        // towards the PC, granted by the PC
        RxCredit rx;                        // from the PC, granted by us
    };

    void handle(MsgType type, const uint8_t *p, size_t n);
    void hello(const uint8_t *p, size_t n);
    void connect(const uint8_t *p, size_t n);
    void data(const uint8_t *p, size_t n);
    void stats_request(uint8_t areas);
    void begin();
    void end();
    void abort(Conn &c, ConnResult reason);
    void release(Conn &c);
    Conn *find(ConnId id);
    const Conn *find(ConnId id) const;
    Conn *free_slot();
    void error(ProtocolErrorKind kind, MsgType type);

    template <class M>
    void send(const M &m)
    {
        send_frame(M::kType, encode(m, payload_.data()));
    }
    void send_empty(MsgType type) { send_frame(type, 0); }
    void send_frame(MsgType type, size_t len);

    Stick &stick_;
    bool active_ = false;
    bool rx_seen_ = false;
    int64_t last_rx_ = 0;
    ConnId next_id_ = 1;                    // next number the stick assigns
    ConnId bulk_ = 0;                       // the connection with kRxWindowBulk, 0: none
    uint32_t data_sent_ = 0;                // Data bytes sent to the PC in this session
    uint32_t data_confirmed_ = 0;           // of these, read by the PC (Received)
    std::array<Conn, kMaxConns> conns_{};
    uint32_t frames_rx_ = 0, frames_tx_ = 0, corrupted_ = 0, protocol_errors_ = 0, timeouts_ = 0;
    std::array<uint8_t, kMaxPayload> payload_{};
    std::array<uint8_t, kFrameMax> frame_{};
};

}  // namespace c5::link
