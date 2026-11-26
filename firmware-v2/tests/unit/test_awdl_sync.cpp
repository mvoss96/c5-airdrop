// awdl State: phase estimate against the reference values, peer and mesh tables.
#include "awdl_sync.hpp"
#include "check.h"
#include "ref.h"

using namespace c5::awdl;

static const Mac OWN = {0xd2, 0xcf, 0x13, 0xec, 0xaa, 0x5c};
static const Mac M1 = {0x36, 0x3d, 0xd5, 0xb5, 0x73, 0x8c};
static const Mac M2 = {0xf6, 0x8a, 0xed, 0x07, 0x03, 0x30};
static const Mac M3 = {0x22, 0x1d, 0xa4, 0xb1, 0xa9, 0x98};
static const Mac M4 = {0x9a, 0x98, 0x50, 0xad, 0x7d, 0xe7};

static Mac mac_n(int n)
{
    return Mac{0x02, 0x00, 0x00, 0x00, 0x00, static_cast<uint8_t>(n)};
}

// A frame from src that follows master.
static Action frame(const Mac &src, const Mac &master, uint16_t aw_seq)
{
    Action a;
    a.src = src;
    a.subtype = 3;
    a.has_sync = true;
    a.sync_master = master;
    a.aw_seq = aw_seq;
    a.master_channel = 44;
    return a;
}

static void test_gauge_reference(const char *dir)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/inputs/gauge_ps.txt", dir);
    FILE *in = fopen(path, "r");
    FILE *ref = ref_open(dir, "reference_c.txt");
    static ref_line_t r;
    Gauge g;
    char mac[16];
    unsigned aws;
    unsigned long rx;
    unsigned count = 0, compared = 0;
    CHECK(in != nullptr);
    while (in && fscanf(in, "%15s %u %lu", mac, &aws, &rx) == 3) {
        g.add(static_cast<uint32_t>(rx), static_cast<uint16_t>(aws));
        count++;
        if (count % 50 == 0 || count <= 8) {
            CHECK(ref_next(ref, "GAUGE", &r));
            CHECK_EQ(count, ref_int(&r, "samples"));
            uint32_t phase = 0;
            const bool ok = g.phase(phase);
            CHECK_EQ(ok, ref_int(&r, "ok"));
            CHECK_EQ(ok ? phase : 0, ref_int(&r, "phase"));
            compared++;
        }
    }
    if (in) {
        fclose(in);
    }
    fclose(ref);
    CHECK_EQ(compared, 20);
}

static void test_peers()
{
    State s(OWN, 44, 115);
    CHECK(strcmp(s.instance(), "d2cf13ecaa5c") == 0);

    // eight peers fill the table; the ninth replaces the one heard from longest ago
    for (int i = 1; i <= static_cast<int>(kMaxPeers); i++) {
        s.on_action(frame(mac_n(i), M1, 0), 1000, 1000 + i, -50);
    }
    s.on_action(frame(mac_n(1), M1, 0), 2000, 2000, -50);   // peer 1 is now the newest
    s.on_action(frame(mac_n(9), M1, 0), 2001, 2001, -50);
    CHECK(s.find_peer(mac_n(9)) != nullptr);
    CHECK(s.find_peer(mac_n(2)) == nullptr);                // the oldest was peer 2
    CHECK(s.find_peer(mac_n(1)) != nullptr);

    // name and version stay when a later frame lacks them
    State t(OWN, 44, 115);
    Action a = frame(M2, M1, 0);
    strcpy(a.name.data(), "iphone");
    a.version = 0xa2;
    a.devclass = 2;
    t.on_action(a, 0, 10, -60);
    t.on_action(frame(M2, M1, 1), 0, 20, -61);
    const Peer *p = t.find_peer(M2);
    CHECK(p && strcmp(p->name.data(), "iphone") == 0);
    CHECK(p && p->version == 0xa2 && p->devclass == 2);
    CHECK(p && p->rssi == -61 && p->last_us == 20);

    // slot mask for our channel
    Action c = frame(M2, M1, 2);
    c.has_chanseq = true;
    c.chanseq = {44, 44, 149, 0, 0, 0, 0, 44, 6, 44, 44, 44, 0, 0, 0, 44};
    t.on_action(c, 0, 30, -60);
    CHECK_EQ(t.find_peer(M2)->mask, 0x8e83);
    State u(OWN, 149, 124);
    u.on_action(c, 0, 30, -60);
    CHECK_EQ(u.find_peer(M2)->mask, 0x0004);
}

static void test_airdrop()
{
    State s(OWN, 44, 115);
    Receiver list[kMaxPeers];

    Action a = frame(M2, M1, 0);
    a.airdrop = true;
    CHECK(s.on_action(a, 0, 1'000'000, -55));
    CHECK(!s.on_action(a, 0, 1'500'000, -56));              // already announced
    CHECK_EQ(s.receivers(list, kMaxPeers), 1);
    CHECK(list[0].addr == M2 && list[0].rssi == -56);

    // a frame without the announcement does not end it, silence does
    s.on_action(frame(M2, M1, 1), 0, 2'000'000, -55);
    CHECK(!s.expire(1'500'000 + kPeerTimeoutUs));
    CHECK(s.expire(1'500'000 + kPeerTimeoutUs + 1));
    CHECK_EQ(s.receivers(list, kMaxPeers), 0);
    CHECK(!s.expire(9'000'000));
}

