# Firmware and PC program: decisions

Decisions made for the firmware and the PC program, nothing else. Verified facts and the
rules that follow from them are in [lessons.md](lessons.md). Decided on 2026-11-04.

## Functions

| | Decision |
|---|---|
| Directions | Receiving and sending |
| Concurrency | One transfer at a time; further senders wait at "Waiting..." |
| Without the PC program | Invisible; the stick does not transmit at all, it only listens |
| Updates | The PC program detects any C5 and flashes it through the ROM bootloader (first install, update, recovery). It enters the bootloader the way esptool does by default (reset sequence over the USB control lines), the same for our firmware, other firmware or none; it closes its own session first |
| Update content | Bootloader, partition table and firmware are written one by one, so the settings (NVS) stay. The firmware comes with the PC program. The PC program offers an update when the stick's version differs from the one it brings; with a protocol version that does not match (see USB protocol, Handshake) the update is required |
| Diagnostics | On request, also in the release build |
| Address | New random address at every plug-in (AWDL and BLE) |
| Memory | No PSRAM support: it costs throughput on every board (lessons.md). Boards with PSRAM run and leave it unused |

## Constraints

| | Decision |
|---|---|
| Hardware | Any ESP32-C5 board over its native USB port; the SuperMini stick is the reference. No other ESP32 chip |
| PC systems | Windows 11, Linux x86-64, Linux ARM; no driver, no administrator rights on Windows |
| Countries | Worldwide; channel and power per country |
| Speed (reference stick) | Receive >= 0.9 MB/s, send >= 0.74 MB/s, prompt <= 2 s |
| Start | < 2 s |
| Project | Open source |

## Structure

| # | Decision |
|---|---|
| 1 | Decision code and hardware code separated; unit tests for the decision code. No record-and-replay simulation in v1 |
| 2 | Everything rewritten, with lessons.md as the spec; stored reference values (`firmware/tests/reference`) safeguard the details |
| 3 | USB protocol redesigned, keeping the proven framing (COBS, CRC, zero-byte delimiters) |
| 4 | Two main tasks (radio, high priority; connections with USB and sockets), a BLE helper, only messages between them |
| 5 | One firmware for all C5 boards; exactly one data stream; no PSRAM support (see Functions, Memory) |
| 6 | Updates through the ROM bootloader |
| 7 | Country and channel from the PC; the stick starts on channel 44 and knows nothing else about channels |
| - | TCP on the stick; TLS, HTTP and AirDrop logic in the PC program |
| 8 | Language C++17: no exceptions, no RTTI, no STL containers that allocate on the heap; `enum class` with a fixed size for every kind of value, namespaces instead of prefixes |

## USB protocol

| # | Topic | Decision |
|---|---|---|
| 1 | Finding the stick | Four stages: (1) filter USB ID 303a:1001 without opening any port; (2) skip ports another program has open (Windows: exclusive open fails; Linux: check `/proc/*/fd` first, then open with `flock`); (3) send the handshake to the remaining candidates, our firmware answers; (4) no answer: show "unknown Espressif device", identify and flash only on the user's click |
| 1 | Handshake | The PC program speaks first. PC sends protocol version and program version; the stick answers with protocol version, firmware version, board data (flash size, chip revision), AWDL address and reset reason. While firmware and PC program are below version 1.0 there is no backward compatibility: the protocol version (major.minor) must match exactly. On a mismatch the stick is not served and the PC program offers the firmware update |
| 2 | Sign of life | Every frame counts. After 1 s without traffic the PC sends a ping, the stick answers. After 3 s without any frame the other side counts as gone |
| 3 | Connections | Whoever starts a connection assigns its number; one bit marks the side. 16-bit numbers, counted up, never reused within a session. Two ways to close: "done" (no more data from me; the other side may still send) and "abort" (with reason). At most 6 connections at once |
| 4 | Flow control | Credit per connection in both directions. The receiver grants bytes, the sender never exceeds them. PC to stick: the stick grants, the sum stays below its USB RX buffer (32 KB), credit returns once lwIP has taken the data. Stick to PC: the PC grants; the stick reads from a socket only what it may pass on. The PC's reader also confirms the Data bytes it has read (Received), and the stick keeps the unconfirmed ones below 14 KB: Windows' USB serial driver holds only 16 KB while the program does not read and then drops a packet |
| 5 | Messages | Session: handshake and answer, ping/pong, received. Connections: connect, connected/failed, new incoming connection, data, credit, done/abort. AirDrop: receiver list (on change), wake, radio state (on change: listening/ready, channel, Apple devices in range). Settings: set/get (country, channel). Diagnostics: statistics on request; log. Maintenance: reboot. Errors: protocol error |
| 5 | Log | Warnings and errors always; everything else on request |
| 6 | Errors | Unknown message or wrong length: report and ignore. Data for an unknown connection or beyond the credit: abort that connection. Corrupted frame (CRC or COBS): report and restart the session |
| 7 | Framing | 1 byte message type, payload by type, CRC-16/CCITT-FALSE. Numbers little-endian; IPv6 addresses and MACs as raw bytes. Payload at most 4096 bytes in both directions. Type numbers in groups: 0x0_ session, 0x1_ connections, 0x2_ AirDrop, 0x3_ settings, 0x4_ diagnostics, 0x5_ maintenance, 0x7_ errors |
| 7 | Enums | Every kind of value is an enum: message types, error codes, setting keys, radio states, log levels, statistics areas, protocol error kinds |

