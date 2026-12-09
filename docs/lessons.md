# Verified facts and rules

What was measured on real devices, and the rules the firmware (`firmware/`) and the PC
program (`pc/`) follow because of it. Each **Rule** fixed a failure seen on real devices;
**Apple** marks behaviour of Apple devices the design depends on. "Not isolated" means the
change was made together with others and its own effect is unknown. A version in
parentheses names the firmware release or protocol version that introduced a rule.

Devices: ESP32-C5 SuperMini (no PSRAM, 4 MB flash), iPhone 16, iPhone 7, iPad Air 4,
MacBook (macOS 27.2), Windows 11, and a Raspberry Pi 4 with nexmon firmware for
monitor-mode captures. Channel 44 in Germany unless stated. Rates are for a 6 MB video.

## Radio and AWDL

**Rule: run the radio as an unconnected STA whose MAC is the AWDL address.** The STA never
associates; it gives raw TX an interface and makes the chip ACK unicast frames sent to us.
A hidden soft AP sent a deauth for every frame an iPhone sent us; the change took
throughput from 27 to 170 KB/s. (platform/radio.cpp `start`)

**Rule: call `esp_wifi_set_band_mode` only after `esp_wifi_start`.** Before it, boot aborts.

**Rule: announce 20 MHz only.** HT capabilities 0x018c (no 40 MHz), operating class 115.
With the 40/80 MHz values Apple uses, peers sent wide frames the C5 cannot receive: 100 %
retries. (core/awdl_frame.cpp `build_mif`)

**Rule: send data frames only while the receiver listens on our channel.** Use the
receiver's own channel sequence, timed by its own frames. The mesh window (union of all
peers' slots) is not enough: a frame sent while the receiver is elsewhere gets no ACK, the
driver holds its buffer through all retries, and `esp_wifi_80211_tx` then fails with
`ESP_ERR_NO_MEM` for every data frame. (core/awdl_sched.cpp `may_send`)

**Rule: time data by the receiver's own frames, not by its mesh.** A frame's AW number and
tx counter give the sender's cycle start; each peer keeps the median of its last three
(`own_phase`, used for 1.5 s). Timing by the mesh the receiver named stalled transfers
when that mesh was not locked or not among those we follow. C5 -> Mac went from 324 to
451 KB/s with stalls to 484 to 520 KB/s without. (core/awdl_sync.cpp `own_phase`)

**Apple:** the tx counter is the time in TU to the end of the sender's slot (4 AW).

**Rule: keep a guard at the edges of a run of slots.** No TX in the first 1 ms and the last
12 ms on 5 GHz (`kWinLeadUs`, `kWinGuardUs`): frames at the end of an iPhone's window go
unanswered when it leaves (2 ms: 171 KB/s, 12 ms: 387 KB/s). On 2.4 GHz 4 ms
(`kWinGuard24Us`): a Mac then widened its channel-6 slots and the rate rose from about 40
to 174 KB/s (ESP32-S3).

**Rule: estimate the AW-cycle phase by consensus.** Every frame with sync parameters votes
for `(rx_ts - k*AW) mod AWC` in a 1024-bin histogram; the plateau centre is the cycle
start; all bins halve every 128 samples so a re-synced mesh can take over; at least 6
samples. The estimate is computed when a sample arrives: computing it on each of the
scheduler's 1000 requests a second cost 8 % CPU. (core/awdl_sync.hpp `Gauge`)

**Rule: announce the AW we are in.** Counting on from the last frame heard put our frames
up to one AW behind; `current_aw_seq()` derives the AW from the phase.

**Rule: join every mesh in range, up to 3, each with its own phase and MIFs.** Apple
devices nearby may run separate meshes with separate clocks; following only the strongest
made the C5 invisible to the others. (core/awdl_sync.hpp `kMaxMeshes`)

