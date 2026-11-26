// awdl scheduling: send windows against the reference values, MIF timing and the rule that
// data goes out only in the receiver's own slots.
#include <cstdlib>

#include "awdl_sched.hpp"
#include "check.h"
#include "ref.h"

using namespace c5::awdl;

static const Mac OWN = {0xd2, 0xcf, 0x13, 0xec, 0xaa, 0x5c};
static const Mac MASTER = {0x36, 0x3d, 0xd5, 0xb5, 0x73, 0x8c};
static const Mac RECV = {0xf6, 0x8a, 0xed, 0x07, 0x03, 0x30};     // 44 in slot 0 only
static const Mac OTHER = {0x9a, 0x98, 0x50, 0xad, 0x7d, 0xe7};    // not a peer

class CaptureMif : public MifSink {
public:
    void send_mif(const uint8_t *frame, size_t len) override
    {
        count++;
        memcpy(last, frame, len);
        last_len = len;
    }
    int count = 0;
    uint8_t last[kMifMax] = {};
    size_t last_len = 0;
};

static void test_window_reference(const char *dir)
{
    FILE *f = ref_open(dir, "reference_c.txt");
    static ref_line_t r;
    int cases = 0;
    while (ref_next(f, "WINDOW", &r)) {
        const auto mask = static_cast<uint16_t>(strtoul(ref_get(&r, "mask"), nullptr, 16));
        const auto pos = static_cast<uint32_t>(ref_int(&r, "position"));
        // the reference comes from the C firmware, whose guard was 12 ms
        CHECK_EQ(window_open(mask, pos, 12'000), ref_int(&r, "open"));
        cases++;
    }
    fclose(f);
    CHECK_EQ(cases, 1009);
}

// Frames from the master (44 in every slot) and the receiver (44 in slot 0), with RX time
// = local time so the clock offset is 0. Returns the time of the last frame.
static int64_t build_mesh(State &s)
{
    const int64_t t0 = 5 * static_cast<int64_t>(kAwcUs);
    int64_t now = 0;
    for (int k = 0; k < 8; k++) {
        now = t0 + static_cast<int64_t>(k) * kAwUs + 3000;     // 3 ms into AW k
        Action a;
        a.src = MASTER;
        a.has_sync = true;
        a.sync_master = MASTER;
        a.aw_seq = static_cast<uint16_t>(k);
        a.master_channel = 44;
        a.has_chanseq = true;
        a.chanseq.fill(44);
        s.on_action(a, static_cast<uint32_t>(now), now, -50);

        a.src = RECV;
        a.chanseq.fill(6);
        a.chanseq[0] = 44;
        s.on_action(a, static_cast<uint32_t>(now), now, -55);
    }
    return now;
}

static void test_schedule()
{
    State s(OWN, 44, 115);
    CaptureMif sink;
    const int64_t last = build_mesh(s);
    Mesh *m = s.find_mesh(MASTER);
    uint32_t phase = 0;
    CHECK(m && m->gauge.phase(phase));

    // local time of a position in the first cycle starting after the last frame; every
    // check below stays within 3 s of that frame
    int64_t cycle = (last / kAwcUs) * static_cast<int64_t>(kAwcUs) + phase;
    if (cycle <= last) {
        cycle += kAwcUs;
    }
    CHECK(cycle + kAwcUs + 2000 - last < kPeerTimeoutUs);
    auto at = [cycle](int64_t pos) { return cycle + pos; };

    // slot 0, 5 ms in: the mesh window is open, a MIF goes out, both peers may receive
    sched_tick(s, at(5000), sink);
    CHECK(m->open);
    CHECK_EQ(sink.count, 1);
    CHECK(may_send(s, RECV));
    CHECK(may_send(s, MASTER));
    CHECK(may_send(s, OTHER));                  // unknown peer: any open window

    // the MIF: our address, the mesh's master, our channel everywhere, AirDrop on
    Action a;
    CHECK(parse_action(sink.last, sink.last_len, a));
    CHECK(a.src == OWN);
    CHECK(a.sync_master == MASTER);
    CHECK(a.airdrop);
    CHECK_EQ(a.chanseq[0], 44);
    CHECK_EQ(a.chanseq[15], 44);
    CHECK_EQ(a.master_channel, 44);
    const uint32_t rx_now = static_cast<uint32_t>(at(5000));
    // 5 ms into the cycle: AW index 0, so a multiple of 64 (counting alone gave one less)
    CHECK_EQ(a.aw_seq % 64, 0);
    CHECK_EQ(a.aw_seq, current_aw_seq(m->aw_base, m->aw_base_ts, rx_now, 5000));

    // 10 ms later: no second MIF yet; 40 ms after the first: the next one
    sched_tick(s, at(15000), sink);
    CHECK_EQ(sink.count, 1);
    sched_tick(s, at(45000), sink);
    CHECK_EQ(sink.count, 2);

    // end of slot 0 inside the receiver's guard: the mesh is still open (the master
    // listens in slot 1 too), but not for the receiver
    sched_tick(s, at(kSlotUs - kWinGuardUs / 2), sink);
    CHECK(m->open);
    CHECK(!may_send(s, RECV));
    CHECK(may_send(s, MASTER));

    // slot 5: the receiver is on channel 6
    sched_tick(s, at(5 * kSlotUs + 20000), sink);
    CHECK(m->open);
    CHECK(!may_send(s, RECV));
    CHECK(may_send(s, MASTER));

    // slot 0 of the next cycle, inside the receiver's lead: open for the mesh only
    sched_tick(s, at(kAwcUs + 500), sink);
    CHECK(m->open);
    CHECK(!may_send(s, RECV));
    sched_tick(s, at(kAwcUs + kWinLeadUs + 1000), sink);
    CHECK(may_send(s, RECV));

    // 3 s without frames: the mesh is gone, nothing may be sent
    const int before = sink.count;
    sched_tick(s, last + kPeerTimeoutUs + 1, sink);
    CHECK(!m->open);
    CHECK_EQ(sink.count, before);
    CHECK(!may_send(s, RECV));
    CHECK(!may_send(s, OTHER));
}

// Channel hopping: with 6 in our slot 5, the receiver (6 there) may get data in slot 5,
// but only while the radio is tuned to 6; the master (44 there) may not.
static void test_hopping()
{
    State s(OWN, 44, 115);
    CaptureMif sink;
    const int64_t last = build_mesh(s);
    ChannelSeq seq;
    seq.fill(44);
    seq[5] = 6;
    s.set_sequence(seq);
    Mesh *m = s.find_mesh(MASTER);
    uint32_t phase = 0;
    CHECK(m && m->gauge.phase(phase));
    int64_t cycle = (last / kAwcUs) * static_cast<int64_t>(kAwcUs) + phase;
    if (cycle <= last) {
        cycle += kAwcUs;
    }
    auto at = [cycle](int64_t pos) { return cycle + pos; };

    sched_tick(s, at(5 * kSlotUs + 2000), sink);
    CHECK_EQ(hop_channel(s, &RECV), 6);
    CHECK_EQ(s.tuned(), 44);                    // not switched yet: nothing goes out
    CHECK(!may_send(s, RECV));
    CHECK_EQ(sink.count, 0);
    s.set_tuned(6);
    sched_tick(s, at(5 * kSlotUs + 3000), sink);
    CHECK(may_send(s, RECV));
    CHECK(!may_send(s, MASTER));
    CHECK_EQ(sink.count, 1);                    // a MIF on 6 for the receiver
    Action a;
    CHECK(parse_action(sink.last, sink.last_len, a));
    CHECK_EQ(a.chanseq[5], 6);
    CHECK_EQ(a.chanseq[0], 44);

    // the 2.4 GHz guard before the end of the slot
    sched_tick(s, at(6 * kSlotUs - kWinGuard24Us / 2), sink);
    CHECK(!may_send(s, RECV));
    // slot 6: back to 44
    sched_tick(s, at(6 * kSlotUs + 2000), sink);
    CHECK_EQ(hop_channel(s, &RECV), 44);
    CHECK_EQ(hop_channel(s, nullptr), 44);      // no peer to follow: home
    sched_tick(s, at(kAwcUs + 5 * kSlotUs + 2000), sink);
    CHECK_EQ(hop_channel(s, &OTHER), 44);       // unknown peer: home
}

// The end guard: 12 ms on 5 GHz, 4 ms on 2.4 GHz; the lead is 1 ms.
static void test_guard()
{
    const uint16_t mask = 0x0001;               // slot 0 only
    CHECK(window_open(mask, kSlotUs - kWinGuardUs - 1));
    CHECK(!window_open(mask, kSlotUs - kWinGuardUs));
    CHECK(!window_open(mask, 10));              // inside the lead
    CHECK_EQ(guard_for(6), kWinGuard24Us);          // 2.4 GHz: the short end guard
    CHECK_EQ(guard_for(44), kWinGuardUs);
}

// The AW number follows the phase, also when the last frame came late in its AW.
static void test_current_aw_seq()
{
    // AW 100 (index 36 in the cycle) announced 15 ms into it; 3 ms later AW 101 has begun
    const uint32_t ts = 1'000'000;
    const uint32_t pos = 36 * kAwUs + 15'000;
    CHECK_EQ(current_aw_seq(100, ts, ts, pos), 100);
    CHECK_EQ(current_aw_seq(100, ts, ts + 3'000, pos + 3'000), 101);
    // a whole cycle and two AWs later
    CHECK_EQ(current_aw_seq(100, ts, ts + kAwcUs + 2 * kAwUs, (pos + 2 * kAwUs) % kAwcUs), 166);
    // across the end of the cycle: index 63 -> 0
    const uint32_t late = 63 * kAwUs + 10'000;
    CHECK_EQ(current_aw_seq(127, ts, ts + 8'000, (late + 8'000) % kAwcUs), 128);
    // across the 16-bit wrap of the counter
    CHECK_EQ(current_aw_seq(65535, ts, ts + 8'000, (late + 8'000) % kAwcUs), 0);
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "tests/reference";
    test_window_reference(dir);
    test_schedule();
    test_hopping();
    test_guard();
    test_current_aw_seq();
    return check_summary("awdl_sched");
}
