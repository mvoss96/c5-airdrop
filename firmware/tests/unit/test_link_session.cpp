// Stick side of the USB protocol: handshake, sign of life, error rules, connections with
// credit, and the scenarios of docs/plan.md M3 (late close, PC gone, corrupted frame,
// port reopened, credit exhausted).
#include <algorithm>
#include <vector>

#include "check.h"
#include "link_session.hpp"

using namespace c5::link;

namespace {

struct Out {
    MsgType type;
    std::vector<uint8_t> payload;
};

// Records what the session asks for; frames it sends are decoded back.
class FakeStick : public Stick, public FrameSink {
public:
    void send(const uint8_t *frame, size_t len) override { rx.feed(frame, len, *this); }
    void on_frame(MsgType type, const uint8_t *p, size_t n) override
    {
        out.push_back({type, std::vector<uint8_t>(p, p + n)});
    }
    void on_corrupted() override { bad_frames++; }

    void session_changed(bool a) override { changes.push_back(a); }
    HelloReply board() override
    {
        HelloReply r;
        r.firmware = {0, 2, 0};
        r.flash_mb = 4;
        r.chip_revision = 100;
        r.awdl_mac = {0x02, 1, 2, 3, 4, 5};
        r.reset_reason = ResetReason::PowerOn;
        return r;
    }
    void conn_open(ConnId id, const Ipv6 &, uint16_t port) override
    {
        opens.push_back(id);
        last_port = port;
    }
    ConnResult conn_write(ConnId id, const uint8_t *, size_t len) override
    {
        writes.push_back(id);
        written += len;
        return write_result;
    }
    void conn_shutdown(ConnId id) override { shutdowns.push_back(id); }
    void conn_close(ConnId id) override { closes.push_back(id); }
    void set_setting(const Set &req, Value &a) override
    {
        a.result = req.len == 2 ? SettingResult::Ok : SettingResult::BadValue;
        a.len = req.len;
        a.value = req.value;
    }
    void get_setting(const Get &, Value &a) override
    {
        a.len = 2;
        a.value[0] = 'D';
        a.value[1] = 'E';
    }
    size_t stats(uint8_t areas, uint8_t *o, size_t cap) override
    {
        return areas & static_cast<uint8_t>(StatsArea::Memory)
                   ? put_stat(o, 0, cap, StatKey::HeapFree, 123456)
                   : 0;
    }
    void log_level(LogLevel l) override { level = l; }
    void wake() override { wakes++; }
    void reboot() override { reboots++; }

    // Pop the oldest recorded frame; type Ping with no payload if none is left.
    Out pop()
    {
        if (out.empty()) {
            return {MsgType::Ping, {0xee}};
        }
        Out o = out.front();
        out.erase(out.begin());
        return o;
    }

    FrameReceiver rx;
    std::vector<Out> out;
    std::vector<bool> changes;
    std::vector<ConnId> opens, writes, shutdowns, closes;
    int reboots = 0;
    uint16_t last_port = 0;
    size_t written = 0;
    ConnResult write_result = ConnResult::Ok;
    LogLevel level = LogLevel::Warning;
    int wakes = 0, bad_frames = 0;
};

// Feed message m to the session as if the PC sent it.
template <class M>
void deliver(Session &s, const M &m)
{
    static uint8_t p[kMaxPayload];
    s.on_frame(M::kType, p, encode(m, p));
}

void deliver_empty(Session &s, MsgType t)
{
    s.on_frame(t, nullptr, 0);
}

template <class M>
M pop_as(FakeStick &f, MsgType want)
{
    Out o = f.pop();
    CHECK_EQ(static_cast<int>(o.type), static_cast<int>(want));
    M m;
    CHECK(decode(o.payload.data(), o.payload.size(), m));
    return m;
}

void check_protocol_error(FakeStick &f, ProtocolErrorKind kind, MsgType type)
{
    ProtocolError e = pop_as<ProtocolError>(f, MsgType::ProtocolError);
    CHECK_EQ(static_cast<int>(e.kind), static_cast<int>(kind));
    CHECK_EQ(static_cast<int>(e.type), static_cast<int>(type));
}

void start(Session &s, FakeStick &f)
{
    deliver(s, Hello{});
    s.poll(0);
    HelloReply r = pop_as<HelloReply>(f, MsgType::HelloReply);
    CHECK(r.accepted);
}

// Open PC connection id and return the credit the stick granted.
uint32_t open_conn(Session &s, FakeStick &f, ConnId id)
{
    Connect c;
    c.conn = id;
    c.port = 7;
    deliver(s, c);
    s.opened(id, ConnResult::Ok);
    Connected r = pop_as<Connected>(f, MsgType::Connected);
    CHECK_EQ(r.conn, id);
    CHECK_EQ(static_cast<int>(r.result), 0);
    Credit cr = pop_as<Credit>(f, MsgType::Credit);
    CHECK_EQ(cr.conn, id);
    return cr.bytes;
}

void data_from_pc(Session &s, ConnId id, size_t len)
{
    static uint8_t bytes[kMaxData];
    Data d;
    d.conn = id;
    d.bytes = bytes;
    d.len = len;
    deliver(s, d);
}

}  // namespace