static void test_meshes()
{
    State s(OWN, 44, 115);

    // a frame naming us as master starts no mesh
    s.on_action(frame(M2, OWN, 0), 0, 10, -50);
    CHECK(s.find_mesh(OWN) == nullptr);

    // three masters fill the table; a fourth waits until one has been silent 3 s
    const Mac *masters[3] = {&M1, &M2, &M3};
    for (int i = 0; i < 3; i++) {
        s.on_action(frame(*masters[i], *masters[i], 0), 0, 100 + i, -50);
        CHECK(s.find_mesh(*masters[i]) != nullptr);
    }
    s.on_action(frame(M4, M4, 0), 0, 200, -50);
    CHECK(s.find_mesh(M4) == nullptr);
    const int64_t later = 100 + kPeerTimeoutUs + 1;
    s.on_action(frame(M2, M2, 1), 0, later, -50);
    s.on_action(frame(M3, M3, 1), 0, later, -50);
    s.on_action(frame(M4, M4, 0), 0, later, -50);
    CHECK(s.find_mesh(M4) != nullptr);
    CHECK(s.find_mesh(M1) == nullptr);                      // M1 was the silent one

    // defaults, then the master's own frame sets channel and version
    State t(OWN, 44, 115);
    Action member = frame(M2, M1, 5);
    member.master_channel = 149;
    member.version = 0xa2;
    t.on_action(member, 0, 10, -50);
    Mesh *m = t.find_mesh(M1);
    CHECK(m && m->master_channel == 6 && m->version == 0x93);
    Action master = frame(M1, M1, 6);
    master.master_channel = 44;
    master.version = 0xa0;
    t.on_action(master, 0, 20, -50);
    CHECK(m->master_channel == 44 && m->version == 0xa0);
    CHECK(m->aw_base == 6 && m->have_aw_base);

    // election values only from frames that elect this mesh's master
    Action e = frame(M2, M1, 7);
    e.has_election = true;
    e.elect_master = M3;
    e.elect_counter = 99;
    e.elect_metric = 999;
    t.on_action(e, 0, 30, -50);
    CHECK(m->counter == 0 && m->metric == 0);
    e.elect_master = M1;
    t.on_action(e, 0, 40, -50);
    CHECK(m->counter == 99 && m->metric == 999);

    // clock offset between local time and RX timestamps
    t.on_action(e, 5000, 12000, -50);
    CHECK_EQ(t.ts_off(), 7000);
}

// Changing our channel recomputes the peers' slot masks; only Apple's social channels
// have an operating class.
static void test_channel_change()
{
    State s(OWN, 44, 115);
    Action c = frame(M2, M1, 0);
    c.has_chanseq = true;
    c.chanseq = {44, 44, 149, 0, 0, 0, 0, 44, 6, 44, 44, 44, 0, 0, 0, 44};
    s.on_action(c, 0, 10, -60);
    CHECK_EQ(s.find_peer(M2)->mask, 0x8e83);
    s.set_channel(149, 124);
    CHECK_EQ(s.channel(), 149);
    CHECK_EQ(s.opclass(), 124);
    CHECK_EQ(s.find_peer(M2)->mask, 0x0004);
    s.set_channel(6, 81);
    CHECK_EQ(s.find_peer(M2)->mask, 0x0100);

    uint8_t oc = 0;
    CHECK(channel_opclass(6, oc) && oc == 81);
    CHECK(channel_opclass(44, oc) && oc == 115);
    CHECK(channel_opclass(149, oc) && oc == 124);
    CHECK(!channel_opclass(36, oc));
    CHECK(!channel_opclass(0, oc));
}

// A peer's own timing: three frames give the cycle start; one stray frame does not move it.
static void test_own_timing()
{
    // cycle starts at 100'000 in the RX timebase; a frame in AW 70 (index 6, slot 1),
    // 5 ms into it, with 64 TU per slot
    const uint32_t start = 100'000;
    auto at = [&](uint16_t seq, uint32_t into) { return start + (seq % 64) * kAwUs + into; };
    auto counter = [&](uint16_t seq, uint32_t into) {
        const uint32_t pos = (seq % 64) * kAwUs + into;
        return static_cast<uint16_t>((kSlotUs - pos % kSlotUs) / kTuUs);
    };
    CHECK_EQ(frame_phase(at(70, 5000), 70, counter(70, 5000)) / kTuUs, start / kTuUs);

    State s(OWN, 44, 115);
    int64_t now = 1'000'000;
    uint32_t ph = 0;
    const uint16_t seqs[] = {70, 75, 81};
    for (uint16_t q : seqs) {
        Action a = frame(M1, M2, q);
        a.tx_counter = counter(q, 3000);
        s.on_action(a, at(q, 3000), now += 20'000, -50);
    }
    const Peer *p = s.find_peer(M1);
    CHECK(p && own_phase(*p, now, ph));
    CHECK(ph / kTuUs >= start / kTuUs - 1 && ph / kTuUs <= start / kTuUs + 1);
    // a frame whose counter is 9 ms off leaves the median where it was
    Action stray = frame(M1, M2, 90);
    stray.tx_counter = static_cast<uint16_t>(counter(90, 3000) + 9);
    s.on_action(stray, at(90, 3000), now += 20'000, -50);
    CHECK(own_phase(*p, now, ph));
    CHECK(ph / kTuUs >= start / kTuUs - 1 && ph / kTuUs <= start / kTuUs + 1);
    // frames without a counter (our sticks before 0.6.2) are not taken; old timing expires
    CHECK(!own_phase(*p, now + kOwnTimingUs + 1, ph));
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "tests/reference";
    test_gauge_reference(dir);
    test_peers();
    test_airdrop();
    test_meshes();
    test_channel_change();
    test_own_timing();
    return check_summary("awdl_sync");
}
