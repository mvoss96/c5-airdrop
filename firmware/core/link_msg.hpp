/*
 * Messages of the USB protocol: one struct per message with encode (payload bytes) and
 * decode (checks the length). Layout: docs/plan.md, "Message layout". Numbers are
 * little-endian; addresses are raw bytes; a text or value field is always last and takes
 * the rest of the payload.
 *
 * decode accepts enum values it does not know; the caller treats them as unknown.
 * Messages without payload (Ping, Pong, Wake, Reboot) have no struct.
 */
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

#include "link_codec.hpp"
#include "link_types.hpp"

namespace c5::link {

using Mac = std::array<uint8_t, 6>;
using Ipv6 = std::array<uint8_t, 16>;
using ConnId = uint16_t;

constexpr ConnId kConnFromPc = 0x8000;          // set in numbers the PC assigned
constexpr size_t kMaxData = kMaxPayload - 2;    // data bytes per Data message
constexpr size_t kMaxReceivers = 8;
constexpr size_t kMaxProgramName = 31;
constexpr size_t kMaxSettingValue = 16;

struct Hello {
    static constexpr MsgType kType = MsgType::Hello;
    uint8_t major = kProtocolMajor;
    uint8_t minor = kProtocolMinor;
    std::array<char, kMaxProgramName + 1> program{};    // PC program version, text
};

struct HelloReply {
    static constexpr MsgType kType = MsgType::HelloReply;
    uint8_t major = kProtocolMajor;
    uint8_t minor = kProtocolMinor;
    std::array<uint8_t, 3> firmware{};          // major, minor, patch
    bool accepted = false;                      // false: another protocol version
    uint8_t flash_mb = 0;
    uint16_t chip_revision = 0;
    Mac awdl_mac{};
    ResetReason reset_reason = ResetReason::Other;
};

struct Connect {
    static constexpr MsgType kType = MsgType::Connect;
    ConnId conn = 0;
    Ipv6 addr{};
    uint16_t port = 0;
};

struct Connected {
    static constexpr MsgType kType = MsgType::Connected;
    ConnId conn = 0;
    ConnResult result = ConnResult::Ok;
};

struct Incoming {
    static constexpr MsgType kType = MsgType::Incoming;
    ConnId conn = 0;
    Ipv6 addr{};
    Mac mac{};
};

// Points into the payload it was decoded from.
struct Data {
    static constexpr MsgType kType = MsgType::Data;
    ConnId conn = 0;
    const uint8_t *bytes = nullptr;
    size_t len = 0;
};

struct Credit {
    static constexpr MsgType kType = MsgType::Credit;
    ConnId conn = 0;
    uint32_t bytes = 0;
};

// Data bytes of all connections the PC has read from USB in this session; wraps at 2^32.
struct Received {
    static constexpr MsgType kType = MsgType::Received;
    uint32_t bytes = 0;
};

struct Done {
    static constexpr MsgType kType = MsgType::Done;
    ConnId conn = 0;
};

struct Abort {
    static constexpr MsgType kType = MsgType::Abort;
    ConnId conn = 0;
    ConnResult reason = ConnResult::Ok;
};

struct ReceiverEntry {
    Mac mac{};
    int8_t rssi = 0;
};

struct Receivers {
    static constexpr MsgType kType = MsgType::Receivers;
    uint8_t count = 0;
    std::array<ReceiverEntry, kMaxReceivers> list{};
};

struct RadioState {
    static constexpr MsgType kType = MsgType::RadioState;
    RadioMode mode = RadioMode::Listening;
    uint8_t channel = 0;
    uint8_t devices = 0;                        // Apple devices in range
};

struct Set {
    static constexpr MsgType kType = MsgType::Set;
    SettingKey key = SettingKey::Country;
    uint8_t len = 0;
    std::array<uint8_t, kMaxSettingValue> value{};
};

struct Get {
    static constexpr MsgType kType = MsgType::Get;
    SettingKey key = SettingKey::Country;
};

struct Value {
    static constexpr MsgType kType = MsgType::Value;
    SettingKey key = SettingKey::Country;
    SettingResult result = SettingResult::Ok;
    uint8_t len = 0;
    std::array<uint8_t, kMaxSettingValue> value{};
};

struct StatsRequest {
    static constexpr MsgType kType = MsgType::StatsRequest;
    uint8_t areas = 0;                          // StatsArea bits
};

// Values as key (1), length (1), value; the keys are defined together with the statistics.
// Points into the payload it was decoded from.
struct Stats {
    static constexpr MsgType kType = MsgType::Stats;
    const uint8_t *entries = nullptr;
    size_t len = 0;
};

// Points into the payload it was decoded from.
struct Log {
    static constexpr MsgType kType = MsgType::Log;
    LogLevel level = LogLevel::Info;
    const char *text = nullptr;
    size_t len = 0;
};

struct LogLevelSet {
    static constexpr MsgType kType = MsgType::LogLevel;
    LogLevel lowest = LogLevel::Warning;        // send this level and more severe ones
};

struct ProtocolError {
    static constexpr MsgType kType = MsgType::ProtocolError;
    ProtocolErrorKind kind = ProtocolErrorKind::UnknownType;
    MsgType type = MsgType::Ping;               // type of the offending message
};

// Write the payload into out (kMaxPayload bytes); returns its length.
size_t encode(const Hello &m, uint8_t *out);
size_t encode(const HelloReply &m, uint8_t *out);
size_t encode(const Connect &m, uint8_t *out);
size_t encode(const Connected &m, uint8_t *out);
size_t encode(const Incoming &m, uint8_t *out);
size_t encode(const Data &m, uint8_t *out);
size_t encode(const Credit &m, uint8_t *out);
size_t encode(const Received &m, uint8_t *out);
size_t encode(const Done &m, uint8_t *out);
size_t encode(const Abort &m, uint8_t *out);
size_t encode(const Receivers &m, uint8_t *out);
size_t encode(const RadioState &m, uint8_t *out);
size_t encode(const Set &m, uint8_t *out);
size_t encode(const Get &m, uint8_t *out);
size_t encode(const Value &m, uint8_t *out);
size_t encode(const StatsRequest &m, uint8_t *out);
size_t encode(const Stats &m, uint8_t *out);
size_t encode(const Log &m, uint8_t *out);
size_t encode(const LogLevelSet &m, uint8_t *out);
size_t encode(const ProtocolError &m, uint8_t *out);

// Read a payload; false if its length does not fit the message.
bool decode(const uint8_t *p, size_t n, Hello &m);
bool decode(const uint8_t *p, size_t n, HelloReply &m);
bool decode(const uint8_t *p, size_t n, Connect &m);
bool decode(const uint8_t *p, size_t n, Connected &m);
bool decode(const uint8_t *p, size_t n, Incoming &m);
bool decode(const uint8_t *p, size_t n, Data &m);
bool decode(const uint8_t *p, size_t n, Credit &m);
bool decode(const uint8_t *p, size_t n, Received &m);
bool decode(const uint8_t *p, size_t n, Done &m);
bool decode(const uint8_t *p, size_t n, Abort &m);
bool decode(const uint8_t *p, size_t n, Receivers &m);
bool decode(const uint8_t *p, size_t n, RadioState &m);
bool decode(const uint8_t *p, size_t n, Set &m);
bool decode(const uint8_t *p, size_t n, Get &m);
bool decode(const uint8_t *p, size_t n, Value &m);
bool decode(const uint8_t *p, size_t n, StatsRequest &m);
bool decode(const uint8_t *p, size_t n, Stats &m);
bool decode(const uint8_t *p, size_t n, Log &m);
bool decode(const uint8_t *p, size_t n, LogLevelSet &m);
bool decode(const uint8_t *p, size_t n, ProtocolError &m);

// Append one statistics entry (key, length 4, value) to out[0..len); returns the new
// length, or len unchanged if the entry does not fit into cap.
size_t put_stat(uint8_t *out, size_t len, size_t cap, StatKey key, uint32_t value);

// A whole frame for message m; payload is scratch space of kMaxPayload bytes, frame needs
// kFrameMax bytes. Returns the frame length.
template <class M>
size_t encode_frame(const M &m, uint8_t *payload, uint8_t *frame)
{
    return frame_encode(M::kType, payload, encode(m, payload), frame);
}

}  // namespace c5::link