static void test_before_handshake()
{
    FakeStick f;
    Session s(f);
    deliver_empty(s, MsgType::Ping);
    s.on_corrupted();                       // boot text from the ROM
    data_from_pc(s, kConnFromPc | 1, 10);
    s.poll(10'000'000);
    CHECK(f.out.empty());
    CHECK(!s.active());
    CHECK(f.changes.empty());
    CHECK_EQ(s.corrupted(), 1);
}

static void test_handshake()
{
    FakeStick f;
    Session s(f);
    deliver(s, Hello{});
    HelloReply r = pop_as<HelloReply>(f, MsgType::HelloReply);
    CHECK(r.accepted);
    CHECK_EQ(r.major, kProtocolMajor);
    CHECK_EQ(r.minor, kProtocolMinor);
    CHECK_EQ(r.firmware[1], 2);
    CHECK_EQ(r.chip_revision, 100);
    CHECK_EQ(r.awdl_mac[0], 0x02);
    CHECK(s.active());
    CHECK_EQ(f.changes.size(), 1u);

    // another minor version is refused too: no compatibility below 1.0
    FakeStick g;
    Session t(g);
    Hello other;
    other.minor = kProtocolMinor + 1;
    deliver(t, other);
    r = pop_as<HelloReply>(g, MsgType::HelloReply);
    CHECK(!r.accepted);
    CHECK_EQ(r.minor, kProtocolMinor);
    CHECK(!t.active());
    Hello other_major;
    other_major.major = kProtocolMajor + 1;
    deliver(t, other_major);
    CHECK(!pop_as<HelloReply>(g, MsgType::HelloReply).accepted);
    deliver_empty(t, MsgType::Ping);        // no session: ignored
    CHECK(g.out.empty());

    uint8_t one = 1;                        // Hello without the minor version
    t.on_frame(MsgType::Hello, &one, 1);
    check_protocol_error(g, ProtocolErrorKind::BadLength, MsgType::Hello);
}

static void test_ping_and_errors()
{
    FakeStick f;
    Session s(f);
    start(s, f);
    deliver_empty(s, MsgType::Ping);
    CHECK_EQ(static_cast<int>(f.pop().type), static_cast<int>(MsgType::Pong));

    uint8_t x = 0;
    s.on_frame(MsgType::Ping, &x, 1);
    check_protocol_error(f, ProtocolErrorKind::BadLength, MsgType::Ping);
    s.on_frame(static_cast<MsgType>(0x7f), &x, 1);
    check_protocol_error(f, ProtocolErrorKind::UnknownType, static_cast<MsgType>(0x7f));
    s.on_frame(MsgType::Incoming, &x, 1);   // only the stick sends this
    check_protocol_error(f, ProtocolErrorKind::UnknownType, MsgType::Incoming);
    s.on_frame(MsgType::Credit, &x, 1);
    check_protocol_error(f, ProtocolErrorKind::BadLength, MsgType::Credit);
    CHECK(s.active());                      // none of these ends the session
    CHECK_EQ(s.protocol_errors(), 4);
    CHECK(f.out.empty());
}

