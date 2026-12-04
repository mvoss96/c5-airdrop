/*
 * Every kind of value in the USB protocol between stick and PC program, as enums with a
 * fixed size. Layout of each message: link_msg.hpp; decisions: docs/plan.md.
 */
#pragma once
#include <cstdint>

namespace c5::link {

// Below version 1.0 both sides must speak the same major.minor version: there is no
// compatibility with older ones. The PC program offers the firmware update instead.
constexpr uint8_t kProtocolMajor = 1;
constexpr uint8_t kProtocolMinor = 4;

enum class MsgType : uint8_t {
    // session
    Hello = 0x01,               // PC to stick
    HelloReply = 0x02,          // stick to PC
    Ping = 0x03,
    Pong = 0x04,
    Received = 0x05,            // PC to stick: Data bytes read from USB so far
    // connections
    Connect = 0x10,             // PC to stick
    Connected = 0x11,           // stick to PC: established or failed
    Incoming = 0x12,            // stick to PC: an Apple device connected
    Data = 0x13,
    Credit = 0x14,
    Done = 0x15,                // no more data from this side
    Abort = 0x16,
    // AirDrop
    Receivers = 0x20,           // stick to PC
    Wake = 0x21,                // PC to stick
    RadioState = 0x22,          // stick to PC
    // settings
    Set = 0x30,                 // PC to stick
    Get = 0x31,                 // PC to stick
    Value = 0x32,               // stick to PC: answer to Set and Get
    // diagnostics
    StatsRequest = 0x40,        // PC to stick
    Stats = 0x41,               // stick to PC
    Log = 0x42,                 // stick to PC
    LogLevel = 0x43,            // PC to stick
    // maintenance
    Reboot = 0x50,              // PC to stick
    // errors
    ProtocolError = 0x70,
};

// Result of Connect, and reason of Abort.
enum class ConnResult : uint8_t {
    Ok = 0,
    Timeout = 1,
    Refused = 2,
    Unreachable = 3,
    NoSlot = 4,
    BadRequest = 5,
    ProtocolViolation = 6,
    SessionEnded = 7,
};

enum class SettingKey : uint8_t {
    Country = 1,                // two ASCII letters, e.g. "DE"
    Channel = 2,                // one byte: 6, 44 or 149; not stored; starts on 44, 6 without 5 GHz
    Led = 3,                    // one byte, LedMode; not stored; starts on Traffic
    LedPin = 4,                 // one byte, an LED setting (below) or kNoLedPin; stored; starts on kNoLedPin
};

enum class LedMode : uint8_t {
    Off = 0,
    Traffic = 1,                // on while data frames go to or come from a peer
    On = 2,                     // on while the firmware runs
};

constexpr uint8_t kNoLedPin = 0xff;

// An LED setting is the LED's GPIO, plus kLedActiveLow when the LED lights on a low level
// (wired from 3V3 to the GPIO, as on the ESP32-C5 SuperMini).
constexpr uint8_t kLedActiveLow = 0x80;

constexpr uint8_t led_gpio(uint8_t setting)
{
    return setting & static_cast<uint8_t>(~kLedActiveLow);
}

constexpr bool led_active_low(uint8_t setting)
{
    return (setting & kLedActiveLow) != 0;
}

// A GPIO of the ESP32-C5 an LED may be set on: not USB (13, 14), flash and PSRAM
// (15 to 22), UART0 (11, 12) or the BOOT button (28), which boards wire straight to GND.
constexpr bool led_pin_allowed(uint8_t pin)
{
    return pin <= 10 || (pin >= 23 && pin <= 27);
}

// An LED setting the stick takes: kNoLedPin, or an allowed GPIO with either polarity.
constexpr bool led_setting_allowed(uint8_t setting)
{
    return setting == kNoLedPin || led_pin_allowed(led_gpio(setting));
}

enum class SettingResult : uint8_t {
    Ok = 0,
    UnknownKey = 1,
    BadValue = 2,
};

enum class RadioMode : uint8_t {
    Listening = 0,              // only listens: no PC program, or no country set yet
    Ready = 1,                  // announces AirDrop and transmits
};

enum class LogLevel : uint8_t {
    Error = 1,
    Warning = 2,
    Info = 3,
    Debug = 4,
};

// Areas of a statistics request; combined as bits.
enum class StatsArea : uint8_t {
    Radio = 0x01,
    Memory = 0x02,
    Cpu = 0x04,
    Link = 0x08,
};

// Keys of the statistics entries; every value is 4 bytes. High nibble = area.
enum class StatKey : uint8_t {
    // StatsArea::Radio
    RxAction = 0x01,            // AWDL action frames received
    RxDropped = 0x02,           // frames lost because the receive buffer was full
    RxData = 0x03,              // AWDL data frames received
    RxToUs = 0x04,              // data frames addressed to us, passed to lwIP
    RxMdns = 0x05,              // mDNS queries received
    TxOk = 0x06,                // frames sent and acknowledged
    TxFail = 0x07,              // frames the driver gave up on
    TxRefused = 0x08,           // frames the driver did not accept
    TxMifs = 0x09,              // MIFs sent
    MdnsReplies = 0x0a,         // mDNS answers sent
    NetTxDropped = 0x0b,        // IPv6 packets lwIP sent that were dropped (queue full, no MAC)
    NetRxLost = 0x0c,           // received IPv6 packets lost (no buffer, lwIP queue full)
    // StatsArea::Memory, bytes
    HeapFree = 0x11,
    HeapMin = 0x12,             // lowest free heap since start
    HeapLargest = 0x13,         // largest free block
    // StatsArea::Cpu
    UptimeMs = 0x21,
    // run time per task in microseconds since start (wraps at 2^32; take differences)
    IdleUs = 0x22,
    RadioTaskUs = 0x23,
    ConnTaskUs = 0x24,
    TcpipTaskUs = 0x25,
    WifiTaskUs = 0x26,
    // StatsArea::Link
    FramesRx = 0x31,            // valid frames from the PC in this session
    FramesTx = 0x32,
    Corrupted = 0x33,           // corrupted frames since start
    ProtocolErrors = 0x34,      // protocol errors reported since start
    ConnsOpen = 0x35,
    UsbTimeouts = 0x36,         // frames the PC did not take in time, since start
    SessionTimeouts = 0x37,     // sessions ended because the PC fell silent, since start
    // where the connection task spends its time, since start
    Loops = 0x38,               // passes through its main loop
    SelectMs = 0x39,            // waiting in select() for sockets
    UsbSendMs = 0x3a,           // waiting for room in the USB send buffer
    SocketWriteMs = 0x3b,       // handing PC data to sockets
    BytesToPc = 0x3c,           // connection data sent to the PC
    BytesFromPc = 0x3d,         // connection data from the PC handed to sockets
};

enum class ProtocolErrorKind : uint8_t {
    UnknownType = 1,
    BadLength = 2,
    CorruptedFrame = 3,
};

enum class ResetReason : uint8_t {
    Other = 0,
    PowerOn = 1,
    Software = 2,
    Panic = 3,
    Watchdog = 4,
    Brownout = 5,
};

}  // namespace c5::link
