/*
 * USB protocol messages; see link_msg.hpp.
 */
#include "link_msg.hpp"

#include <cstring>

namespace c5::link {

namespace {

class Writer {
public:
    explicit Writer(uint8_t *out) : out_(out) {}

    size_t size() const { return n_; }
    void u8(uint8_t v) { out_[n_++] = v; }
    void u16(uint16_t v)
    {
        u8(static_cast<uint8_t>(v));
        u8(static_cast<uint8_t>(v >> 8));
    }
    void u32(uint32_t v)
    {
        u16(static_cast<uint16_t>(v));
        u16(static_cast<uint16_t>(v >> 16));
    }
    template <class E>
    void e8(E v)
    {
        u8(static_cast<uint8_t>(v));
    }
    void bytes(const void *d, size_t n)
    {
        if (n) {
            std::memcpy(&out_[n_], d, n);
        }
        n_ += n;
    }
    template <size_t N>
    void arr(const std::array<uint8_t, N> &a)
    {
        bytes(a.data(), N);
    }

private:
    uint8_t *out_;
    size_t n_ = 0;
};

// Reads fields in order; any read past the end marks the payload as too short.
class Reader {
public:
    Reader(const uint8_t *p, size_t n) : p_(p), n_(n) {}

    uint8_t u8()
    {
        if (i_ + 1 > n_) {
            short_ = true;
            return 0;
        }
        return p_[i_++];
    }
    uint16_t u16()
    {
        const uint16_t lo = u8();
        return static_cast<uint16_t>(lo | (u8() << 8));
    }
    uint32_t u32()
    {
        const uint32_t lo = u16();
        return lo | (static_cast<uint32_t>(u16()) << 16);
    }
    template <class E>
    E e8()
    {
        return static_cast<E>(u8());
    }
    template <size_t N>
    void arr(std::array<uint8_t, N> &a)
    {
        for (auto &b : a) {
            b = u8();
        }
    }
    const uint8_t *rest() const { return p_ + i_; }
    size_t remaining() const { return short_ ? 0 : n_ - i_; }
    // All fields were present and nothing is left over.
    bool exact() const { return !short_ && i_ == n_; }
    bool complete() const { return !short_; }

private:
    const uint8_t *p_;
    size_t n_;
    size_t i_ = 0;
    bool short_ = false;
};

}  // namespace

// ---- session ---------------------------------------------------------------------

size_t encode(const Hello &m, uint8_t *out)
{
    Writer w(out);
    w.u8(m.major);
    w.u8(m.minor);
    size_t len = 0;
    while (len < kMaxProgramName && m.program[len]) {
        len++;
    }
    w.bytes(m.program.data(), len);
    return w.size();
}

bool decode(const uint8_t *p, size_t n, Hello &m)
{
    Reader r(p, n);
    m = Hello{};
    m.major = r.u8();
    m.minor = r.u8();
    if (!r.complete() || r.remaining() > kMaxProgramName) {
        return false;
    }
    std::memcpy(m.program.data(), r.rest(), r.remaining());
    return true;
}

size_t encode(const HelloReply &m, uint8_t *out)
{
    Writer w(out);
    w.u8(m.major);
    w.u8(m.minor);
    w.arr(m.firmware);
    w.u8(m.accepted ? 1 : 0);
    w.u8(m.flash_mb);
    w.u16(m.chip_revision);
    w.arr(m.awdl_mac);
    w.e8(m.reset_reason);
    return w.size();
}

bool decode(const uint8_t *p, size_t n, HelloReply &m)
{
    Reader r(p, n);
    m.major = r.u8();
    m.minor = r.u8();
    r.arr(m.firmware);
    m.accepted = r.u8() != 0;
    m.flash_mb = r.u8();
    m.chip_revision = r.u16();
    r.arr(m.awdl_mac);
    m.reset_reason = r.e8<ResetReason>();
    return r.exact();
}

// ---- connections -----------------------------------------------------------------

size_t encode(const Connect &m, uint8_t *out)
{
    Writer w(out);
    w.u16(m.conn);
    w.arr(m.addr);
    w.u16(m.port);
    return w.size();
}

bool decode(const uint8_t *p, size_t n, Connect &m)
{
    Reader r(p, n);
    m.conn = r.u16();
    r.arr(m.addr);
    m.port = r.u16();
    return r.exact();
}

size_t encode(const Connected &m, uint8_t *out)
{
    Writer w(out);
    w.u16(m.conn);
    w.e8(m.result);
    return w.size();
}

bool decode(const uint8_t *p, size_t n, Connected &m)
{
    Reader r(p, n);
    m.conn = r.u16();
    m.result = r.e8<ConnResult>();
    return r.exact();
}

size_t encode(const Incoming &m, uint8_t *out)
{
    Writer w(out);
    w.u16(m.conn);
    w.arr(m.addr);
    w.arr(m.mac);
    return w.size();
}

bool decode(const uint8_t *p, size_t n, Incoming &m)
{
    Reader r(p, n);
    m.conn = r.u16();
    r.arr(m.addr);
    r.arr(m.mac);
    return r.exact();
}

size_t encode(const Data &m, uint8_t *out)
{
    Writer w(out);
    w.u16(m.conn);
    w.bytes(m.bytes, m.len);
    return w.size();
}

bool decode(const uint8_t *p, size_t n, Data &m)
{
    Reader r(p, n);
    m.conn = r.u16();
    if (!r.complete() || r.remaining() > kMaxData) {
        return false;
    }
    m.bytes = r.rest();
    m.len = r.remaining();
    return true;
}

size_t encode(const Credit &m, uint8_t *out)
{
    Writer w(out);
    w.u16(m.conn);
    w.u32(m.bytes);
    return w.size();
}

bool decode(const uint8_t *p, size_t n, Credit &m)
{
    Reader r(p, n);
    m.conn = r.u16();
    m.bytes = r.u32();
    return r.exact();
}

size_t encode(const Received &m, uint8_t *out)
{
    Writer w(out);
    w.u32(m.bytes);
    return w.size();
}

bool decode(const uint8_t *p, size_t n, Received &m)
{
    Reader r(p, n);
    m.bytes = r.u32();
    return r.exact();
}

size_t encode(const Done &m, uint8_t *out)
{
    Writer w(out);
    w.u16(m.conn);
    return w.size();
}

bool decode(const uint8_t *p, size_t n, Done &m)
{
    Reader r(p, n);
    m.conn = r.u16();
    return r.exact();
}

size_t encode(const Abort &m, uint8_t *out)
{
    Writer w(out);
    w.u16(m.conn);
    w.e8(m.reason);
    return w.size();
}

bool decode(const uint8_t *p, size_t n, Abort &m)
{
    Reader r(p, n);
    m.conn = r.u16();
    m.reason = r.e8<ConnResult>();
    return r.exact();
}

// ---- AirDrop ---------------------------------------------------------------------

size_t encode(const Receivers &m, uint8_t *out)
{
    Writer w(out);
    const uint8_t count = m.count < kMaxReceivers ? m.count : kMaxReceivers;
    w.u8(count);
    for (size_t i = 0; i < count; i++) {
        w.arr(m.list[i].mac);
        w.u8(static_cast<uint8_t>(m.list[i].rssi));
    }
    return w.size();
}

bool decode(const uint8_t *p, size_t n, Receivers &m)
{
    Reader r(p, n);
    m = Receivers{};
    m.count = r.u8();
    if (m.count > kMaxReceivers) {
        return false;
    }
    for (size_t i = 0; i < m.count; i++) {
        r.arr(m.list[i].mac);
        m.list[i].rssi = static_cast<int8_t>(r.u8());
    }
    return r.exact();
}

size_t encode(const RadioState &m, uint8_t *out)
{
    Writer w(out);
    w.e8(m.mode);
    w.u8(m.channel);
    w.u8(m.devices);
    return w.size();
}

bool decode(const uint8_t *p, size_t n, RadioState &m)
{
    Reader r(p, n);
    m.mode = r.e8<RadioMode>();
    m.channel = r.u8();
    m.devices = r.u8();
    return r.exact();
}

// ---- settings --------------------------------------------------------------------

size_t encode(const Set &m, uint8_t *out)
{
    Writer w(out);
    w.e8(m.key);
    w.bytes(m.value.data(), m.len < kMaxSettingValue ? m.len : kMaxSettingValue);
    return w.size();
}

bool decode(const uint8_t *p, size_t n, Set &m)
{
    Reader r(p, n);
    m = Set{};
    m.key = r.e8<SettingKey>();
    if (!r.complete() || r.remaining() > kMaxSettingValue) {
        return false;
    }
    m.len = static_cast<uint8_t>(r.remaining());
    std::memcpy(m.value.data(), r.rest(), m.len);
    return true;
}

size_t encode(const Get &m, uint8_t *out)
{
    Writer w(out);
    w.e8(m.key);
    return w.size();
}

bool decode(const uint8_t *p, size_t n, Get &m)
{
    Reader r(p, n);
    m.key = r.e8<SettingKey>();
    return r.exact();
}

size_t encode(const Value &m, uint8_t *out)
{
    Writer w(out);
    w.e8(m.key);
    w.e8(m.result);
    w.bytes(m.value.data(), m.len < kMaxSettingValue ? m.len : kMaxSettingValue);
    return w.size();
}

bool decode(const uint8_t *p, size_t n, Value &m)
{
    Reader r(p, n);
    m = Value{};
    m.key = r.e8<SettingKey>();
    m.result = r.e8<SettingResult>();
    if (!r.complete() || r.remaining() > kMaxSettingValue) {
        return false;
    }
    m.len = static_cast<uint8_t>(r.remaining());
    std::memcpy(m.value.data(), r.rest(), m.len);
    return true;
}

// ---- diagnostics -----------------------------------------------------------------

size_t encode(const StatsRequest &m, uint8_t *out)
{
    Writer w(out);
    w.u8(m.areas);
    return w.size();
}

bool decode(const uint8_t *p, size_t n, StatsRequest &m)
{
    Reader r(p, n);
    m.areas = r.u8();
    return r.exact();
}

size_t encode(const Stats &m, uint8_t *out)
{
    Writer w(out);
    w.bytes(m.entries, m.len < kMaxPayload ? m.len : kMaxPayload);
    return w.size();
}

bool decode(const uint8_t *p, size_t n, Stats &m)
{
    m.entries = p;
    m.len = n;
    return n <= kMaxPayload;
}

size_t put_stat(uint8_t *out, size_t len, size_t cap, StatKey key, uint32_t value)
{
    if (len + 6 > cap) {
        return len;
    }
    Writer w(&out[len]);
    w.e8(key);
    w.u8(4);
    w.u32(value);
    return len + w.size();
}

size_t encode(const Log &m, uint8_t *out)
{
    Writer w(out);
    w.e8(m.level);
    w.bytes(m.text, m.len < kMaxPayload - 1 ? m.len : kMaxPayload - 1);
    return w.size();
}

bool decode(const uint8_t *p, size_t n, Log &m)
{
    Reader r(p, n);
    m.level = r.e8<LogLevel>();
    if (!r.complete()) {
        return false;
    }
    m.text = reinterpret_cast<const char *>(r.rest());
    m.len = r.remaining();
    return true;
}

size_t encode(const LogLevelSet &m, uint8_t *out)
{
    Writer w(out);
    w.e8(m.lowest);
    return w.size();
}

bool decode(const uint8_t *p, size_t n, LogLevelSet &m)
{
    Reader r(p, n);
    m.lowest = r.e8<LogLevel>();
    return r.exact();
}

// ---- errors ----------------------------------------------------------------------

size_t encode(const ProtocolError &m, uint8_t *out)
{
    Writer w(out);
    w.e8(m.kind);
    w.e8(m.type);
    return w.size();
}

bool decode(const uint8_t *p, size_t n, ProtocolError &m)
{
    Reader r(p, n);
    m.kind = r.e8<ProtocolErrorKind>();
    m.type = r.e8<MsgType>();
    return r.exact();
}

}  // namespace c5::link
