// USB protocol messages: the exact bytes of every message (they pin the layout in
// docs/protocol.md), round trips, length checks, and a whole frame through the receiver.
#include <initializer_list>

#include "check.h"
#include "link_msg.hpp"

using namespace c5::link;

// The type numbers are part of the protocol and must not move.
static_assert(static_cast<uint8_t>(MsgType::Hello) == 0x01, "");
static_assert(static_cast<uint8_t>(MsgType::HelloReply) == 0x02, "");
static_assert(static_cast<uint8_t>(MsgType::Ping) == 0x03, "");
static_assert(static_cast<uint8_t>(MsgType::Pong) == 0x04, "");
static_assert(static_cast<uint8_t>(MsgType::Connect) == 0x10, "");
static_assert(static_cast<uint8_t>(MsgType::Connected) == 0x11, "");
static_assert(static_cast<uint8_t>(MsgType::Incoming) == 0x12, "");
static_assert(static_cast<uint8_t>(MsgType::Data) == 0x13, "");
static_assert(static_cast<uint8_t>(MsgType::Credit) == 0x14, "");
static_assert(static_cast<uint8_t>(MsgType::Done) == 0x15, "");
static_assert(static_cast<uint8_t>(MsgType::Abort) == 0x16, "");
static_assert(static_cast<uint8_t>(MsgType::Receivers) == 0x20, "");
static_assert(static_cast<uint8_t>(MsgType::Wake) == 0x21, "");
static_assert(static_cast<uint8_t>(MsgType::RadioState) == 0x22, "");
static_assert(static_cast<uint8_t>(MsgType::Set) == 0x30, "");
static_assert(static_cast<uint8_t>(MsgType::Get) == 0x31, "");
static_assert(static_cast<uint8_t>(MsgType::Value) == 0x32, "");
static_assert(static_cast<uint8_t>(MsgType::StatsRequest) == 0x40, "");
static_assert(static_cast<uint8_t>(MsgType::Stats) == 0x41, "");
static_assert(static_cast<uint8_t>(MsgType::Log) == 0x42, "");
static_assert(static_cast<uint8_t>(MsgType::LogLevel) == 0x43, "");
static_assert(static_cast<uint8_t>(MsgType::Reboot) == 0x50, "");
static_assert(static_cast<uint8_t>(MsgType::ProtocolError) == 0x70, "");
static_assert(sizeof(MsgType) == 1 && sizeof(ConnResult) == 1 && sizeof(LogLevel) == 1, "");

static const Mac MAC = {0xf6, 0x8a, 0xed, 0x07, 0x03, 0x30};
static const Mac MAC2 = {0x36, 0x3d, 0xd5, 0xb5, 0x73, 0x8c};
static const Ipv6 ADDR = {0xfe, 0x80, 0, 0, 0, 0, 0, 0, 0xf4, 0x8a, 0xed, 0xff, 0xfe, 0x07, 0x03, 0x30};

static uint8_t buf[kMaxPayload];

// Encode m, compare with the expected bytes, decode again, and check that one byte less
// (and, for fixed-size messages, one more) is rejected.
template <class M, class Eq>
static void check_message(const M &m, std::initializer_list<uint8_t> want, bool fixed, Eq equal)
{
    const size_t n = encode(m, buf);
    CHECK_BYTES(buf, n, want.begin(), want.size());
    M back;
    CHECK(decode(buf, n, back));
    CHECK(equal(m, back));
    if (n > 0) {
        M cut;
        CHECK(!decode(buf, n - 1, cut) || !fixed);
    }
    if (fixed) {
        buf[n] = 0;
        M longer;
        CHECK(!decode(buf, n + 1, longer));
    }
}

static void test_session()
{
    Hello h;
    memcpy(h.program.data(), "pc 0.1", 6);
    check_message(h, {0x01, 0x04, 'p', 'c', ' ', '0', '.', '1'}, false, [](const Hello &a, const Hello &b) {
        return a.major == b.major && a.minor == b.minor && a.program == b.program;
    });
    Hello too_long;
    uint8_t p[2 + kMaxProgramName + 1] = {1, 0};
    memset(&p[2], 'x', kMaxProgramName + 1);
    CHECK(!decode(p, sizeof(p), too_long));
    CHECK(!decode(p, 1, too_long));

    HelloReply r;
    r.minor = 1;
    r.firmware = {2, 3, 4};
    r.accepted = true;
    r.flash_mb = 4;
    r.chip_revision = 0x1234;
    r.awdl_mac = MAC;
    r.reset_reason = ResetReason::Panic;
    check_message(r,
                  {0x01, 0x01, 0x02, 0x03, 0x04, 0x01, 0x04, 0x34, 0x12, 0xf6, 0x8a, 0xed,
                   0x07, 0x03, 0x30, 0x03},
                  true, [](const HelloReply &a, const HelloReply &b) {
                      return a.minor == b.minor && a.firmware == b.firmware &&
                             a.accepted == b.accepted && a.flash_mb == b.flash_mb &&
                             a.chip_revision == b.chip_revision && a.awdl_mac == b.awdl_mac &&
                             a.reset_reason == b.reset_reason;
                  });
}