**Rule: MIF content as ESP32Drop has it, with these changes.** Our channel instead of a
fixed 6; version byte and master channel echoed from the mesh master; election metric 60
(`kLeafMetric`) so we stay a leaf; distance 4 to the master (`kLeafDistance`). With
distance 1 Apple peers took the stick as their sync source, and the Mac's cycle start
jumped by up to 200 ms whenever it changed masters. Apple peers announce distances up to
3. (core/awdl_frame.cpp)

**Rule: MIFs at 6 Mbit/s, data at HT20 MCS 4.** The lowest rate for MIFs keeps peers with
a weak signal; with it and full TX power a Mac found the C5 after about 1 min instead of
5. MCS 4 saves airtime; MCS 7 brought nothing. (platform/radio.hpp `Rate`)

**Rule: a MIF every 40 ms while a window is open, at the highest TX power the driver
allows (84 = 20 dBm).** Not isolated.

**Rule: data frames addressed to us go from the RX callback straight to lwIP.** Only
action frames and multicast go through the radio task. 12.9 s instead of 16.0 s for the
video, more free heap. (platform/radio.cpp `rx_cb`)

**Rule: radio task priority 10,** above the connection work (5), below lwIP (18) and the
Wi-Fi driver. Lower, the RX queue drops frames during bursts.

**Rule: nothing in the radio path may block on logging.** A log call waiting for the log
mutex stalled the radio loop; log frames are sent with zero timeout or dropped.
(platform/usb.cpp `log_vprintf`)

**Rule (0.7.1): a kept data frame keeps its slot until its TX result.** The radio task
keeps copies of 4 data frames to send again when the driver reports a failure. Reused
freely, a slot was usually overwritten before the failure came: 0 of 28 failed frames
were repeated, and each loss halved TCP's window. Waiting for the result (at most 200 ms)
repeated 11 of 11. More slots cost too much heap. (main/main.cpp `Sent`, `kSentKept`)

**Rule: take a new random AWDL address before each search.** After a transfer a Mac did
not take the same address back as a peer: the stick's SYNs stayed in SYN_RCVD and `ndp -an`
showed the stick as incomplete. The firmware changes address before the BLE wake when no
connection is open (4 of 4 searches found the Mac), and the connection task waits up to
500 ms for it before connecting (`radio::change_address`).

**Fact (v2): the PC sets the channel at run time** (6, 44 or 149, not stored; the stick
starts on 44). In Germany Apple devices visit 149 in only one slot of 16.

### Channel hopping

**Fact: a Mac shapes its schedule after the channels we announce.** When the C5 announced
149 in slot 2 and 6 in slot 8, the Mac answered with the fast schedule it uses with an
iPhone, `44 44 149 44 44 44 44 44 6 149 44 149 149 149 44 ..`. Switching channel takes
2.1 ms.

**Rule (0.7.0): while exchanging data with a peer, take its channel sequence.** With
`CONFIG_C5_CHANNEL_HOP` (on by default) the stick announces and follows the sequence of
the peer it last sent a data frame to (within 1.5 s; TCP ACKs count), other channels as
44; without such a peer 44 in every slot. Hops are timed by that peer, not by the first
mesh, which may belong to another stick. With hopping: Mac -> C5 872 to 916 KB/s (855 to
866 without), C5 -> Mac median 835 KB/s (735 to 792). (main/main.cpp `update_sequence`)

**Fact: without hopping an iPhone often does not send to the C5 at all.** The first send
went through; later ones stayed at "Waiting": the iPhone sent mDNS queries but no frame
to us. With hopping 9 of 9 complete at 862 to 911 KB/s.

### Apple schedules

**Fact: sending to an iPhone is as fast as the iPhone's own schedule allows.** Idle, it
may keep its power-saving sequence (`44 44 149 - - - - 44 6 44 44 44 - - - 44`: 7 of 16
slots on 44) for the whole transfer: 375 KB/s. On its fast schedule (14 of 16) about
700 KB/s. With its display kept on it took the fast schedule in 8 of 8 sends. Which
schedule it uses seems to follow its mesh master, which the Apple devices settle among
themselves; no MIF variant we tried changed it, nor a Mac's.

