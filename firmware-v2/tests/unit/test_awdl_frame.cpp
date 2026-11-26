// awdl frames against the prototype's reference values (MIF, PARSE, DATAHDR), and
// finding the IPv6 packet in received data frames.
#include <cstring>

#include "awdl_frame.hpp"
#include "check.h"
#include "ref.h"

using namespace c5::awdl;

static ref_line_t r;

template <size_t N>
static void read_hex(const char *key, std::array<uint8_t, N> &out)
{
    ref_hex(&r, key, out.data(), N);
}

// v2 announces distance 4 to the master instead of the prototype's 1: with distance 1 and
// correct AW numbers Apple peers took the stick as their sync source (lessons.md).
static void expect_v2_distance(uint8_t *mif, size_t len)
{
    for (size_t o = 40; o + 3 <= len;) {
        const uint8_t type = mif[o];
        const size_t n = mif[o + 1] | mif[o + 2] << 8;
        uint8_t *v = &mif[o + 3];
        if (type == 5 && n > 3) {                       // election v1
            v[3] = 4;
        } else if (type == 24 && n >= 20) {             // election v2: after master, source, counter
            v[16] = 4;
            v[17] = v[18] = v[19] = 0;
        }
        o += 3 + n;
    }
}

static void test_mif(const char *dir)
{
    FILE *f = ref_open(dir, "reference_c.txt");
    int cases = 0;
    while (ref_next(f, "MIF", &r)) {
        uint8_t entry[2], want[kMifMax], got[kMifMax];
        MifParams p;
        read_hex("src", p.src);
        read_hex("master", p.master);
        ref_hex(&r, "entry", entry, 2);
        const size_t want_len = ref_hex(&r, "out", want, sizeof(want));
        expect_v2_distance(want, want_len);
        p.instance = ref_get(&r, "instance");
        p.channel = static_cast<uint8_t>(ref_int(&r, "channel"));
        CHECK_EQ(entry[0], p.channel);          // the sequence entry repeats the channel
        uint8_t opclass = 0;
        CHECK(channel_opclass(p.channel, opclass));
        CHECK_EQ(entry[1], opclass);
        p.master_channel = static_cast<uint8_t>(ref_int(&r, "master_channel"));
        p.master_metric = static_cast<uint32_t>(ref_int(&r, "metric"));
        p.master_counter = static_cast<uint32_t>(ref_int(&r, "counter"));
        p.version = static_cast<uint8_t>(ref_int(&r, "version"));
        p.tsf_us = static_cast<uint32_t>(ref_int(&r, "tsf"));
        p.cur_aw_seq = static_cast<uint16_t>(ref_int(&r, "aw_seq"));
        p.remaining_tu = static_cast<uint16_t>(ref_int(&r, "remaining"));
        const size_t got_len = build_mif(got, p);
        CHECK(got_len <= kMifMax);
        CHECK_BYTES(got, got_len, want, want_len);
        cases++;
    }
    fclose(f);
    CHECK_EQ(cases, 8);
}

static void check_mac(const char *key, const Mac &got)
{
    uint8_t want[6];
    const size_t n = ref_hex(&r, key, want, sizeof(want));
    check_bytes_at(__FILE__, __LINE__, key, got.data(), got.size(), want, n);
}