// PC program killed: no frames for 3 s ends the session and closes its connections.
static void test_pc_gone()
{
    FakeStick f;
    Session s(f);
    start(s, f);
    open_conn(s, f, kConnFromPc | 1);
    s.poll(2'900'000);
    CHECK(s.active());
    deliver_empty(s, MsgType::Ping);        // sign of life restarts the 3 s
    f.pop();
    s.poll(2'950'000);
    s.poll(5'900'000);
    CHECK(s.active());
    s.poll(5'950'001);
    CHECK(!s.active());
    CHECK_EQ(f.changes.size(), 2u);
    CHECK(!f.changes[1]);
    CHECK_EQ(f.closes.size(), 1u);
    CHECK(f.out.empty());                   // nobody to tell
    CHECK_EQ(s.timeouts(), 1u);
}

// Frames that waited in the USB buffer while the task was blocked still count when they
// are read, even if the clock has moved past 3 s since the previous poll.
static void test_late_read_frames_count()
{
    FakeStick f;
    Session s(f);
    start(s, f);
    deliver_empty(s, MsgType::Ping);
    f.pop();
    s.poll(4'000'000);
    CHECK(s.active());
}

static void test_corrupted_frame()
{
    FakeStick f;
    Session s(f);
    start(s, f);
    open_conn(s, f, kConnFromPc | 1);
    s.on_corrupted();
    check_protocol_error(f, ProtocolErrorKind::CorruptedFrame, MsgType::Ping);
    CHECK(!s.active());
    CHECK_EQ(f.closes.size(), 1u);
    deliver_empty(s, MsgType::Ping);        // the PC must send Hello again
    CHECK(f.out.empty());
    start(s, f);
    CHECK(s.active());
}

// Port reopened by a new PC program within 3 s: its Hello replaces the old session.
static void test_port_reopened()
{
    FakeStick f;
    Session s(f);
    start(s, f);
    open_conn(s, f, kConnFromPc | 1);
    CHECK_EQ(s.incoming({}, {}), 1);
    f.pop();
    f.pop();
    start(s, f);
    CHECK_EQ(f.closes.size(), 2u);
    CHECK_EQ(s.open_conns(), 0u);
    CHECK_EQ(s.incoming({}, {}), 1);        // numbers start again in a new session
    CHECK_EQ(f.changes.size(), 3u);         // on, off, on
}

static void test_connect_rules()
{
    FakeStick f;
    Session s(f);
    start(s, f);
    Connect c;
    c.conn = 5;                             // PC bit missing
    deliver(s, c);
    CHECK_EQ(static_cast<int>(pop_as<Connected>(f, MsgType::Connected).result),
             static_cast<int>(ConnResult::BadRequest));
    CHECK(f.opens.empty());

    for (ConnId i = 1; i <= kMaxConns; i++) {
        c.conn = kConnFromPc | i;
        deliver(s, c);
    }
    CHECK_EQ(f.opens.size(), kMaxConns);
    CHECK(f.out.empty());                   // answers wait for the socket results
    deliver(s, c);                          // number in use
    CHECK_EQ(static_cast<int>(pop_as<Connected>(f, MsgType::Connected).result),
             static_cast<int>(ConnResult::BadRequest));
    c.conn = kConnFromPc | 99;
    deliver(s, c);                          // all slots taken
    CHECK_EQ(static_cast<int>(pop_as<Connected>(f, MsgType::Connected).result),
             static_cast<int>(ConnResult::NoSlot));

    s.opened(kConnFromPc | 1, ConnResult::Refused);
    Connected r = pop_as<Connected>(f, MsgType::Connected);
    CHECK_EQ(static_cast<int>(r.result), static_cast<int>(ConnResult::Refused));
    CHECK(f.out.empty());                   // no credit for a failed connection
    CHECK_EQ(f.closes.size(), 1u);
    CHECK_EQ(s.open_conns(), kMaxConns - 1);
    s.opened(kConnFromPc | 1, ConnResult::Ok);   // stale result: ignored
    CHECK(f.out.empty());
}