**Fact: a Mac sending to an iPhone moves both onto a shared schedule with 149.** Most of
the data then goes over 149, outside our view, at 40/80 MHz: an iPhone sent to a Mac in
power saving at 3.2 MB/s inside the Mac's single slot on 149. The C5's 20 MHz could not
carry that anyway.

**Fact: in power saving the C5 is limited by USB and its buffers, not by the radio.** The
PC feeds at most about 900 KB/s; a Mac present in 9 of 16 slots leaves gaps of up to
262 ms, and the stick holds only about 50 KB meanwhile: about 505 KB/s, as measured. Only
more memory would bridge the gaps.

## IPv6, lwIP and memory

**Rule: no neighbour discovery on the AWDL interface.** AWDL peers do not answer neighbour
solicitations. The netif maps IPv6 to MAC from addresses learned on receive, or from the
EUI-64 form. **Apple:** devices use fe80::EUI-64 of their AWDL MAC, so the PC can derive
a receiver's address from its MAC. (platform/netif.cpp `lookup`)

**Rule: outgoing link-local connects set `sin6_scope_id` to the AWDL netif** and are
non-blocking, so the connection task keeps serving USB. (main/connections.cpp `conn_open`)

**Rule: MTU 1460, MSS 1400:** the 1500-byte frame limit of `esp_wifi_80211_tx` minus the
AWDL data header. Not isolated. (sdkconfig.defaults)

**Rule: receive window 49 KB (35 segments), no larger.** Apple peers send a whole window
as one burst, and every segment waits in heap until lwIP takes it. 64 KB emptied the heap
and dropped throughput from about 630 to 200 KB/s.

**Rule: send buffer 42 KB (30 segments).** A peer off our channel sends no ACKs for 64 ms;
the buffer bridges that. 28 KB gave about 620 KB/s, 42 KB about 720 KB/s; more empties the
heap.

**Rule: the TX queue holds references to lwIP's pbufs, not copies.** lwIP keeps
unacknowledged data anyway. Heap minimum while sending rose from 8.5 to 19 KB.
(platform/netif.cpp `output_ip6`)

**Fact: RAM is the scarce resource, not CPU.** At 900 KB/s the CPU is 30 % idle.

**Rule: compile with `-O2`; keep lwIP out of IRAM.** `CONFIG_LWIP_IRAM_OPTIMIZATION` costs
about 30 KB of heap.

**Rule (v2): no PSRAM support.** `CONFIG_SPIRAM` slows code running from flash, also on
boards without PSRAM: receiving from an iPhone fell from 890 to 783 KB/s.

**Rule (v2): the connection task reads up to 8 blocks per `select()`.** One block per pass
cost 31 % CPU for 570 KB/s, eight 22 % for 890 KB/s. (main/connections.cpp `read_socket`)

**Rule (0.6.1): socket writes are non-blocking.** The stick queues the PC's data per
connection and returns credit only for what the socket took; a queue without progress
for 15 s ends the connection (`kStallUs`). A blocking write with a 1 s limit ended
transfers on a lossy link, where lwIP's retransmissions pause 1.5 s and longer.

**Rule: socket queues come from the heap.** Six static queues and sixteen frame copies
left 3.6 KB of heap during a send to a Mac, and the driver refused data frames. The queue
is now allocated with a connection's first data: C5 -> Mac from about 270 to 590 KB/s.

**Rule: run the BT controller only for the wake.** It holds about 28 KB while running and
returns all of it when deinitialised. `CONFIG_BT_CTRL_RUN_IN_FLASH_ONLY` gives back
another 21 KB of IRAM. (platform/ble.cpp)

**Rule (v2): the task watchdog does not watch the idle task.** Full CPU load is normal
under throughput, and the watchdog's report breaks a USB frame (see "USB link").

## mDNS

**Rule: answer mDNS queries for `_airdrop` or our instance.** Without answers a Mac sits
at "Waiting..." before /Ask; iPhones do not need it. (core/mdns.cpp)

**Rule: send the reply unicast to the querier's MAC, IPv6 destination ff02::fb.** The
driver refuses group-addressed data frames. Records: PTR, SRV (port 8770), TXT
`flags=1019`, AAAA, NSEC for host and instance. At most one reply per 100 ms.

