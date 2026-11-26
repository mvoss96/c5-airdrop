# Verified facts and rules

The project's record of what was measured on real devices, and of the rules the firmware
(`firmware-v2/`) and the PC program (`pc/`) follow because of it. Keep every rule marked
**Rule**; each one fixed a failure that was observed on real devices. Facts marked
**Apple** describe behaviour of Apple devices that the design depends on. "Verified" means
measured on hardware; "not isolated" means the change was made together with others and
its own effect is unknown. A version in parentheses names the firmware release (or
protocol version) that introduced a rule. Facts without one come from the prototype
(commits d8ce2a0 to 05b3a47, no longer in the repository) or from early v2 builds.

Devices used: ESP32-C5 SuperMini (NiceMCU, no PSRAM, 4 MB flash), iPhones (AWDL version
0xA2, devclass 2; iPhone 16 and iPhone 7 where named), iPad Air 4, MacBook (macOS 27.2),
Windows 11 PC, a Raspberry Pi 4 with nexmon firmware for monitor-mode captures. Channel
44, Germany, unless stated.

## Radio and AWDL

**Rule: run the radio as an unconnected STA whose MAC is the AWDL address.** The STA
never associates; it gives raw TX an interface and makes the chip ACK unicast frames
sent to our MAC. A hidden soft AP was tried first: it sent a deauth for every frame an
iPhone sent us. Throughput went from 27 to 170 KB/s with the change. Verified.
(platform/radio.cpp `start`)

**Rule: call `esp_wifi_set_band_mode` only after `esp_wifi_start`.** Before it, boot
aborts. Verified.

**Rule: announce 20 MHz only.** HT capabilities 0x018c (no 40 MHz) and operating class
115 in the channel sequence. With the 40/80 MHz values Apple uses (class 128), peers
sent wide frames the C5 cannot receive: 100 % 802.11 retries. Verified.
(core/awdl_frame.cpp `build_mif`)