static void test_parse(const char *dir)
{
    FILE *f = ref_open(dir, "reference_c.txt");
    int cases = 0;
    static uint8_t in[2048];
    while (ref_next(f, "PARSE", &r)) {
        const size_t n = ref_hex(&r, "in", in, sizeof(in));
        Action a;
        const bool ok = parse_action(in, n, a);
        CHECK_EQ(ok, ref_int(&r, "ok"));
        cases++;
        if (!ok) {
            continue;
        }
        check_mac("src", a.src);
        CHECK_EQ(a.subtype, ref_int(&r, "subtype"));
        CHECK_EQ(a.has_sync, ref_int(&r, "sync"));
        if (a.has_sync) {
            check_mac("sync_master", a.sync_master);
            CHECK_EQ(a.aw_seq, ref_int(&r, "aw_seq"));
            CHECK_EQ(a.master_channel, ref_int(&r, "master_channel"));
        }
        CHECK_EQ(a.has_election, ref_int(&r, "election"));
        if (a.has_election) {
            check_mac("elect_master", a.elect_master);
            CHECK_EQ(a.elect_counter, ref_int(&r, "elect_counter"));
            CHECK_EQ(a.elect_metric, ref_int(&r, "elect_metric"));
        }
        CHECK_EQ(a.has_chanseq, ref_int(&r, "chanseq"));
        if (a.has_chanseq) {
            uint8_t want[kSlots];
            const size_t wn = ref_hex(&r, "seq", want, sizeof(want));
            CHECK_BYTES(a.chanseq.data(), a.chanseq.size(), want, wn);
        }
        CHECK_EQ(a.version, ref_int(&r, "version"));
        CHECK_EQ(a.devclass, ref_int(&r, "devclass"));
        const char *name = ref_get(&r, "name");
        CHECK(strcmp(a.name[0] ? a.name.data() : "-", name ? name : "") == 0);
        CHECK_EQ(a.airdrop, ref_int(&r, "airdrop"));
    }
    fclose(f);
    CHECK_EQ(cases, 23);
}

static void test_datahdr(const char *dir)
{
    FILE *f = ref_open(dir, "reference_c.txt");
    int cases = 0;
    while (ref_next(f, "DATAHDR", &r)) {
        Mac dst, src;
        uint8_t want[64], got[kDataHdrLen];
        read_hex("dst", dst);
        read_hex("src", src);
        const size_t want_len = ref_hex(&r, "out", want, sizeof(want));
        build_data_hdr(got, dst, src, static_cast<uint16_t>(ref_int(&r, "seq")));
        CHECK_BYTES(got, sizeof(got), want, want_len);
        cases++;
    }
    fclose(f);
    CHECK_EQ(cases, 3);
}

// Our MIF reads back: no TLV 0 or 17, macOS device class.
static void test_mif_reads_back()
{
    static uint8_t buf[kMifMax];
    MifParams p;
    p.src = {0x02, 1, 2, 3, 4, 5};
    p.master = {0x36, 6, 7, 8, 9, 10};
    p.instance = "0201020304ff";
    p.channel = 44;
    Action a;

    CHECK(parse_action(buf, build_mif(buf, p), a));
    CHECK(!(a.tlv_types & 1u));
    CHECK_EQ(a.devclass, 1);
    CHECK(!(a.tlv_types & (1u << 17)));
}

// The IPv6 packet is found behind our own data header and behind the QoS variants
// Apple devices send; anything else gives 0.
static void test_ip6_offset()
{
    static uint8_t f[128];
    const Mac a = {0x02, 1, 2, 3, 4, 5}, b = {0x36, 6, 7, 8, 9, 10};
    build_data_hdr(f, a, b, 7);
    f[kDataHdrLen] = 0x60;                      // IPv6 version
    CHECK_EQ(data_ip6_offset(f, kDataHdrLen + 40), kDataHdrLen);
    CHECK_EQ(data_ip6_offset(f, kDataHdrLen + 39), 0);      // shorter than an IPv6 header
    f[kDataHdrLen] = 0x45;                      // IPv4
    CHECK_EQ(data_ip6_offset(f, sizeof(f)), 0);

    // QoS data (+2), then with HT control (+4 more): shift the body
    static uint8_t q[128];
    std::memcpy(q, f, 24);
    std::memcpy(&q[26], &f[24], 16);
    q[0] = 0x88;
    q[26 + 16] = 0x60;
    CHECK_EQ(data_ip6_offset(q, sizeof(q)), 42u);
    std::memset(q, 0, sizeof(q));
    std::memcpy(q, f, 24);
    std::memcpy(&q[30], &f[24], 16);
    q[0] = 0x88;
    q[1] = 0x80;
    q[30 + 16] = 0x60;
    CHECK_EQ(data_ip6_offset(q, sizeof(q)), 46u);
    q[30] = 0xab;                               // not Apple's LLC/SNAP
    CHECK_EQ(data_ip6_offset(q, sizeof(q)), 0);
    CHECK_EQ(data_ip6_offset(q, 10), 0);
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "tests/reference";
    test_mif(dir);
    test_parse(dir);
    test_datahdr(dir);
    test_ip6_offset();
    test_mif_reads_back();
    return check_summary("awdl_frame");
}