static void test_connections()
{
    Connect c;
    c.conn = kConnFromPc | 5;
    c.addr = ADDR;
    c.port = 8770;
    check_message(c,
                  {0x05, 0x80, 0xfe, 0x80, 0, 0, 0, 0, 0, 0, 0xf4, 0x8a, 0xed, 0xff, 0xfe, 0x07,
                   0x03, 0x30, 0x42, 0x22},
                  true, [](const Connect &a, const Connect &b) {
                      return a.conn == b.conn && a.addr == b.addr && a.port == b.port;
                  });

    Connected d;
    d.conn = kConnFromPc | 5;
    d.result = ConnResult::Refused;
    check_message(d, {0x05, 0x80, 0x02}, true, [](const Connected &a, const Connected &b) {
        return a.conn == b.conn && a.result == b.result;
    });
    // an error code this version does not know still decodes
    const uint8_t unknown[3] = {0x05, 0x80, 99};
    Connected u;
    CHECK(decode(unknown, sizeof(unknown), u));
    CHECK_EQ(static_cast<uint8_t>(u.result), 99);

    Incoming in;
    in.conn = 7;
    in.addr = ADDR;
    in.mac = MAC;
    check_message(in,
                  {0x07, 0x00, 0xfe, 0x80, 0, 0, 0, 0, 0, 0, 0xf4, 0x8a, 0xed, 0xff, 0xfe, 0x07,
                   0x03, 0x30, 0xf6, 0x8a, 0xed, 0x07, 0x03, 0x30},
                  true, [](const Incoming &a, const Incoming &b) {
                      return a.conn == b.conn && a.addr == b.addr && a.mac == b.mac;
                  });

    const uint8_t abc[3] = {'a', 'b', 'c'};
    Data data;
    data.conn = 7;
    data.bytes = abc;
    data.len = 3;
    check_message(data, {0x07, 0x00, 'a', 'b', 'c'}, false, [](const Data &a, const Data &b) {
        return a.conn == b.conn && a.len == b.len && memcmp(a.bytes, b.bytes, a.len) == 0;
    });
    static uint8_t big[kMaxPayload + 1];
    Data too_big;
    CHECK(decode(big, kMaxPayload, too_big));               // 2 + kMaxData
    CHECK(!decode(big, kMaxPayload + 1, too_big));

    Credit cr;
    cr.conn = 7;
    cr.bytes = 8192;
    check_message(cr, {0x07, 0x00, 0x00, 0x20, 0x00, 0x00}, true,
                  [](const Credit &a, const Credit &b) { return a.conn == b.conn && a.bytes == b.bytes; });

    Received rc;
    rc.bytes = 0x12345678;
    check_message(rc, {0x78, 0x56, 0x34, 0x12}, true,
                  [](const Received &a, const Received &b) { return a.bytes == b.bytes; });

    Done dn;
    dn.conn = 7;
    check_message(dn, {0x07, 0x00}, true, [](const Done &a, const Done &b) { return a.conn == b.conn; });

    Abort ab;
    ab.conn = 7;
    ab.reason = ConnResult::Timeout;
    check_message(ab, {0x07, 0x00, 0x01}, true, [](const Abort &a, const Abort &b) {
        return a.conn == b.conn && a.reason == b.reason;
    });
}