**Rule: send data frames only while the receiver itself listens on our channel.** Use
the receiver's own channel sequence, timed by the phase of its mesh. The mesh window
(union of all peers' slots) is not enough: a frame sent while the receiver is on
another channel gets no ACK, the driver holds its TX buffer through all retries, and
`esp_wifi_80211_tx` then returns `ESP_ERR_NO_MEM` for every data frame. A send to a Mac
that was on channel 44 in 2 of 16 slots stalled completely until the Mac gave up.
Verified. (core/awdl_sched.cpp `may_send`)

**Rule: data is timed by the receiver's own frames.** `may_send` used the mesh the
receiver named as master; when that mesh was not locked, or was not among the three we
follow, nothing went out and the transfer stalled ("no credit"). Each peer now keeps a
cycle start from its own frames (AW number and tx counter, median of the last three,
`own_phase`, used for 1.5 s), and `may_send` takes that first. C5 -> Mac, 6.14 MB, channel
44: 519, 485, 484, 487, 503, 520 KB/s, no stall (before, the same evening: 451, a stall,
324). Mac -> C5 (OpenDrop on the Mac, `c5receive`): 810, 868, 878 KB/s.
(core/awdl_sync.cpp `own_phase`)

**Rule: keep a guard at the edges of a run of slots.** No TX in the first 1 ms and the
last 12 ms of a run of usable slots (`kWinLeadUs`, `kWinGuardUs` in core/awdl_sched.hpp).
Keep 12 ms on 5 GHz: sending to an iPhone until 2 ms before its window's end gave
171 KB/s with 56 frames lost against 387 KB/s for 12 ms, because frames at the window's
end go unanswered when the iPhone does not stay; to a Mac on its power-saving schedule a
2 ms guard gave 510 to 515 KB/s against 496 to 510. On 2.4 GHz the guard is 4 ms
(`kWinGuard24Us`, `guard_for`): measured with an ESP32-S3 on channel 6 against a Mac, it
lifted the send rate from about 40 to 174 KB/s, because the Mac then widened its channel-6
slots from one to up to five of 16. A lead of 3 ms instead of 1 ms did not reliably cut
frame loss in the same setup (9.7 to 21.5 % of long frames lost, against 16 %).

**Rule: estimate the AW-cycle phase by consensus.** Every frame with sync parameters
votes for the interval `(rx_ts - k*AW) mod AWC` in a 1024-bin histogram; the plateau
centre is the cycle start; halve all bins every 128 samples so a re-synced mesh can
take over. Needs at least 6 samples. Verified (lock within seconds; no test longer
than about an hour). (core/awdl_sync.hpp `Gauge`)

**Rule (v2): the phase estimate is computed when a sample arrives, not when asked.** The
scheduler asks for every mesh about 1000 times a second; scanning 1024 bins each time cost
the radio task 8 % CPU at idle, the cached value 2 %. Verified.

**Rule: announce the AW we are in.** `cur_aw_seq` was counted on from the last frame
heard, from its RX time, but that frame came somewhere inside its AW, so the count ran up
to one AW behind. Measured against the master, our frames lay 22 to 29 ms into the AW they
announced, Apple's 5 to 19 ms. `current_aw_seq()` corrects the count to the AW that the
phase says we are in (multiple of 64 at the cycle start); afterwards the C5's frames lay
at a median 6.8 ms, the Mac's at 7.2 ms. (core/awdl_sched.cpp)

**Apple:** the tx counter is the time in TU to the end of the sender's slot (4 AW). It
rose by 18 every 7 AW and matched the time to the slot end seen by the Pi within the Pi's
timestamp delay. Our MIFs sent 0; they now send that time. A frame's AW number and tx
counter together give the sender's cycle start: from the Mac's own frames (radiotap TSF)
consecutive values differed by a median 0.32 ms, 90 % within 1.4 ms, and timed that way
92 % of its frames lay inside the AW they announced.

**Rule: join every mesh in range, up to 3, each with its own phase and MIFs.** Several
Apple devices nearby may run separate meshes with separate clocks. Following only the
strongest one made the C5 invisible to the others. The user chose this over "follow
the interested device". Verified. (core/awdl_sync.hpp `kMaxMeshes`, `Mesh`)

**Rule: MIF content as ESP32Drop has it, with these changes.** Our channel instead of a
fixed 6; the version byte and master channel echoed from the mesh master; election
metric 60 (`kLeafMetric`) so we stay a leaf and never become master; distance 4 to the
master in both election TLVs (`kLeafDistance`). Verified. (core/awdl_frame.cpp)

The distance keeps Apple devices from taking the stick as their sync source. With
distance 1, also for meshes of a distant master (-89 dBm) to which the Apple peers had
distance 2, they named the stick as their sync master (the Mac in 99 frames, another peer
in 309 of one capture). The Mac's own cycle start jumped by up to 200 ms whenever it
changed masters, which fits stalls with no frames in either direction. Apple peers
announced distances up to 3; with 4 none named the stick as master any more.

**Rule: MIFs at 6 Mbit/s, data at HT20 MCS 4.** MIFs at the lowest rate so peers with
a weak signal keep us as a peer: together with the TX power change, the Mac found the
C5 after about 1 min instead of about 5 min (two measurements). Data at MCS 4
(39 Mbit/s) to save airtime. The rate is changed only when the frame kind changes.
(platform/radio.hpp `Rate`)

**Rule: a MIF every 40 ms while a window is open.** Apple uses 110 TU; 40 ms gives one
or two MIFs per 64 ms slot. Not isolated. (core/awdl_sched.hpp `kMifIntervalUs`)

**Rule: highest TX power the driver allows (84 = 20 dBm).** Verified that the driver
accepts it; the gain itself was not isolated. (platform/radio.cpp)

**Fact: `esp_wifi_80211_tx` takes frames up to 1500 bytes.** Full-size 1500-byte data
frames go out without errors. Verified. Broadcast MIFs need no ACK and keep working
when data frames fail with `ESP_ERR_NO_MEM`.

**Rule: data frames addressed to us go from the RX callback straight to lwIP** (one
copy, as the regular Wi-Fi driver does). Only action frames and multicast go through
the queue to the radio task. A 6.1 MB video took 12.9 s instead of 16.0 s, and the
heap minimum rose to 46 KB. Verified. (platform/radio.cpp `rx_cb`)

**Rule: radio task priority 10.** Above the connection work (5), below lwIP (18) and the
Wi-Fi driver. With a lower priority, RX queue drops during bursts. Verified.
(main/main.cpp `radio_task`)

**Rule: nothing in the radio path may block on logging.** A log call that waited for
the log mutex stalled the radio loop. Log frames are sent with a zero timeout and are
dropped when the link is busy. Verified. (platform/usb.cpp `log_vprintf`)

**Rule (0.7.1): a kept data frame keeps its slot until its TX result.** The TX callback
gets the frame (`info->data`), so the AWDL sequence number of a failed data frame
identifies the copy the radio task kept (4 frames of 1.5 KB on the C5), which it sends
again. Overwritten in turn, the slot of a failed frame was usually reused before the
driver reported the failure: 0 of 28 failed frames were sent again in five sends to a
Mac, and each lost frame made TCP halve its window. With 12 slots all 12 failures were
sent again, but the lowest free heap fell to 3.5 KB; with 8, 10 of 19 at 12 KB. Now the
radio reports every data frame's result (`radio::next_result`), and a slot is reused only
after its result came (at most 200 ms): with 4 slots 11 of 11 failures were sent again,
lowest free heap 33 KB. At most 4 data frames are with the driver at once; whether that
limits a good phase is not measured yet. (main/main.cpp `Sent`, `kSentKept`)

**Rule: take a new random AWDL address before each search.** After a transfer a Mac did
not take the same AWDL address back as a peer. The first stick -> Mac send after a stick
reset always worked; the following searches found no receiver. On the Mac (`netstat`), the
stick's SYNs sat in SYN_RCVD, and its address was missing from the AWDL neighbours
(`ndp -an`: "incomplete", while peers show "permanent"); no neighbour solicitation went
over the air, so answering one does not help; nor did a new BLE address per wake. The
firmware takes a new random AWDL address before the BLE wake of each search when no
connection is open (`radio::change_address`, `netif::set_address`, `State::set_mac`): 4 of
4 searches in a row found the Mac. The PC connects to receivers it already knows right
after the wake; those connects met the radio while it restarted and failed with
EHOSTUNREACH (errno 113), and a search does not try a receiver twice. The connection task
therefore waits up to 500 ms for the new address before it goes on.

**Fact (v2): the stick changes channel at run time.** The PC sets 6, 44 or 149 (setting
`Channel`, not stored; the stick starts on 44); the peers' slot masks are computed anew.
On 149 the stick heard far fewer frames in Germany (the Apple devices visit 149 in one
slot of 16); after switching back, sending to an iPhone ran at 696 KB/s as before. Once,
with an earlier build, the radio state message did not report the new channel; cause not
found, watch for it. Verified.

### Channel hopping

**Fact: a Mac shapes its schedule after the channels we announce.** When the C5 announced
149 in slot 2 and 6 in slot 8 (else 44) and switched there, the Mac answered with its fast
shared schedule, `44 44 149 44 44 44 44 44 6 149 44 149 149 149 44 ..`, as between a Mac
and an iPhone. Since the C5 stayed on 44 in four of those 149 slots, C5 -> Mac fell to
592, 684, 638 KB/s (767 to 777 without hopping). `esp_wifi_set_channel` takes 2.1 ms.

**Rule (0.7.0): while exchanging data with a peer, take its channel sequence.** With
`CONFIG_C5_CHANNEL_HOP` (on by default) the stick announces and follows the sequence of
the peer it last sent a data frame to (within 1.5 s; TCP ACKs count, so this holds while
receiving too), channels other than 6, 44 and 149 as 44; without such a peer 44 in every
slot. Data may go out when the peer is on the channel we have and are tuned to in that
slot. With a fixed 149 in slot 2 and 6 in slot 8 before the first data, C5 -> Mac 877,
880, 877 KB/s (+14 %, the USB limit) and Mac -> C5 with `--log` 908 to 910 KB/s, 4 of 4
complete (849 to 857 without hopping). About 3 hops per 262 ms cycle.
(main/main.cpp `update_sequence`, core/awdl_sched.cpp)

**Rule: hops are timed by the followed peer, not by the first mesh.** With other sticks
awake they form meshes of their own; timing the hops by the first synced mesh put the C5
on the wrong channel at times. Hops use the followed peer's own timing (else its mesh);
without a peer to follow the C5 stays on 44 and announces 44 only.

**Fact: test series against the Mac, hopping off and on, 2026-11-08.** 64 transfers, all
complete, MD5 equal; the last rows with three other sticks awake on channel 6:

| | hopping off | hopping on |
|---|---|---|
| Mac listed after | 1.4 to 3.8 s | 1.4 to 2.4 s |
| C5 -> Mac, 6 MB | 735 to 792 KB/s | 627 to 884 KB/s (median 835) |
| Mac -> C5, 6 MB | 855 to 866 KB/s | 872 to 916 KB/s |
| C5 -> Mac, 100 MB | 789 KB/s | 842 KB/s |
| Mac -> C5, 100 MB | 850 KB/s | 909 KB/s |
| C5 -> Mac, other sticks awake | 604 to 639 KB/s | 725 to 881 KB/s |
| Mac -> C5, other sticks awake | 857 to 859 KB/s | 912 to 913 KB/s |

Sends vary more with hopping. With hopping the C5 also hears the other sticks on 6; they
are listed as AirDrop receivers but do not answer `/Discover` (see "Sending", parallel
asks).

**Fact: without hopping an iPhone often cannot send to the C5 at all.** iPhone 16, about
1 m away, 2026-11-08. Hopping on: 9 of 9 iPhone -> C5 complete, 862 to 911 KB/s. Hopping
off: the first send after flashing went through (850 KB/s); every later one stayed at
"Waiting" and ended as "Declined": the iPhone sent mDNS queries but not a single frame to
us, while announcing `44 - 149 - - - - - 6 - 44 - - - - -`. C5 -> iPhone: hopping on 604,
851, 683, 762 KB/s; hopping off 775, 731 KB/s, the iPhone not listed in the first six
searches.

### Apple schedules

**Fact: sending to an iPhone is as fast as the iPhone's own schedule allows.** While
receiving from us the iPhone sometimes stays on its power-saving channel sequence
(`44 44 149 - - - - 44 6 44 44 44 - - - 44`: 7 of 16 slots on our channel) for the whole
transfer: 375 KB/s, steady, no frame lost. Another time it switched to 14 of 16 slots
for most of the transfer: about 750 KB/s in those stretches, 554 KB/s on average with
two stalls after frames it did not acknowledge. When the iPhone sends, it uses the full
sequence (917 KB/s).

**Fact: a Mac sending to an iPhone moves both onto a shared schedule with a second
channel.** Recorded with the stick listening only, the iPhone on its home screen. During
the upload both switched, at the same moment, from the power-saving sequence to
`44 44 149 44 44 44 44 44 6 149 44 149 149 149 44 ..`: ten slots on 44 and five on 149,
so most of the data went over 149, which the stick does not hear. Both started sending
TLV types 0 and 23 (bitmask `012710f4` became `01a710f5`), and the iPhone's sync
parameters announced an action frame period of 440 instead of 110 TU. Recorded in
`host-data/v2-watch-mac-iphone2.log`.

**Fact: no MIF variant changed the iPhone's or the Mac's schedule; the variants were
removed.** Tried at run time: the real country, an empty TLV 0, the iOS device class,
the data path state as iPhones lay it out or with only its known fields, VHT
capabilities, a short end guard, an action frame period of 440 TU, and the fast shared
schedule in the followed peer's idle slots. Six sends to the same iPhone: variant 0 gave
384, 554, 375 and then 698 KB/s, two others 695 and 660 KB/s; the last three, close
together, all had the fast schedule. A Mac on its power-saving schedule stayed on it with
every variant: C5 -> Mac 408 to 515 KB/s with, 460 to 511 KB/s without. Logs
`host-data/v2-var-*.log`, `host-data/v2-series-*.log`.

**Fact: the iPhone's schedule while receiving from us follows its mesh master, not a pause
and not our MIF.** A send after three minutes with the iPhone locked was fast too
(714 KB/s). Over seven sends, the four fast ones happened while the iPhone's mesh was led
by one nearby iOS device (`02:7d:...`, announcing AirDrop); the slow or partly slow ones
while it was led by another (`62:f8:...`, no AirDrop, a sparse schedule). Which device
becomes master is settled among the Apple devices around; we are a leaf. Seven runs: a
strong hint, not proof. Log `host-data/v2-pause1-v0.log`.

**Fact: with its display kept on, the iPhone took the fast schedule in every send.**
Eight sends in a row, the screen kept on and touched now and then: 682 to 712 KB/s each,
no frame lost. The slow sends (4 of 23 in all) happened while the iPhone lay idle. Likely,
not proven: an iPhone in use extends its schedule for a transfer, an idle one may not.

**Fact: the Mac's power-saving schedule is not caused by the iPad, user idleness or Wi-Fi
traffic.** The status line names each peer's sync master (last two bytes); the Mac
followed `62:f8:c8:21:e9:1b` most of the time, the device that also led the slow iPhone
meshes. It is an iPad (device class 2, -51 dBm; it vanished from the stick's view when the
iPad went into airplane mode). With the iPad off the Mac led its own mesh and still
announced `44 44 149 - - - - 44 6 44 44 44 - - - 44` during transfers (C5 -> Mac 497,
453 KB/s). Neither `caffeinate -u` after 69 min without input (`HIDIdleTime`) nor real use
(Finder's AirDrop window open, mouse moved) changed the schedule or the rates; its
infrastructure Wi-Fi carried 8 KB/s in and 5 KB/s out, CPU idle. The good phases of the
day (14:40 to 16:10) remain unexplained; nothing the stick sends was seen to change the
Mac's schedule.

**Fact: an iPhone sends to a Mac in power saving at 3.2 MB/s, over 40/80 MHz, inside the
Mac's slots.** Mac on its power-saving schedule, 2026-11-08 21:00: three iPhone 16 ->
MacBook transfers of the 6 MB video each took about 2 s (`awdl0` received 3232 KB/s); the
C5 on 44 heard almost no data frames. Captures on 149 (Pi) showed center channels 46 and
151 and bandwidth code 3; 277 of 279 RTS, CTS and BlockAck frames between the two fell
into the Mac's slot 2, the only one its power-saving sequence puts on 149. About 0.5 s
before each transfer the iPhone switched its own MIFs to the fast shared schedule, AF
period 440, and back about 2 s later; the Mac's MIFs kept its power-saving sequence and AF
period 110 throughout. The 20 MHz limit of the C5 caps it far below 3.2 MB/s anyway.
Capture: Pi `/tmp/air149.pcap`.

**Fact: in power saving the C5 is limited by USB and its buffers, not by the radio.**
Data at HT20 MCS 7 instead of MCS 4 (rate code 0x17 in `tx rates`): C5 -> Mac 501 to 513
KB/s, MCS 4 497 to 511 KB/s, four rounds alternating. The PC feeds at most about 900 KB/s
over USB, evenly; the Mac is there in 9 of 16 slots (gaps up to 262 ms), and the stick can
hold only about 50 KB (TCP send buffer and credit window) meanwhile: 56 % of 900 is about
505 KB/s, as measured; 14 of 16 slots give about 790 KB/s, as in the good phases. Only
more memory would bridge the gaps, e.g. a C5 module with PSRAM.

## IPv6, lwIP and memory

**Rule: no neighbour discovery on the AWDL interface.** AWDL peers do not answer
neighbour solicitations. The netif maps IPv6 to MAC from addresses learned on receive,
or from the EUI-64 form. **Apple:** devices use fe80::EUI-64 of their AWDL MAC
(verified for iPhone, iPad, Mac), so the PC can derive a receiver's address from its
MAC. (platform/netif.cpp `lookup`)

**Rule: outgoing link-local connects set `sin6_scope_id` to the AWDL netif index**, and
connect non-blocking so the connection task keeps serving USB. Verified.
(main/connections.cpp `conn_open`)

**Rule: MTU 1460, MSS 1400.** 1500-byte frame limit minus the 40-byte AWDL data
header. Was 1280/1220. Not isolated. (sdkconfig.defaults)

**Rule: receive window 49 KB (35 segments), no larger.** Apple peers send a whole
window as one burst inside a slot, and every segment waits in heap until lwIP has
processed it. A 64 KB window emptied the heap (minimum 2 KB), lost packets and dropped
throughput from about 630 to about 200 KB/s. Verified.

**Rule: send buffer 42 KB (30 segments).** A peer that leaves our channel for a slot
stops its ACKs for 64 ms; the buffer must bridge that gap. 28 KB gave about 620 KB/s,
42 KB about 720 KB/s to a Mac. More empties the heap: 56000 bytes gave 588 to 621 KB/s
with a heap minimum of 17 KB and refused frames. Verified.

**Rule: the TX queue holds references to lwIP's pbufs, not copies.** lwIP keeps
unacknowledged data anyway; the copy held every segment twice. Heap minimum while
sending went from 8.5 to 19 KB, `ESP_ERR_NO_MEM` from 94 to 2 per 3 MB. Verified.
(platform/netif.cpp `output_ip6`)

**Fact: RAM is the scarce resource, CPU is not.** At 900 KB/s the CPU is 30 % idle.

**Rule: compile with `-O2` (CONFIG_COMPILER_OPTIMIZATION_PERF).** The default was `-Og`.
Not isolated.

**Rule: keep lwIP out of IRAM.** `CONFIG_LWIP_IRAM_OPTIMIZATION` costs about 30 KB of
heap on the C5 (53 instead of 82 KB free at idle). Verified.

**Rule (v2): no PSRAM support (`CONFIG_SPIRAM`).** Switched on, it slows the code that
runs from flash, also on a board without PSRAM: lwIP took 39 instead of 21 % CPU through
the loopback test (815 instead of 930 KB/s), and receiving from the iPhone fell from
890 to 783 KB/s with 11 instead of 40 % CPU left. Probably the cache, which flash and
PSRAM share on the C5 (not investigated further). Verified.

**Rule (v2): the connection task reads up to 8 blocks per `select()`.** A `select()`
through the VFS costs more CPU than the 4 KB it reports: with one block per pass the task
used 31 % CPU for 570 KB/s, with eight 22 % for 890 KB/s. Verified.
(main/connections.cpp `read_socket`)

**Rule (0.6.1): socket writes are non-blocking.** The stick queues the PC's data per
connection, writes it when the socket has room and returns credit only for what the
socket took; a queue without progress for 15 s ends the connection (`kStallUs`). A
blocking write that gave up after 1 s without progress ended transfers on a lossy link:
lwIP's retransmission timeout is 1.5 s (`CONFIG_LWIP_TCP_RTO_TIME`) and doubles on each
repeat, so the first long pause reported Timeout. (main/connections.cpp `write_socket`)

**Rule: socket queues come from the heap, and the C5 keeps 4 frame copies.** With six
4.7 KB socket queues and sixteen 1.5 KB frame copies in static memory, the C5's free heap
fell to 3.6 KB during a transfer to the Mac and the driver refused data frames (`refused`
above 7000), so every transfer died. The socket queue is now taken from the heap with the
first data of a connection. C5 -> Mac, 6.14 MB, 2026-11-07: 0.6.0 281 and 259 KB/s; now
589, 600 and 541 KB/s, free heap at least 25 KB.

**Fact: BT costs about 36 KB of RAM even while the controller is off.** About 20 KB of it
is the BLE controller's code in IRAM. `CONFIG_BT_CTRL_RUN_IN_FLASH_ONLY` (marked
experimental) moves it to flash and gives about 21 KB back; the wake still advertises
8 ms after the request. While advertising, the controller holds another 28 KB and
returns it. Verified. (sdkconfig.defaults, platform/ble.cpp)

**Rule: run the BT controller only for the wake.** Start (about 10 ms), advertise 1 s,
disable and deinit. It holds about 28 KB while running and returns all of it. The
static reservation from `CONFIG_BT_ENABLED` stays. Verified with three wakes in a row.
(platform/ble.cpp)

**Rule (v2): the task watchdog does not watch the idle task.** Full CPU load is normal
under throughput; the watchdog's report breaks a USB frame (see "USB link") and ends the
session. A hung task shows up on the PC as a missing sign of life instead.
(sdkconfig.defaults)

**Rule: lwIP's out-of-order queue is limited (`TCP_OOSEQ_MAX_PBUFS` 4).** Keep it so;
it is not what fills the heap.

## mDNS

**Rule: answer mDNS queries for `_airdrop` or our instance.** Without answers the Mac
sits at "Waiting..." before /Ask. iPhones do not need it. Verified. (core/mdns.cpp)

**Rule: send the reply unicast to the querier's MAC, IPv6 destination ff02::fb.** The
driver refuses group-addressed data frames. Records: PTR, SRV (port 8770), TXT
`flags=1019`, AAAA, NSEC for host and instance. At most one reply per 100 ms. Verified.

**Rule (v2): answer only questions about us, and not when the answer is known.** A
question is about us when it asks for `_airdrop._tcp.local` as PTR or ANY, or for
`<instance>._airdrop._tcp.local` or `<instance>.local` at any type (an A question is
answered too: the reply's NSEC says there is no A record). Names compare
case-insensitively, compression pointers are followed backwards only. A browse is not
answered while its known answers contain our PTR with at least half our TTL (2250 of
4500 s), as RFC 6762 section 7.1 asks. Anything that cannot be read is answered: a wrong
answer costs airtime, a wrong silence makes the stick undiscoverable (ESP32Drop had that
twice). Of the eight queries captured by ESP32Drop (`firmware-v2/tests/reference`), v2
answers two; the prototype answered all eight, harmless only because of the 100 ms limit.
(core/mdns.cpp `classify_query`)

## USB link

**Fact: the C5 has only the USB Serial/JTAG controller, Full Speed.** Measured with the
prototype's USB benchmark: 961 KB/s C5 to PC, 901 KB/s PC to C5, CPU mostly idle. This is
the hardware ceiling of the whole device. Its descriptors are fixed (Espressif
303a:1001, "USB JTAG/serial debug unit"); the PC can identify the stick only by a
handshake.

**Rule: credit flow control from the PC to the stick.** The ESP-IDF driver drops input
when its RX ring buffer is full (`xRingbufferSendFromISR` result ignored): a
100,587-byte upload arrived as 6,767 bytes. The stick grants credit per connection,
returns it once lwIP has taken the data, and all grants together stay below its USB
receive buffer. Verified. (core/link_credit.cpp, core/link_session.hpp)

**Rule (v2): USB receive buffer 32 KB.** With 16 KB the credit window was 2 KB per
connection and the PC waited for credit: sending to a Mac reached 507 KB/s with the
connection task idle in `select()` 74 % of the time; with 32 KB (4.7 KB per connection)
707 KB/s. Verified. (core/link_session.hpp `kUsbRxBuffer`)

**Fact: sending to a Mac with a 4.7 KB credit window (about 600 KB/s, C5 alone) was
limited by the PC-to-stick USB path, the window and CPU, not by the radio.** Measured
2026-11-08 with temporary counters (C5 -> Mac, 6.14 MB, 2 to 3 runs each):

| Change | KB/s | Note |
|---|---|---|
| none | 604, 606 | CPU idle 10 to 14 %: conn task 40 %, tcpip 17 %, wifi 15 %, radio 14 % |
| TCP send buffer 56000 | 588, 620, 621 | heap minimum 17 KB, frames refused |
| `CONFIG_LWIP_TCPIP_CORE_LOCKING` | 598, 600, 619 | CPU moves from tcpip to conn task |
| credit window 9.5 KB | 655, 656, 679 | heap minimum 18 to 22 KB |
| credit window 12 KB (USB RX buffer 16 KB) | 666, 667, 693 | |
| plus PC writes all allowed frames at once | 653, 654, 660 | |

With the 9.5 KB window the connection task spent about 24 % in `select()` with data still
queued (waiting for the Mac's ACKs) and about 28 % with an empty queue (waiting for the
PC); the PC's sending thread spent 85 to 87 % inside the USB write. So USB PC -> stick ran
at about 780 KB/s while writing, against 901 KB/s idle: with the radio busy the stick
drains its 64-byte USB FIFO more slowly. The conn task needs about 160 CPU cycles per byte
from the PC, against about 60 for the other direction. None of these changes was kept.

**Rule (0.6.3): one connection at a time gets a 10 KB credit window, the others 3 KB.**
The first connection that uses its whole grant (in practice the /Upload) gets
`kRxWindowBulk` until it is released; 5 x 3 KB + 10 KB + 4 KB for control frames still
fits the 32 KB USB receive buffer, so the driver cannot drop data even with six busy
connections. The queue on the stick grows from 3 to 10 KB only for that connection.
C5 -> Mac 663, 684, 693 KB/s (fixed 4.7 KB: 604, 606); PC -> stick through loopback
(test build) 734 instead of 499 KB/s; six connections sending at once: no corrupted
frame. Heap minimum while sending about 20 KB. (core/link_session.hpp)

**Rule (0.6.3): the USB receive interrupt reads the packet length once, and runs at
level 3.** ESP-IDF's driver reads the 64-byte OUT FIFO byte by byte and asks the hardware
before each byte whether data is left (`usb_serial_jtag_ll_read_rxfifo`), at interrupt
level 1 from flash. The PC can send the next packet only once the FIFO is empty, so this
time limits PC -> stick. The project keeps a copy of the driver in
`firmware-v2/components/esp_driver_usb_serial_jtag` (it replaces ESP-IDF's component)
that reads `out_ep1_rec_data_cnt` once, then the bytes, then anything left the original
way. C5 -> Mac, 3 runs each, with the 10 KB window:

| Driver | KB/s |
|---|---|
| ESP-IDF 6.1 | 663, 684, 693 |
| level 3 | 702, 702, 703 |
| packet length read once | 733, 749, 781 |
| both (kept) | 768, 771, 787; again 778, 788, 789 |
| both, handler in IRAM | 786, 787, 787 (not kept: little gain) |

PC -> stick through loopback 829 KB/s; six connections at once 842 and 853 KB/s with no
corrupted frame. When ESP-IDF is updated, compare the copy with the new driver and carry
the two changes (marked "c5-airdrop") over.

**Rule (v2): USB send buffer 16 KB, PC credit 256 KB per connection.** With 8 KB and
64 KB the connection task waited for USB 13 % of the time and stopped reading the socket
meanwhile, so the TCP window towards the sender closed: 592 KB/s; with both raised,
734 KB/s on the same build. Both changed together. Verified. (platform/usb.cpp
`kTxBuffer`, pc core/link.hpp `kPcRxWindow`)

**Fact: the C5 receives at about 900 KB/s, and USB is the limit there.** iPhone 16 -> C5,
6.14 MB video, firmware 0.6.1: 454, 432, then 867, 806, 683, 890, 838, 878 KB/s. In the
slow runs `c5receive` spent all of its time waiting for data, so the PC did not hold it
up; their cause is open. In the fast runs the stick waited for room in the USB send
buffer 40 to 50 % of the time and in `select()` 9 to 20 %.

**Fact: Windows' USB serial driver holds 16 KB and then drops a packet.** A test build of
`c5receive` that stops its reader for 200 ms every 2 s: after each stop the next read
returned 16383 bytes plus 1, and the frame after that was 64 bytes short. At 880 KB/s a
stop of about 18 ms is enough. With the PC's credit window at 256 KB, 0 of 4 receives from
the Mac survived; with 24 or 30 KB, 2 of 3; with 16 KB 4 of 4 (too close to the limit);
with 12 KB 3 of 3, but 830 to 849 KB/s without stops. The stick cannot see the driver
fill: the driver keeps fetching packets until its buffer is full, and only then stops.
Queued reads do not help: with 64 to 256 overlapped `ReadFile` calls pending, the driver
split each 4 KB USB transfer over two reads, receives fell to about 480 KB/s, and 1 of 3
still broke with 200 ms stops.

**Rule (0.6.4, protocol 1.2): the PC's reader confirms Data bytes, the stick keeps 14 KB
unconfirmed at most.** After each read with new Data the reader sends `Received` (0x05)
with the session's total of Data bytes read; `Session::may_read` lets the stick read from
a socket only while the Data bytes sent minus the confirmed ones stay below
`kUsbUnconfirmed` (14 KB; the 2 KB left cover frame overhead and log lines). When the
reader stops, confirmations stop and the stick waits instead of overrunning the driver.
Mac -> C5, firmware 0.6.4: with 200 ms stops and `--log`, 6 of 6 complete at 766 to
791 KB/s (the stops cost about 9 %); without stops 849 to 857 KB/s (12 KB limit: 843 to
853), 0.6.3 without the limit 876 to 889. A diagnostic line showed the stick at the limit
in 51 of 59 samples during a transfer: 14 KB take about 15 ms over USB, plus about 2 ms
until the confirmation arrives. One transfer in the first test stopped after 2 MB for
60 s; none of 25 later ones did. (core/link_session.cpp, pc core/link.cpp)

**Rule: the PC's reader thread never waits for anything but the port.** With
`c5receive --log`, Mac -> C5 broke after about 3 MB with "corrupted frame from the stick"
in 6 of 11 receives; without `--log` it never happened. The stick's driver writes each
frame whole (`usb_serial_jtag_write_bytes` takes it under a mutex or not at all), and the
bad frame held data frames without the 0x00 delimiters between them, so bytes were lost
between stick and program. The cause: `Link::read_loop` handed the stick's log lines to
`log_sink` itself, and printing them took 36 to 160 ms at times. Meanwhile Windows' USB
serial driver filled its buffer and lost one 64-byte USB packet: the broken frame was 64
bytes short. A 1 MB driver queue (`SetupComm`) did not help. The keepalive thread now
hands log lines to `log_sink`, up to 100 ms late: with firmware 0.6.3, 10 of 10 complete
with `--log` (before 4 of 9 broke), 878 to 883 KB/s; without `--log` 876 to 889 KB/s.
(pc core/link.cpp)

**Rule: a connection number is never reused within a session.** In the prototype a
connection's tag was its slot plus a generation, and a late CLOSE for a connection that
had ended closed the next connection in the same slot. This was also why iPhone transfers
hung at "Sending". v2 counts 16-bit numbers up. Verified. (core/link_session.cpp)

**Rule: frames are COBS-encoded with CRC-16, delimited by 0x00.** A host or tool that
writes unrelated bytes to the port cannot inject a frame.

**Rule (v2): one `select()` waits for USB input and the sockets together.** The driver is
also registered as `/dev/usbserjtag`, and `select()` on that descriptor wakes when bytes
arrive. With a separate 1 ms socket `select()` the connection task made about 240 passes
per second while data came from the PC, and USB input waited for the timeout; with one
`select()` it made about 620. Verified. (main/connections.cpp `serve_sockets`)

**Fact: the task watchdog writes straight to the USB hardware, past the driver.** On the
PC this shows up as a corrupted frame from the stick, in the middle of a session. Seen
when lwIP's tcpip task held the CPU for 5 s; the PC's captured "frame" was the watchdog
report. A corrupted frame from the stick therefore points to a watchdog or crash first.
Verified.

**Rule (v2 test build): the TCP test services run above the connection task (6 > 5).**
Below it, the discard service's receive window filled, and both loopback TCP ends
exchanged empty ACKs inside the tcpip task (`tcp_output`) until the task watchdog fired.
Verified. (main/echo.cpp)

**Fact: lwIP's loopback measures neither the PC-to-stick direction nor the radio path.**
Writing into a loopback socket took half the connection task's time, because lwIP
processes both TCP ends there (231 KB/s with the 2 KB credit window; lifting
`CONFIG_LWIP_LOOPBACK_MAX_PBUFS` changed nothing and emptied the heap). In the other
direction the source service on the stick sets the number: 86 to 138 KB/s with the
connection task 87 to 92 % in `select()`, while a Mac sending to the C5 reached 810 to
878 KB/s. The test services on `[::1]` exist only in the test build (`sdkconfig.test`,
`CONFIG_C5_ECHO_SERVICE`); on the normal firmware the connect gets a reset (errno 104).

**Rule: open the port with DTR set and RTS clear.** Linux (`cdc_acm`) sets DTR and RTS
when the port opens. Clearing both then restarted the C5 on every open (uptime 0.6 s at
each of three opens). With DTR set and RTS clear, or both set, it kept running. Verified
on WSL with usbipd; Windows does not restart with either setting.
(pc core/serial_posix.cpp `SerialPort::open`)

**Rule (v2): writes to a port have a time limit (1 s).** A C5 whose firmware does not run
does not read; a write without a limit waited for ever, and the search for sticks hung
on the handshake probe. With the limit, such a board is reported as an unknown Espressif
device. Verified. (pc core/serial_win.cpp, core/serial_posix.cpp)

**Rule: a port that cannot be opened is busy only if the system says so.** A restarting
chip's port is gone for a moment; the probe called that "in use by another program", and
since busy ports are not probed again, it could stay listed as busy. Busy now means
`ERROR_ACCESS_DENIED` on Windows, `EBUSY` or a held `flock` on Linux. Verified on Linux.

**Fact: on Linux, a port another process holds is found through `/proc/*/fd`.** The
search skipped `/dev/ttyACM0` while a shell held it open and found the stick once it was
released. Verified on WSL.

## Flashing and updates

**Rule: restart after flashing through the watchdog, not the reset line.** The RTS reset
after flashing left the USB port hanging once; only unplugging helped. Verified.
(pc core/flasher.cpp)

**Fact: after a watchdog restart the stick reports reset reason "power on".** Observed
in the handshake answer after `esptool --after watchdog-reset`; not investigated.

**Rule: recover a C5 without working firmware through the ROM loader, without a stub
flasher.** With the firmware's start erased, esptool reached the bootloader but its stub
flasher never answered ("Failed to start stub flasher"), and afterwards the port answered
no reset until the stick was unplugged. Twice in a row. `esptool --no-stub` wrote the whole
package at about 42 KB/s (36 s in all; 13 s on Linux). Updating a running stick with the
stub took 10 s (7.6 s on Linux) and never failed. Verified on Windows and on Linux (WSL
with usbipd).

**Fact: espflash 4.7.0 behaves like esptool on a broken C5, and its ROM path is
unreliable.** `write-bin` with the stub failed on an erased app ("Invalid stub handshake
response") and left the port dead until unplugged. With `--no-stub` it wrote the app
(1.19 MB in 12 s), then reported a FlashEnd error; on erased flash it aborted with
"invalid digit found in string" before writing. `write-bin` skips regions whose checksum
already matches and cannot be told not to. Verified on Windows, 2026-11-05.

**Fact: the program's own ROM loader client writes the package in about 8 s on Windows.**
Update, recovery after an erased app start and a fully erased C5 took 8.1 to 9.4 s
(compressed blocks of 1 KB, as esptool sends them without its stub), against 36 s for
`esptool --no-stub` on the same stick. The settings stayed through update and recovery.
On Linux (WSL with usbipd, `c5flash`): update 8.2 s, recovery 9.0 s, a blank C5 8.3 s,
and a C3 refused with nothing written. Verified 2026-11-06. (pc core/flasher.cpp)

**Fact: an update that writes bootloader, partition table and firmware one by one keeps
the settings.** The country stayed "DE" through a normal update and through a recovery.
Verified.

**Fact: flashing a merged image at 0x0 erases the settings (NVS).** The stick then has
no country and stays silent until the PC program sets one. Observed.

**Rule: wait for the port of a C5 without firmware and open it again when it goes.** A
fully erased C5 restarts about every 4 s; its port is there for about 2.7 s and gone for
0.3 to 0.7 s each time. The first try to open it failed with "cannot open COM4"; opening
again until it appears and starting over when it is lost during the reset works every
time. Once in the ROM loader the chip stays. Verified on Windows, 3 of 3.

**Fact: usbipd cannot hold a C5 that restarts every few seconds.** A blank or broken C5
restarts every 4 s and leaves the USB bus each time; usbipd needs several attempts of about
7 s to attach it again, and the chip is gone again before Linux has the port. Hold BOOT
while plugging it in: the ROM loader then waits and usbipd keeps it. After a normal
restart `usbipd attach --auto-attach` takes up to about 25 s. On this PC the USB filter
UsbDk is installed, and `usbipd bind` needs `--force`; until `usbipd unbind`, Windows does
not see the device. Observed 2026-11-06.

**Fact: USB does not tell which ESP32 is plugged in; its ROM loader does.** A C3 and a C5
both report 303A:1001 and "USB JTAG/serial debug unit"; only the device revision differs
(C3 `REV_0101`, C5 `REV_0102`, not documented by Espressif). The ROM's security info
names the chip (ID 5 = C3, 23 = C5) but needs a reset into download mode, so the program
reads it only when the user clicks "Identifizieren", then restarts the board with the
reset line; the C3 ran on afterwards. The USB serial number is the chip's MAC and keeps
the result tied to that board. Verified on Windows with a C3, 2026-11-06.

**Rule: a stick of another protocol version is not served, only offered the update.**
Firmware 0.4.1 refused a setting the PC program needed; the receiver closed the session at
once, again and again, so the stick never counted as connected and the update was never
offered. Now firmware and PC program must speak the same major.minor version: the stick
refuses a session otherwise, and the PC program skips such a stick when choosing one
(`Receiver::wanted_port`) and offers it the firmware update. (pc core/receiver.cpp)

## AirDrop protocol: receiving (PC side)

**Rule: answer /Discover and /Ask at once, with `Connection: close`.** After /Ask, keep
reading the connection until the sender opens the next one; closing earlier makes the
sender give up. Verified. (pc core/receiver.cpp)

**Rule: take /Upload on a new connection or on the /Ask connection.** iOS sends it on a
new connection, macOS (and our own sender) on the /Ask connection; a receiver that waited
only for a new connection hung until it also read the next request on the same one.
Body: DvZip records (4-byte big-endian length; bit 31 = stored, otherwise a zlib stream)
or gzip on older senders, wrapping an odc or newc cpio archive. Unpack while it arrives.

**Rule: the upload ends at the cpio trailer.** The iPhone sometimes never sends the
final empty HTTP chunk; waiting for it hung transfers. Accept an explicit zero-length
DvZip record as end marker too. Verified.

**Fact: OpenSSL in C++ ends the iPhone's TLS without special settings.** OpenSSL 3.6.5
(vcpkg, x64-windows) with defaults and an RSA 2048 certificate: TLS 1.3,
TLS_AES_256_GCM_SHA384, handshake 16 to 34 ms. A 6.14 MB video arrived complete at
879 KB/s; the stick's lowest free heap was 40 KB. Verified once, iPhone to PC,
2026-11-05.

**Rule: decline /Ask with `401 Unauthorized`, empty body, `Connection: keep-alive`.**
That is what an iPhone answered when its user declined a file sent to it; it then closed
the connection itself. A `403 Forbidden` (with or without keeping the connection open)
left the sending iPhone at "Waiting" for good. Verified 2026-11-06.

**Apple:** without codecs in `ReceiverMediaCapabilities` the iPhone converts HEVC video
to H.264 (3.7 MB became 6.14 MB). Keeping originals is meant to become a setting.

**Apple:** senders include AppleDouble `._` entries; skip them. Live Photos arrive as a
`.pvt` directory.

**Apple:** a Mac sends a folder as one `Files` entry with `FileIsDirectory` true,
`FileType` `public.folder` and `FileSize` 0; `/Ask` holds no total, so the size is known
only from the upload. The archive holds the files under `./Folder/...`. Verified
2026-11-09 with the Finder on macOS 27.2.

**Apple:** an iPhone 16 converts unless `ReceiverMediaCapabilities` lists the formats.
With `{"Version":1}` it sent H.264 and JPEG; with the codec and container part of a
macOS 10.13.3 answer (OpenDrop) it sent HEVC video but still JPEG photos; with what a
Mac on macOS 27.2 answers (Version 3, HDR and Dolby Vision HEVC, ProRes, HEIF subtypes
including heics, LivePhotoFormatVersion) it sent HEIC photos too. The receiver sends
that answer without `SupportsAdjustmentBaseResources` and `AssetBundleFormatVersion`.
Verified 2026-11-09. (pc core/receiver.cpp, setting "Originalformate behalten")

**Apple:** with those capabilities an iPhone puts each file in a temporary folder of its
own (`NSIRD_AirDrop_g9uFAN/IMG.MOV`); a Live Photo arrives as `IMG_5260.pvt` holding the
`.HEIC`, the `.MOV` and `metadata.plist`. Converting (originals off), an iPhone 16 sent
`PHMediaFormatConversionRequest-<UUID>/IMG_5474.pvt/` with `IMG_5474.jpg`, `.MOV` and
`metadata.plist`. Verified 2026-11-11.

**Rule: unpack an iPhone's folders.** The receiver drops the `NSIRD_` and
`PHMediaFormatConversionRequest-` folders, unpacks a `.pvt` folder so the photo and the
video stand side by side (as a USB import from an iPhone gives them on Windows), and skips
its `metadata.plist`. Explorer showed the folders as such. (pc core/upload.cpp `safe_target`)

**Rule: place an upload's first path part once.** A folder received a second time used
to be mixed into the first copy, its files renamed to "notiz (1).txt"; now the folder
becomes "Folder (1)" and all its entries follow it. Folders without files are not
created. Verified 2026-11-09. (pc core/upload.cpp `safe_target`)

## AirDrop protocol: sending (PC side)

**Rule: wake receivers with a BLE advertisement before looking for them.** Apple
Continuity type 0x05, non-connectable, random static address, 30 ms interval, all three
advertising channels, raw HCI over VHCI without a host stack. **Apple:** an unlocked
iPad set to "Everyone" announces `_airdrop._tcp` about 1 s after the wake and for about
25 s. Without the wake no iOS device answers: a C5 build that skipped it found only the
Mac in 5 of 5 searches; iPad Air 4, iPhone 7 and iPhone 16 stayed silent, also to SYNs
they acknowledged at the MAC level. Verified. (platform/ble.cpp)

**Rule: ask all receivers in parallel, and stop the open attempts when the search ends.**
/Discover one after another let a silent device hold up the next one for the 5 s connect
timeout (prompt after 7.1 s instead of 1.1 s). Devices listed as AirDrop receivers that
do not answer `/Discover` (other sticks) made `Sender::discover` wait for every attempt
(connect 5 s, TLS 10 s) before the transfer could start: with hopping on, the Mac was
asked 9 to 11 s after it was listed. It now aborts the attempts still open once the
search ends (`Link::abort_to`), and the Mac was asked 0.0 to 0.1 s after it was listed.
Verified.
(pc core/sender.cpp)

**Rule: /Discover on a connection of its own.** An /Ask sent on the /Discover connection
was never answered. Not isolated: that /Ask also lacked `SenderRecordData`.

**Rule: /Ask carries an empty `SenderRecordData`.** Without the key, iOS shows no prompt
and closes the connection after about 44 s; it does not check the content, so no
Apple ID material is needed. Also sent, as an iPad does: `TransferID` (a dict with
`id`), `TransferType`, `Items`, `FileSize`, `ShouldConvertMediaFormats`. A preview
image (`FileIcon`) is not needed. Verified together with the two rules below; the
empty key alone was isolated by ESP32Drop.

**Rule: /Upload on the connection of the accepted /Ask**, with headers `TotalBytes` (the
file size, not the body size) and `TransferID` (same as in /Ask), `Content-Type:
application/x-dvzip`. An /Upload on a new connection without these headers was closed
by the iPad at once. Which of the three made the difference is not isolated; ESP32Drop
uses the same combination.

**Rule: the /Upload body is an odc cpio archive framed as DvZip.** One zlib stream per
128 KiB of archive, then four zero bytes. Receivers reject records larger than the
grain (ESP32Drop). A Mac accepted the archive without the `.` directory entry
ESP32Drop sends. Verified. (pc core/upload.cpp)

**Rule: send a folder as a directory entry with its contents under its name.** The
`Files` entry has `FileIsDirectory` true and `FileType` `public.folder`; the archive
holds `./Folder` and each subfolder with mode 040755, and each file as
`./Folder/sub/file`. A Mac kept the structure, empty folders included. Windows'
`Thumbs.db` and `desktop.ini` are left out. Verified 2026-11-09. (pc core/sender.cpp)

**Rule: give each archive entry its modification time.** With `mtime` 0 a Mac dated every
received file and folder 1 January 1970; with the source's time it keeps the original
date. Verified 2026-11-09. (pc core/sender.cpp `unix_mtime`)

**Rule: RSA 2048 TLS certificate.** OpenDrop uses one; switched from EC P-256 while the
prompt was missing. Not isolated: the empty `SenderRecordData` may have been the only
cause.

**Apple:** "Everyone for 10 minutes" expires; after that a receiver rejects the TLS
handshake with `certificate unknown`. iOS also turns the setting back to contacts only, so
iPhone tests need a fresh setting.

**Fact: the C++ sender reaches the Python prototype's rate.** Same file (6.14 MB video),
same day, back to back to an iPhone 16: C++ 631–652 KiB/s, Python 646 KiB/s. To a MacBook
the C++ sender reached 691 KiB/s (0.71 MB/s). Verified 2026-11-06.

## Windows program

**Rule: show toasts through a Start menu shortcut that carries the app ID**
(`System.AppUserModel.ID`). The Velopack installer creates one with `velopack.C5AirDrop`,
and the program uses that ID; a build that was not installed creates its own shortcut
(`pc/windows/toast.cpp`). A toast sent right after the shortcut was written failed with
`0x80070490` (element not found) or silently; a few minutes later it appeared and its
button click reached the program through the `Activated` event. So the program never
rewrites a matching shortcut. Verified with the installed 0.1.2 on Windows 11,
2026-11-06. A registry-only app ID (`HKCU\Software\Classes\AppUserModelId\<id>`) was
tested only inside the Claude app's container (below), where toasts were never shown.

**Rule: test installers and the program outside the Claude desktop app's container.** The
app is an MSIX package; whatever its shell starts writes `%LOCALAPPDATA%` and `HKCU` into
the package's private copy (`...\Packages\Claude_*\LocalCache\...`), and Windows ends those
processes when the app restarts. A Velopack install from there landed in the container and
vanished overnight. Start such things through `explorer.exe <file>` and keep the files
outside `%LOCALAPPDATA%`. Observed 2026-11-06.

**Rule: catch `winrt::hresult_error` separately; it is not a `std::exception`.** A
refused toast threw it through `catch (const std::exception &)`, and the program ended with
`0xc0000409`. The toast functions now never throw, and the receiver also catches `...`.

**Rule: never hand OpenSSL's Windows DLLs a `FILE*`.** `PEM_write_X509(FILE*)` from our
program aborted with `OPENSSL_Uplink ... no OPENSSL_Applink`; the tray program then
silently never got further. PEM goes through memory BIOs, files through C++ streams.

## Apple behaviour that limits the design

- AWDL peers keep only peers above about -65 dBm (OWL `state.h`). The Mac's antennas
  are about 15 dB weaker than an iPad's at the same distance.
- A Mac sends AWDL only while an AirDrop window is open, rotates its AWDL MAC for every
  session (`ifconfig` keeps showing the old one), and does not recover a broken
  session: the window has to be reopened.
- An iPad opens the TCP connection 0.1 s after its first AWDL frame to us.
- During a transfer an iPhone puts channel 44 into 14 of 16 slots. A Mac receiving
  from the C5 put it into 13 of 16; a Mac sending to the C5 with OpenDrop into only 2
  of 16, so OpenDrop numbers understate the C5.
- Apple devices visit the 2.4 GHz AWDL channel 6 in 1 of 16 slots.
- With the display off iOS keeps AWDL mostly off.

## Measuring

**Fact: current figures, firmware 0.7.0 and 0.7.1, channel 44, hopping on.** From the
measurements above:

| Measurement | Value |
|---|---|
| USB ceiling, idle benchmark | 961 KB/s stick -> PC, 901 KB/s PC -> stick |
| Mac -> C5, 6 MB / 100 MB | 872 to 916 KB/s / 909 KB/s |
| C5 -> Mac, 6 MB / 100 MB | 627 to 884 KB/s (median 835) / 842 KB/s |
| C5 -> Mac, Mac on its power-saving schedule | about 476 to 513 KB/s |
| iPhone 16 -> C5 | 862 to 911 KB/s |
| C5 -> iPhone 16 | 604 to 851 KB/s |
| Mac listed after the search starts | 1.4 to 2.4 s |

**Rule: keep the Apple devices awake and set up for each series.** A locked Mac does not
take AirDrop: several runs failed with "nothing received" and "no matching receiver
found" while the Mac had locked its screen, although its AWDL was still active. Keep the
Mac awake (`caffeinate -d`), keep iOS displays on and auto-lock off, and give
`c5send --to` the receiver's full name: `--to iPhone` once matched another iPhone
("Marcus iPhone 17 (work)"). Single 10 s searches found an inconsistent subset of the
devices around, so they are a weak measure.

**Rule: measure one stick at a time.** Sticks send MIFs whether a PC program runs or not.
With three other sticks running on channel 6, the Mac put 8 to 10 of 16 slots on 44 and 3
to 4 on 6 while receiving from the C5: 461 to 486 KB/s. With the others held in their ROM
loader (`esptool --after no-reset chip-id`) it put 12 to 14 slots on 44: 590 to 605 KB/s,
firmware 0.6.2, 2026-11-08.

**Rule: repeat a slow measurement before looking for a cause, and compare builds only in
a good phase.** At 13:00 on 2026-11-08 the Mac announced its power-saving sequence (7 of
16 slots on 44): Mac -> C5 475 to 478 KB/s, C5 -> Mac 391 to 406 KB/s, with the same build
that had given 853 KB/s twenty minutes before. Once, receiving the test video from an
iPhone took 11.5 s (521 KB/s) directly after sending a file to the same iPhone; the next
try took 6.7 s (917 KB/s).

**Rule: compare send rates only with files that do not compress, such as videos.** DvZip
is compressed and rates count file bytes, so a compressible 7.4 MB file showed 2.6 MB/s
to a Mac, far above what the radio carries.

**Fact: iOS rewrites a few bytes of a video's metadata on every share.** Each copy of the
same video had another hash (32 bytes differ, at offsets 41 to 29810, all in the file
header: new timestamps). Integrity is checked with files iOS passes unchanged, e.g.
`test5m.bin` from the Mac. Verified.

**Fact: the loopback test services take the heap down to about 7 KB.** Both TCP ends
live on the stick then. A heap minimum read after them says nothing about real use;
restart the stick before measuring memory.

**Rule: in a capture, count an ACK from the end of the frame, not from its start.** The
radiotap timestamp marks the start of the frame. A 1528-byte frame at 24 Mbit/s is about
530 us on air, so looking for the ACK within 400 us of the timestamp made every long
frame look unacknowledged.