**Rule (v2): answer only questions about us, and not when the answer is known** (RFC 6762
section 7.1: a known PTR with at least half our TTL). Anything that cannot be parsed is
answered: a wrong answer costs airtime, a wrong silence makes the stick undiscoverable.
(core/mdns.cpp `classify_query`)

## USB link

**Fact: the C5 has only the USB Serial/JTAG controller, Full Speed:** 961 KB/s stick to
PC, 901 KB/s PC to stick, the ceiling of the whole device. Its descriptors are fixed
(303a:1001), so the PC identifies the stick only by a handshake.

**Rule: credit flow control from the PC to the stick.** ESP-IDF's driver drops input when
its receive buffer is full: a 100,587-byte upload arrived as 6,767 bytes. The stick grants
credit per connection and returns it once lwIP has taken the data; all grants together
stay below its USB receive buffer. (core/link_credit.cpp)

**Rule: USB receive buffer 32 KB; one connection at a time gets a 10 KB credit window, the
others 3 KB.** With 16 KB the windows were 2 KB and a send to a Mac reached 507 KB/s, the
PC waiting for credit. With 4.7 KB per connection about 600 KB/s, with 9.5 KB about
670 KB/s. The first connection that uses its whole grant (the /Upload) gets
`kRxWindowBulk`; 5 x 3 + 10 + 4 KB for control frames fit the 32 KB, so even six busy
connections cannot overrun the driver. (core/link_session.hpp)

**Rule (0.6.3): the USB receive interrupt reads the packet length once, and runs at level
3.** ESP-IDF's driver reads the 64-byte FIFO byte by byte, asking the hardware before each
byte, at level 1 from flash; the PC can send the next packet only when the FIFO is empty.
The copy in `firmware/components/esp_driver_usb_serial_jtag` changes both (marked
"c5-airdrop"): C5 -> Mac from 663 to 693 KB/s to 768 to 789 KB/s. When ESP-IDF is
updated, carry the two changes over to its new driver.

**Rule (v2): USB send buffer 16 KB, PC credit 256 KB per connection.** With 8 KB and
64 KB the connection task waited for USB and stopped reading the socket: 592 instead of
734 KB/s. (platform/usb.cpp `kTxBuffer`, pc core/link.hpp `kPcRxWindow`)

**Fact: Windows' USB serial driver holds 16 KB and then drops a packet.** When the program
stopped reading for 200 ms, the next read returned 16384 bytes and the frame after it was
64 bytes short. At 880 KB/s a stop of 18 ms is enough. Queued overlapped reads do not
help.

**Rule (0.6.4, protocol 1.2): the PC's reader confirms Data bytes, the stick keeps 14 KB
unconfirmed at most.** After each read the reader sends `Received` with the session's
total of Data bytes read; the stick reads from a socket only while sent minus confirmed
stays below `kUsbUnconfirmed`. With 200 ms stops 6 of 6 receives complete. (core/link_session.cpp)

**Rule: the PC's reader thread never waits for anything but the port.** Printing the
stick's log lines in the reader took up to 160 ms and broke 6 of 11 receives with a
corrupted frame (see above). The keepalive thread prints them now. (pc core/link.cpp)

**Rule: a connection number is never reused within a session.** Reused numbers let a late
close end the next connection, which hung iPhone transfers. (core/link_session.cpp)

**Rule: frames are COBS-encoded with CRC-16, delimited by 0x00,** so stray bytes on the
port cannot inject a frame.

**Rule (v2): one `select()` waits for USB input and the sockets together** (the driver is
registered as `/dev/usbserjtag`): about 620 instead of 240 passes per second.
(main/connections.cpp `serve_sockets`)

**Fact: the task watchdog writes straight to the USB hardware, past the driver.** A
corrupted frame from the stick in the middle of a session points to a watchdog report or
a crash first.

