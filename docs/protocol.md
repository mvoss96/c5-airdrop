# USB protocol

How the PC program and the stick talk over the stick's native USB port (a USB serial
device). The code is in `firmware/core` (`link_*`); the PC program uses the same code.

## Rules

| Topic | Rule |
|---|---|
| Finding the stick | Four stages: (1) filter USB ID 303a:1001 without opening any port; (2) skip ports another program has open (Windows: exclusive open fails; Linux: check `/proc/*/fd` first, then open with `flock`); (3) send the handshake to the remaining candidates, our firmware answers; (4) no answer: show "unknown Espressif device", identify and flash only on the user's click |
| Handshake | The PC program speaks first. PC sends protocol version and program version; the stick answers with protocol version, firmware version, board data (flash size, chip revision), AWDL address and reset reason. While firmware and PC program are below version 1.0 there is no backward compatibility: the protocol version (major.minor) must match exactly. On a mismatch the stick is not served and the PC program offers the firmware update |
| Sign of life | Every frame counts. After 1 s without traffic the PC sends a ping, the stick answers. After 3 s without any frame the other side counts as gone |
| Connections | Whoever starts a connection assigns its number; one bit marks the side. 16-bit numbers, counted up, never reused within a session. Two ways to close: "done" (no more data from me; the other side may still send) and "abort" (with reason). At most 6 connections at once |
| Flow control | Credit per connection in both directions. The receiver grants bytes, the sender never exceeds them. PC to stick: the stick grants, the sum stays below its USB RX buffer (32 KB), credit returns once lwIP has taken the data. Stick to PC: the PC grants; the stick reads from a socket only what it may pass on. The PC's reader also confirms the Data bytes it has read (Received), and the stick keeps the unconfirmed ones below 14 KB: Windows' USB serial driver holds only 16 KB while the program does not read and then drops a packet |
| Messages | Session: handshake and answer, ping/pong, received. Connections: connect, connected/failed, new incoming connection, data, credit, done/abort. AirDrop: receiver list (on change), wake, radio state (on change: listening/ready, channel, Apple devices in range). Settings: set/get (country, channel). Diagnostics: statistics on request; log. Maintenance: reboot. Errors: protocol error |
| Log | Warnings and errors always; everything else on request |
| Errors | Unknown message or wrong length: report and ignore. Data for an unknown connection or beyond the credit: abort that connection. Corrupted frame (CRC or COBS): report and restart the session |
| Framing | 1 byte message type, payload by type, CRC-16/CCITT-FALSE. Numbers little-endian; IPv6 addresses and MACs as raw bytes. Payload at most 4096 bytes in both directions. Type numbers in groups: 0x0_ session, 0x1_ connections, 0x2_ AirDrop, 0x3_ settings, 0x4_ diagnostics, 0x5_ maintenance, 0x7_ errors |
| Enums | Every kind of value is an enum: message types, error codes, setting keys, radio states, log levels, statistics areas, protocol error kinds |

## Message layout

Connection numbers are 2 bytes; the top bit is set when the PC assigned the number.

| Type | Name | Direction | Payload |
|---|---|---|---|
| 0x01 | Handshake | PC to stick | protocol version (major, minor: 1 byte each), PC program version as text |
| 0x02 | Handshake answer | stick to PC | protocol version; firmware version (3 bytes); accepted yes/no; board: flash size in MB, chip revision; AWDL MAC; reset reason |
| 0x03, 0x04 | Ping, pong | both | none |
| 0x05 | Received | PC to stick | Data bytes of all connections the PC has read from USB in this session (4, wraps); the stick keeps at most 14 KB unconfirmed, below what Windows' USB serial driver buffers |
| 0x10 | Connect | PC to stick | number, IPv6 address, port |
| 0x11 | Connected / failed | stick to PC | number, result (0 = ok, otherwise error code) |
| 0x12 | New incoming connection | stick to PC | number, IPv6 address and MAC of the Apple device |
| 0x13 | Data | both | number, then up to 4094 bytes |
| 0x14 | Credit | both | number, bytes (4) |
| 0x15 | Done | both | number |
| 0x16 | Abort | both | number, reason |
| 0x20 | Receiver list | stick to PC | count, then MAC and signal strength per device |
| 0x21 | Wake | PC to stick | none |
| 0x22 | Radio state | stick to PC | state (listening / ready), channel, number of Apple devices in range |
| 0x30, 0x31, 0x32 | Set, get, value | PC to stick, answer stick to PC | key (1 = country, 2 ASCII letters; 2 = channel, 1 byte: 6, 44 or 149, not stored; 3 = LED, 1 byte: 0 off, 1 on during data traffic, 2 always on, not stored, starts on 1; 4 = LED pin, 1 byte: GPIO 0 to 10 or 23 to 27, plus 0x80 for an LED that lights on a low level, or 255 for none, stored, starts on 255), value |
| 0x40, 0x41 | Request statistics, statistics | PC to stick, answer stick to PC | which areas; values as key, length, value |
| 0x42 | Log | stick to PC | level, text |
| 0x43 | Log level | PC to stick | lowest level to send (default warning) |
| 0x50 | Reboot | PC to stick | none |
| 0x70 | Protocol error | both | kind (unknown type, wrong length, corrupted frame), type of the offending message |

Error codes for "failed" and "abort": timeout, refused, unreachable, no free slot, bad
request, protocol violation, session ended.