### Message layout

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
| 0x30, 0x31, 0x32 | Set, get, value | PC to stick, answer stick to PC | key (1 = country, 2 ASCII letters; 2 = channel, 1 byte: 6, 44 or 149, not stored; 3 = LED, 1 byte: 0 off, 1 on during data traffic, 2 always on, not stored, starts on 1; 4 = LED pin, 1 byte: GPIO 0 to 10 or 23 to 27, or 255 for none, stored, starts on 255), value |
| 0x40, 0x41 | Request statistics, statistics | PC to stick, answer stick to PC | which areas; values as key, length, value |
| 0x42 | Log | stick to PC | level, text |
| 0x43 | Log level | PC to stick | lowest level to send (default warning) |
| 0x50 | Reboot | PC to stick | none |
| 0x70 | Protocol error | both | kind (unknown type, wrong length, corrupted frame), type of the offending message |

Error codes for "failed" and "abort": timeout, refused, unreachable, no free slot, bad
request, protocol violation, session ended.

## Implementation order

Layer by layer from the bottom; M1 to M7 are done. M1: decision code with unit tests on
the PC (AWDL frames, phase estimate, peers and meshes, send windows, mDNS, protocol
encoding, credit logic), giving the same bytes as the stored reference values. M2:
listening without transmitting, start under 2 s. M3: USB protocol v2 on the stick, with
an echo service on `::1` port 7 in the test build; late close, killed PC program,
corrupted frame, reopened port and exhausted credit are handled. M4: receiving; the stick
transmits only while a session is active and the PC has set a country. M5: sending (BLE
wake, outgoing connections). M6: update and recovery of any C5, settings kept. M7: channel
set by the PC at run time.

## PC program

| | Decision |
|---|---|
| Split | A core library, identical on Windows and Linux: finding and flashing the stick, USB protocol, TLS/HTTP, AirDrop receiving and sending, storing files, settings. On Windows one process holds the core and the front end (status icon, notifications, accept/decline, device picker). On Linux the core runs without a front end |
| Without administrator rights | Windows: the program starts at login (user autostart entry), not a Windows service. Linux: a `systemd --user` service |
| Second instance | "Send to" starts the program again; this instance passes the file paths to the running one over a local interface reachable only by the user (Windows named pipe, Linux Unix socket) and exits. The interface carries only that; it can grow into a full front-end interface if Linux gets a front end |
| First version | Receiving with a notification, accept/decline, files into Downloads; sending from "Send to" with a device picker; status icon; firmware update with one click. Windows first; on Linux the service without a front end |
| Language | C++, so the PC program uses the firmware's protocol code (`firmware/core`) unchanged and both share its tests. Python was ruled out because every user would need a Python installation or a bundled environment |
| C++ rules | C++20 with the standard library: strings, containers, threads, `std::filesystem`; exceptions for real errors (files, network, TLS; C++/WinRT reports errors that way too). Code shared with the firmware keeps the firmware's rules |
| Licence | MIT for the whole project. Parts that follow ESP32Drop keep its ISC notice |
| Signing | Not signed at first; the README explains the SmartScreen warning. Once the project is public, apply to the SignPath Foundation (free signing for open-source projects), which MSIX for Windows stage 2 needs as well |
| Releases | Built by GitHub Actions: firmware, PC program and Velopack package together, so each release carries the firmware that matches its program |
| Windows front end | Windows' own means, no UI framework: status icon with `Shell_NotifyIcon`, notifications (accept/decline, preview, progress) as WinRT toasts through C++/WinRT, the device picker as a small Win32 window. OpenSSL ships as DLLs next to the program |
| Languages | The code holds every text in English, `tr(L"...")`, with `{0}` placeholders where a value goes into a sentence. `pc/lang/<code>.json` maps English text to the translation for each further language; the build compiles the files into the program (`pc/lang/embed.cmake`) and rejects a translation that drops a placeholder. The program speaks the Windows display language when it has that file, English otherwise; a missing text shows in English. Numbers follow the user's number format |
| Installation | Velopack: an installer from GitHub Releases that installs the program for the user without administrator rights or updates an existing installation; the program looks for updates itself. On Linux an AppImage. MSIX may follow for Windows stage 2 |
| Windows integration | Stage 1: "Send to" entry in the Explorer context menu. Stage 2: entry in the Windows 11 context menu and target in the Windows share dialog; both need a signed MSIX package |