static void test_credit_from_pc()
{
    FakeStick f;
    Session s(f);
    start(s, f);
    const ConnId id = kConnFromPc | 1;
    const uint32_t window = open_conn(s, f, id);
    CHECK_EQ(window, kRxWindow);
    CHECK((kMaxConns - 1) * kRxWindow + kRxWindowBulk + 4096 <= kUsbRxBuffer);

    data_from_pc(s, id, window / 4);
    CHECK_EQ(f.written, window / 4);
    CHECK(f.out.empty());                   // queued, not yet in the socket: no credit
    s.written(id, window / 4 - 1);
    CHECK(f.out.empty());                   // credit returns in quarters of the window
    s.written(id, 1);
    Credit c = pop_as<Credit>(f, MsgType::Credit);
    CHECK_EQ(c.bytes, window / 4);

    // credit exhausted: the PC sends more than it was granted. The window is open again
    // after the grant above; another quarter minus one byte is not granted back yet.
    data_from_pc(s, id, window / 4 - 1);
    CHECK(f.out.empty());
    const uint32_t left = window - (window / 4 - 1);
    CHECK(left + 1 <= kMaxData);            // the excess fits into one Data message
    data_from_pc(s, id, left + 1);
    Abort a = pop_as<Abort>(f, MsgType::Abort);
    CHECK_EQ(a.conn, id);
    CHECK_EQ(static_cast<int>(a.reason), static_cast<int>(ConnResult::ProtocolViolation));
    CHECK_EQ(f.closes.size(), 1u);
    CHECK_EQ(f.written, 2 * (window / 4) - 1);  // the excess never reached the socket
    s.written(id, window / 4);              // late report for the closed connection
    CHECK(f.out.empty());
}

// The first connection that uses its whole grant gets the bulk window; others keep the
// normal one until it is released.
static void test_bulk_window()
{
    FakeStick f;
    Session s(f);
    start(s, f);
    const ConnId a = kConnFromPc | 1, b = kConnFromPc | 2;
    open_conn(s, f, a);
    open_conn(s, f, b);

    data_from_pc(s, a, kRxWindow);          // the whole grant
    s.written(a, kRxWindow);
    CHECK_EQ(pop_as<Credit>(f, MsgType::Credit).bytes, kRxWindowBulk);
    for (uint32_t sent = 0; sent < kRxWindowBulk; sent += kMaxData) {   // the larger grant
        data_from_pc(s, a, std::min<size_t>(kMaxData, kRxWindowBulk - sent));
    }
    CHECK(f.out.empty());
    CHECK_EQ(f.closes.size(), 0u);

    data_from_pc(s, b, kRxWindow);          // b uses its whole grant too, but a has the bulk window
    s.written(b, kRxWindow);
    CHECK_EQ(pop_as<Credit>(f, MsgType::Credit).bytes, kRxWindow);

    deliver(s, Abort{a, ConnResult::Ok});   // a ends: b gets the bulk window on its next full use
    f.out.clear();
    data_from_pc(s, b, kRxWindow);
    s.written(b, kRxWindow);
    CHECK_EQ(pop_as<Credit>(f, MsgType::Credit).bytes, kRxWindowBulk);
}

static void test_data_rules()
{
    FakeStick f;
    Session s(f);
    start(s, f);
    data_from_pc(s, kConnFromPc | 9, 10);   // unknown connection
    CHECK_EQ(pop_as<Abort>(f, MsgType::Abort).conn, kConnFromPc | 9);

    Connect c;
    c.conn = kConnFromPc | 1;
    deliver(s, c);
    data_from_pc(s, c.conn, 10);            // before Connected: no credit yet
    CHECK_EQ(static_cast<int>(pop_as<Abort>(f, MsgType::Abort).reason),
             static_cast<int>(ConnResult::ProtocolViolation));
    CHECK(f.writes.empty());

    open_conn(s, f, kConnFromPc | 2);
    f.write_result = ConnResult::Timeout;   // the socket took nothing in time
    data_from_pc(s, kConnFromPc | 2, 10);
    CHECK_EQ(static_cast<int>(pop_as<Abort>(f, MsgType::Abort).reason),
             static_cast<int>(ConnResult::Timeout));
    CHECK_EQ(s.open_conns(), 0u);
}