**Fact: lwIP's loopback (the test build's services on `[::1]`) measures neither the
PC-to-stick direction nor the radio path.** lwIP handles both TCP ends there, and the heap
falls to about 7 KB; restart the stick before measuring memory. The services must run
above the connection task (priority 6 > 5), or the watchdog fires. (main/echo.cpp)

**Rule: open the port with DTR set and RTS clear.** Linux (`cdc_acm`) sets both on open;
clearing both restarted the C5 on every open. On Windows neither setting restarts it.
(pc core/serial_posix.cpp)

**Rule (v2): writes to a port have a 1 s limit.** A C5 without running firmware does not
read, and the search hung on the handshake. It is now reported as an unknown Espressif
device.

**Rule: a port that cannot be opened is busy only if the system says so**
(`ERROR_ACCESS_DENIED` on Windows, `EBUSY` or a held `flock` on Linux). A restarting chip's
port is gone for a moment and was otherwise listed as busy for good. On Linux, a port
another process holds is found through `/proc/*/fd`.

## Flashing and updates

**Rule: restart after flashing through the watchdog, not the reset line.** The RTS reset
once left the USB port hanging until unplugged. After a watchdog restart the stick reports
reset reason "power on". (pc core/flasher.cpp)

**Rule: recover a C5 without working firmware through the ROM loader, without a stub
flasher.** With the firmware's start erased, esptool's stub never answered and the port was
dead until unplugged; espflash 4.7.0 behaved the same. The program's own ROM loader client
(compressed 1 KB blocks, as esptool sends them without its stub) writes the package in
about 8 to 9 s, for an update, a recovery or a blank C5. (pc core/flasher.cpp)

**Fact: writing bootloader, partition table and firmware one by one keeps the settings;
a merged image at 0x0 erases them (NVS).**

**Rule: wait for the port of a C5 without firmware and open it again when it goes.** A
blank C5 restarts about every 4 s; its port is gone for 0.3 to 0.7 s each time. Once in
the ROM loader the chip stays.

**Fact: usbipd (WSL) cannot hold a C5 that restarts every few seconds,** and after a normal
restart it takes up to about 25 s to attach it again. Hold BOOT while plugging in.

**Fact: USB does not tell which ESP32 is plugged in; its ROM loader does.** A C3 and a C5
both report 303a:1001; the ROM's security info names the chip (ID 5 = C3, 23 = C5) but
needs a reset into download mode, so the program reads it only on the user's click. The
USB serial number is the chip's MAC and ties the result to that board.

**Rule: a stick of another protocol version is not served, only offered the update.** A
stick that refused a setting the program needed was dropped again and again and never
offered the update. Firmware and program must speak the same major.minor version.
(pc core/receiver.cpp)

## AirDrop protocol: receiving (PC side)

**Rule: answer /Discover and /Ask at once, with `Connection: close`.** After /Ask keep
reading the connection until the sender opens the next one; closing earlier makes the
sender give up. (pc core/receiver.cpp)

**Rule: take /Upload on a new connection or on the /Ask connection.** iOS uses a new one,
macOS the /Ask connection. The body is DvZip records (4-byte big-endian length; bit 31 =
stored, otherwise a zlib stream), or gzip from older senders, wrapping an odc or newc cpio
archive. Unpack while it arrives.

**Rule: the upload ends at the cpio trailer.** The iPhone sometimes never sends the final
empty HTTP chunk. An explicit zero-length DvZip record ends it too.

**Fact: OpenSSL 3 with defaults and an RSA 2048 certificate serves the iPhone's TLS**
(TLS 1.3, handshake 16 to 34 ms).

**Rule: decline /Ask with `401 Unauthorized`, empty body, `Connection: keep-alive`,** as an
iPhone does; a `403` left the sending iPhone at "Waiting" for good.

**Apple:** an iPhone converts HEVC to H.264 and HEIC to JPEG unless
`ReceiverMediaCapabilities` lists the formats. The receiver sends what a Mac on macOS 27.2
answers (Version 3, HEVC with HDR and Dolby Vision, ProRes, HEIF subtypes,
LivePhotoFormatVersion) when originals are kept. (pc core/receiver.cpp)