### PC program: implementation order

Receiving first, through to the installer, so the risky parts (toasts, shortcut, installer)
came early. P0 to P7 are done; P8 is postponed.

| Step | Delivered |
|---|---|
| P0 | Skeleton: core, Windows and Linux folders; CMake and vcpkg; unit tests; MSVC and g++ builds in GitHub Actions, the firmware core's tests included |
| P1 | Stick link: finding the stick, handshake, sign of life, reconnecting after unplugging (noticed within 2 s), connections with credit, country and channel, log and statistics |
| P2 | Receiving on the command line: TLS server with its own certificate, HTTP, binary plist, DvZip/gzip and cpio, saving into Downloads; unit tests with recorded real requests |
| P3 | Windows front end for receiving: status icon, toast with preview, accept/decline and progress, autostart, single instance |
| P4 | Installer and release: Velopack package, Start menu shortcut with app ID (needed for toasts), release from GitHub Actions with the matching firmware, self-update |
| P5 | Settings window in the style of the Windows 11 settings: name shown on Apple devices (empty: the computer's name), folder for received files, start with Windows, the stick (port, firmware, country, channel), "About". Changes apply at once. The country comes from the Windows region and sets the channel; there is no country setting |
| P6 | Sending: BLE wake, receiver list, parallel /Discover, device picker, /Ask, cpio and DvZip packing, /Upload, "Send to" with hand-over through the pipe |
| P7 | Flasher: own ROM loader client (update, recovery, first install), settings kept; firmware releases come apart from the PC program (tag `fw-v<version>`, GitHub release "firmware" as a pre-release with firmware.tgz and firmware.txt); the tray app checks that release a minute after the start and twice a day and keeps a newer package of exactly its protocol version, the bundled one serving without internet; when the stick's firmware differs from the newest package it has, a notification offers the update once per start and the stick's card in the settings window has "Aktualisieren"; the card lists every Espressif device: sticks (the one in use is chosen with "Benutzen" and kept by its MAC), and devices without our firmware, which "Identifizieren" names by restarting them briefly into the ROM loader; an ESP32-C5 among them gets "Installieren", other chips show as not supported. No notification for those |
| P8 | To do: Linux `systemd --user` service, AppImage, Unix socket; done when receiving, sending and updating through the AppImage work on Linux. Postponed (2026-11-06): no Linux desktop to test on; the shared core already builds and is tested on Linux in CI |

Decided in their step: how Linux without a front end accepts or declines (P8), and the
channel per country (from P1; until then channel 44).

## Open facts to clarify or measure

- Which AWDL channel Apple uses in which country (for the PC program, decision 7).
- Whether entering download mode works on Linux. (Opening the port there does not reset
  the C5 when DTR stays set; lessons.md, "USB link".)
- Whether ESP-IDF lets TCP windows be adjusted per connection at run time.
- Whether an idle iPhone that receives from us can be brought onto its fast schedule
  (14 instead of 7 of 16 slots on our channel: about 700 instead of 375 KB/s). In use it
  always was; nothing we send changed it so far (lessons.md). No target for it yet.
- Whether the SignPath Foundation accepts the project, and what it requires (for signing
  and MSIX, Windows stage 2).