static void test_airdrop_settings_diag()
{
    Receivers rs;
    rs.count = 2;
    rs.list[0] = {MAC, -56};
    rs.list[1] = {MAC2, -70};
    check_message(rs,
                  {0x02, 0xf6, 0x8a, 0xed, 0x07, 0x03, 0x30, 0xc8, 0x36, 0x3d, 0xd5, 0xb5, 0x73,
                   0x8c, 0xba},
                  true, [](const Receivers &a, const Receivers &b) {
                      return a.count == b.count && a.list[0].mac == b.list[0].mac &&
                             a.list[0].rssi == b.list[0].rssi && a.list[1].mac == b.list[1].mac &&
                             a.list[1].rssi == b.list[1].rssi;
                  });
    uint8_t nine[1 + 9 * 7] = {9};
    Receivers too_many;
    CHECK(!decode(nine, sizeof(nine), too_many));

    RadioState st;
    st.mode = RadioMode::Ready;
    st.channel = 44;
    st.devices = 2;
    check_message(st, {0x01, 0x2c, 0x02}, true, [](const RadioState &a, const RadioState &b) {
        return a.mode == b.mode && a.channel == b.channel && a.devices == b.devices;
    });

    Set set;
    set.key = SettingKey::Country;
    set.len = 2;
    set.value[0] = 'D';
    set.value[1] = 'E';
    check_message(set, {0x01, 'D', 'E'}, false, [](const Set &a, const Set &b) {
        return a.key == b.key && a.len == b.len && a.value == b.value;
    });

    Get get;
    check_message(get, {0x01}, true, [](const Get &a, const Get &b) { return a.key == b.key; });

    Value val;
    val.result = SettingResult::Ok;
    val.len = 2;
    val.value[0] = 'D';
    val.value[1] = 'E';
    check_message(val, {0x01, 0x00, 'D', 'E'}, false, [](const Value &a, const Value &b) {
        return a.key == b.key && a.result == b.result && a.len == b.len && a.value == b.value;
    });

    StatsRequest sr;
    sr.areas = static_cast<uint8_t>(StatsArea::Radio) | static_cast<uint8_t>(StatsArea::Memory);
    check_message(sr, {0x03}, true,
                  [](const StatsRequest &a, const StatsRequest &b) { return a.areas == b.areas; });

    Log log;
    log.level = LogLevel::Warning;
    log.text = "x";
    log.len = 1;
    check_message(log, {0x02, 'x'}, false, [](const Log &a, const Log &b) {
        return a.level == b.level && a.len == b.len && memcmp(a.text, b.text, a.len) == 0;
    });

    LogLevelSet ll;
    ll.lowest = LogLevel::Info;
    check_message(ll, {0x03}, true, [](const LogLevelSet &a, const LogLevelSet &b) { return a.lowest == b.lowest; });

    ProtocolError pe;
    pe.kind = ProtocolErrorKind::BadLength;
    pe.type = MsgType::Connect;
    check_message(pe, {0x02, 0x10}, true, [](const ProtocolError &a, const ProtocolError &b) {
        return a.kind == b.kind && a.type == b.type;
    });
}

class Last : public FrameSink {
public:
    void on_frame(MsgType t, const uint8_t *p, size_t n) override
    {
        type = t;
        len = n;
        memcpy(data, p, n);
        frames++;
    }
    void on_corrupted() override { errors++; }
    MsgType type = MsgType::Ping;
    uint8_t data[kMaxPayload] = {};
    size_t len = 0;
    int frames = 0, errors = 0;
};

static void test_frame_round_trip()
{
    static uint8_t scratch[kMaxPayload], frame[kFrameMax];
    Connect c;
    c.conn = kConnFromPc | 1;
    c.addr = ADDR;
    c.port = 8770;
    const size_t n = encode_frame(c, scratch, frame);
    FrameReceiver rx;
    static Last last;
    rx.feed(frame, n, last);
    CHECK_EQ(last.frames, 1);
    CHECK(last.type == MsgType::Connect);
    Connect back;
    CHECK(decode(last.data, last.len, back));
    CHECK(back.conn == c.conn && back.addr == c.addr && back.port == c.port);
}

// LED pins: none on USB, flash, PSRAM, UART0 or the BOOT button.
static void test_led_pins()
{
    for (uint8_t pin : std::initializer_list<uint8_t>{0, 10, 23, 27}) {
        CHECK(led_pin_allowed(pin));
    }
    for (uint8_t pin : std::initializer_list<uint8_t>{11, 12, 13, 14, 15, 19, 22, 28, 29, kNoLedPin}) {
        CHECK(!led_pin_allowed(pin));
    }
    CHECK(led_setting_allowed(kNoLedPin));
    CHECK(led_setting_allowed(23) && led_setting_allowed(23 | kLedActiveLow));
    CHECK(!led_setting_allowed(13 | kLedActiveLow) && !led_setting_allowed(0x7f));
    CHECK(led_gpio(23 | kLedActiveLow) == 23 && led_active_low(23 | kLedActiveLow) && !led_active_low(23));
}

int main()
{
    test_session();
    test_connections();
    test_airdrop_settings_diag();
    test_frame_round_trip();
    test_led_pins();
    return check_summary("link_msg");
}