// Late close: messages for a connection that has ended are ignored, and Data gets an
// Abort that the PC in turn ignores, so nothing bounces back and forth.
static void test_late_close()
{
    FakeStick f;
    Session s(f);
    start(s, f);
    const ConnId id = kConnFromPc | 1;
    open_conn(s, f, id);
    s.peer_failed(id, ConnResult::Unreachable);
    CHECK_EQ(static_cast<int>(pop_as<Abort>(f, MsgType::Abort).reason),
             static_cast<int>(ConnResult::Unreachable));
    deliver(s, Done{id});
    deliver(s, Abort{id, ConnResult::Timeout});
    deliver(s, Credit{id, 100});
    CHECK(f.out.empty());
    CHECK(f.shutdowns.empty());
    open_conn(s, f, kConnFromPc | 2);       // the next connection is not touched
    deliver(s, Done{id});
    CHECK(f.shutdowns.empty());
    CHECK_EQ(s.open_conns(), 1u);
}

static void test_done_both_ways()
{
    FakeStick f;
    Session s(f);
    start(s, f);
    const ConnId a = kConnFromPc | 1;
    open_conn(s, f, a);
    deliver(s, Done{a});                    // PC first, then the peer
    CHECK_EQ(f.shutdowns.size(), 1u);
    CHECK_EQ(s.open_conns(), 1u);
    data_from_pc(s, a, 1);                  // data after its own Done
    CHECK_EQ(static_cast<int>(pop_as<Abort>(f, MsgType::Abort).reason),
             static_cast<int>(ConnResult::ProtocolViolation));

    const ConnId b = kConnFromPc | 2;
    open_conn(s, f, b);
    s.from_peer(b, nullptr, 0);             // peer first, then the PC
    CHECK_EQ(pop_as<Done>(f, MsgType::Done).conn, b);
    CHECK_EQ(s.may_read(b), 0u);
    deliver(s, Done{b});
    CHECK_EQ(s.open_conns(), 0u);
    CHECK_EQ(f.closes.size(), 2u);
}

static void test_credit_to_pc()
{
    FakeStick f;
    Session s(f);
    start(s, f);
    const ConnId id = s.incoming({0xfe, 0x80}, {0x02, 0xaa});
    CHECK_EQ(id, 1);
    Incoming in = pop_as<Incoming>(f, MsgType::Incoming);
    CHECK_EQ(in.addr[0], 0xfe);
    CHECK_EQ(in.mac[1], 0xaa);
    CHECK_EQ(pop_as<Credit>(f, MsgType::Credit).bytes, kRxWindow);
    CHECK_EQ(s.may_read(id), 0u);           // the PC has not granted anything yet

    deliver(s, Credit{id, 1000});
    CHECK_EQ(s.may_read(id), 1000u);
    static const uint8_t bytes[600] = {7};
    s.from_peer(id, bytes, sizeof(bytes));
    Out o = f.pop();                        // Data points into the payload: keep it
    Data d;
    CHECK_EQ(static_cast<int>(o.type), static_cast<int>(MsgType::Data));
    CHECK(decode(o.payload.data(), o.payload.size(), d));
    CHECK_EQ(d.conn, id);
    CHECK_EQ(d.len, 600u);
    CHECK_EQ(d.bytes[0], 7);
    CHECK_EQ(s.may_read(id), 400u);
    deliver(s, Credit{id, 100000});
    CHECK_EQ(s.may_read(id), kMaxData);     // one Data message at a time
    CHECK_EQ(s.incoming({}, {}), 2);
}

// Protocol 1.2: at most kUsbUnconfirmed Data bytes the PC has not confirmed with Received.
static void test_unconfirmed_limit()
{
    static const uint8_t bytes[kMaxData] = {};
    FakeStick f;
    Session s(f);
    start(s, f);
    const ConnId id = s.incoming({}, {});
    f.out.clear();
    deliver(s, Credit{id, 1'000'000});
    uint32_t sent = 0;
    while (const uint32_t n = s.may_read(id)) {
        s.from_peer(id, bytes, n);
        sent += n;
    }
    CHECK_EQ(sent, kUsbUnconfirmed);
    deliver(s, Received{1000});
    CHECK_EQ(s.may_read(id), 1000u);
    deliver(s, Received{sent});
    CHECK_EQ(s.may_read(id), kMaxData);
    f.out.clear();
    static const uint8_t bad[2] = {};
    s.on_frame(MsgType::Received, bad, sizeof(bad));
    check_protocol_error(f, ProtocolErrorKind::BadLength, MsgType::Received);
}