**Apple:** senders include AppleDouble `._` entries; skip them. A Mac sends a folder as one
`Files` entry with `FileIsDirectory` true and size 0, its files under `./Folder/...`.

**Rule: unpack an iPhone's folders.** An iPhone puts each file in a folder of its own
(`NSIRD_AirDrop_*`, `PHMediaFormatConversionRequest-*`) and a Live Photo in a `.pvt`
folder with the photo, the video and `metadata.plist`. The receiver drops those folders so
photo and video stand side by side, and skips `metadata.plist`. (pc core/upload.cpp
`safe_target`)

**Rule: place an upload's first path part once.** A folder received twice becomes
"Folder (1)" with all its entries, not mixed into the first copy.

## AirDrop protocol: sending (PC side)

**Rule: wake receivers with a BLE advertisement before looking for them.** Apple
Continuity type 0x05, non-connectable, random static address, 30 ms interval, all three
advertising channels, raw HCI over VHCI. **Apple:** an unlocked iPad set to "Everyone"
then announces `_airdrop._tcp` for about 25 s. Without the wake no iOS device answered;
only the Mac did. (platform/ble.cpp)

**Rule: ask all receivers in parallel, and stop the open attempts when the search ends.**
One after another, a silent device held up the next for the 5 s connect timeout; devices
that do not answer `/Discover` (other sticks) delayed the transfer by 9 to 11 s.
(pc core/sender.cpp)

**Rule: /Discover on a connection of its own.** An /Ask on the /Discover connection was
never answered. Not isolated.

**Rule: /Ask carries an empty `SenderRecordData`.** Without the key iOS shows no prompt;
it does not check the content. Also sent, as an iPad does: `TransferID` (a dict with
`id`), `TransferType`, `Items`, `FileSize`, `ShouldConvertMediaFormats`. No `FileIcon`
needed.

**Rule: /Upload on the connection of the accepted /Ask,** with `TotalBytes` (the file
size), `TransferID` and `Content-Type: application/x-dvzip`. Without them an iPad closed
the connection at once. Not isolated; ESP32Drop does the same.

**Rule: the /Upload body is an odc cpio archive framed as DvZip,** one zlib stream per
128 KiB of archive, then four zero bytes; receivers reject larger records. (pc core/upload.cpp)

**Rule: send a folder as a directory entry with its contents under its name** (mode
040755), and give each entry its modification time: with `mtime` 0 a Mac dated every file
1 January 1970. `Thumbs.db` and `desktop.ini` are left out. (pc core/sender.cpp)

**Rule: RSA 2048 TLS certificate,** as OpenDrop uses. Not isolated.

**Apple:** "Everyone for 10 minutes" expires; then a receiver rejects the TLS handshake
with `certificate unknown`.

## Windows program

**Rule: show toasts through a Start menu shortcut that carries the app ID**
(`System.AppUserModel.ID`, `velopack.C5AirDrop`). A toast right after the shortcut was
written failed with `0x80070490`; minutes later it worked. So the program never rewrites a
matching shortcut. (pc/windows/toast.cpp)

**Rule: catch `winrt::hresult_error` separately; it is not a `std::exception`.** A
refused toast ended the program with `0xc0000409`.

**Rule: never hand OpenSSL's Windows DLLs a `FILE*`.** It aborts with `OPENSSL_Uplink ...
no OPENSSL_Applink`. PEM goes through memory BIOs, files through C++ streams.

## Apple behaviour that limits the design

- AWDL peers keep only peers above about -65 dBm. A Mac's antennas are about 15 dB weaker
  than an iPad's at the same distance.
- During a transfer an iPhone puts channel 44 into 14 of 16 slots, a Mac receiving from
  the C5 into 13 of 16.
- Apple devices visit the 2.4 GHz AWDL channel 6 in 1 of 16 slots.
- With the display off iOS keeps AWDL mostly off.
- iOS rewrites a few bytes of a video's metadata on every share, so the same video has a
  new hash each time.
- DvZip compresses: rates of compressible files are not comparable.