static void test_no_slot_for_incoming()
{
    FakeStick f;
    Session s(f);
    CHECK_EQ(s.incoming({}, {}), 0);        // no session: the stick is invisible
    start(s, f);
    for (size_t i = 0; i < kMaxConns; i++) {
        CHECK(s.incoming({}, {}) != 0);
    }
    CHECK_EQ(s.incoming({}, {}), 0);
}

static void test_reports()
{
    FakeStick f;
    Session s(f);
    Receivers r;
    r.count = 1;
    r.list[0] = {{0x36, 1, 2, 3, 4, 5}, -61};
    s.report(r);
    s.report(RadioState{RadioMode::Ready, 44, 2});
    CHECK(f.out.empty());                   // no session: nothing is reported
    start(s, f);
    s.report(r);
    s.report(RadioState{RadioMode::Ready, 44, 2});
    Receivers got = pop_as<Receivers>(f, MsgType::Receivers);
    CHECK_EQ(got.count, 1);
    CHECK_EQ(got.list[0].rssi, -61);
    RadioState st = pop_as<RadioState>(f, MsgType::RadioState);
    CHECK_EQ(static_cast<int>(st.mode), static_cast<int>(RadioMode::Ready));
    CHECK_EQ(st.devices, 2);
}

static void test_requests()
{
    FakeStick f;
    Session s(f);
    start(s, f);
    Set set;
    set.len = 2;
    set.value[0] = 'U';
    set.value[1] = 'S';
    deliver(s, set);
    Value v = pop_as<Value>(f, MsgType::Value);
    CHECK_EQ(static_cast<int>(v.result), 0);
    CHECK_EQ(v.value[0], 'U');
    deliver(s, Get{});
    v = pop_as<Value>(f, MsgType::Value);
    CHECK_EQ(v.len, 2);
    CHECK_EQ(v.value[1], 'E');

    StatsRequest r;
    r.areas = static_cast<uint8_t>(StatsArea::Memory) | static_cast<uint8_t>(StatsArea::Link);
    deliver(s, r);
    Out o = f.pop();
    CHECK_EQ(static_cast<int>(o.type), static_cast<int>(MsgType::Stats));
    CHECK_EQ(o.payload.size(), 7u * 6);     // one memory entry, six link entries
    CHECK_EQ(o.payload[0], static_cast<uint8_t>(StatKey::HeapFree));
    CHECK_EQ(o.payload[1], 4);
    CHECK_EQ(o.payload[2] | o.payload[3] << 8 | o.payload[4] << 16, 123456);
    CHECK_EQ(o.payload[6], static_cast<uint8_t>(StatKey::FramesRx));

    deliver(s, LogLevelSet{LogLevel::Debug});
    CHECK_EQ(static_cast<int>(f.level), static_cast<int>(LogLevel::Debug));
    deliver_empty(s, MsgType::Wake);
    CHECK_EQ(f.wakes, 1);
    deliver_empty(s, MsgType::Reboot);
    CHECK_EQ(f.reboots, 1);
    CHECK(f.out.empty());
    CHECK_EQ(f.bad_frames, 0);
}

int main()
{
    test_before_handshake();
    test_handshake();
    test_ping_and_errors();
    test_pc_gone();
    test_late_read_frames_count();
    test_corrupted_frame();
    test_port_reopened();
    test_connect_rules();
    test_credit_from_pc();
    test_bulk_window();
    test_data_rules();
    test_late_close();
    test_done_both_ways();
    test_credit_to_pc();
    test_unconfirmed_limit();
    test_no_slot_for_incoming();
    test_requests();
    test_reports();
    return check_summary("link_session");
}
