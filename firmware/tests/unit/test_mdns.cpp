// mdns: which queries get an answer (captured Apple queries and built edge cases), and the
// answer bytes against the prototype's reference values.
#include "check.h"
#include "mdns.hpp"
#include "ref.h"

using namespace c5::mdns;

static ref_line_t r;
static const char *const INST = "2a848543b30c";

// Expected verdicts for the queries captured by ESP32Drop, asked of its instance
// 2a848543b30c. The prototype answered all eight (any query containing "_airdrop").
//   captured0-3: browse for _airdrop._tcp (and other services we do not advertise) with our
//                PTR among the known answers, 4372 s or more of 4500 s left: stay silent
//                (RFC 6762 7.1). ESP32Drop calls 2 and 3 "some known" because it also
//                answers two pairing services; we answer only _airdrop._tcp.
//   captured4-5: A record of our host name: answer (the reply's NSEC says there is none).
//   captured6-7: another device's instance: not ours.
static const struct {
    const char *id;
    QueryVerdict want;
} kCaptured[] = {
    {"captured0", QueryVerdict::AllKnown}, {"captured1", QueryVerdict::AllKnown},
    {"captured2", QueryVerdict::AllKnown}, {"captured3", QueryVerdict::AllKnown},
    {"captured4", QueryVerdict::Answer},   {"captured5", QueryVerdict::Answer},
    {"captured6", QueryVerdict::NotOurs},  {"captured7", QueryVerdict::NotOurs},
};

// Expected verdict for a reference line: the table above for captured queries, the
// prototype's answer for the others.
static QueryVerdict expected(const ref_line_t &line)
{
    const char *id = ref_get(&line, "id");
    for (const auto &c : kCaptured) {
        if (id && strcmp(id, c.id) == 0) {
            return c.want;
        }
    }
    return ref_int(&line, "for_us") ? QueryVerdict::Answer : QueryVerdict::NotOurs;
}

static void test_reference_queries(const char *dir)
{
    FILE *f = ref_open(dir, "reference_c.txt");
    static uint8_t q[1500];
    int cases = 0, changed = 0;
    while (ref_next(f, "MDNS_ASK", &r)) {
        const size_t n = ref_hex(&r, "in", q, sizeof(q));
        const QueryVerdict want = expected(r);
        const QueryVerdict got = classify_query(q, n, ref_get(&r, "instance"));
        CHECK_EQ(static_cast<int>(got), static_cast<int>(want));
        if ((want == QueryVerdict::Answer) != (ref_int(&r, "for_us") == 1)) {
            changed++;
        }
        cases++;
    }
    fclose(f);
    CHECK_EQ(cases, 13);
    CHECK_EQ(changed, 6);                       // captured0-3 and captured6-7
}

// ---- a small DNS message builder for the cases the air has not provided ----

static uint8_t B[512];
static size_t bn;

static void begin(uint16_t questions, uint16_t answers)
{
    memset(B, 0, sizeof(B));
    B[4] = static_cast<uint8_t>(questions >> 8);
    B[5] = static_cast<uint8_t>(questions);
    B[6] = static_cast<uint8_t>(answers >> 8);
    B[7] = static_cast<uint8_t>(answers);
    bn = 12;
}

static void u8(uint8_t v) { B[bn++] = v; }
static void u16(uint16_t v) { u8(static_cast<uint8_t>(v >> 8)); u8(static_cast<uint8_t>(v)); }

// A dotted name as labels; ends with a zero unless a pointer follows.
static void labels(const char *dotted, bool terminate = true)
{
    while (*dotted) {
        const char *dot = strchr(dotted, '.');
        const size_t l = dot ? static_cast<size_t>(dot - dotted) : strlen(dotted);
        u8(static_cast<uint8_t>(l));
        memcpy(&B[bn], dotted, l);
        bn += l;
        dotted += l + (dot ? 1 : 0);
    }
    if (terminate) {
        u8(0);
    }
}

static void pointer(size_t target) { u16(static_cast<uint16_t>(0xc000 | target)); }

static void question_tail(uint16_t type, uint16_t cls = 1) { u16(type); u16(cls); }

static void question(const char *name, uint16_t type)
{
    labels(name);
    question_tail(type);
}

static void known_ptr(const char *target, uint32_t ttl)
{
    labels("_airdrop._tcp.local");
    u16(12);
    u16(1);
    u16(static_cast<uint16_t>(ttl >> 16));
    u16(static_cast<uint16_t>(ttl));
    const size_t len_at = bn;
    u16(0);
    labels(target);
    const size_t rdlen = bn - len_at - 2;
    B[len_at] = static_cast<uint8_t>(rdlen >> 8);
    B[len_at + 1] = static_cast<uint8_t>(rdlen);
}

static QueryVerdict verdict() { return classify_query(B, bn, INST); }

#define CHECK_VERDICT(v) CHECK_EQ(static_cast<int>(verdict()), static_cast<int>(v))

enum : uint16_t { T_A = 1, T_PTR = 12, T_TXT = 16, T_AAAA = 28, T_SRV = 33, T_ANY = 255 };

static void test_built_queries()
{
    // a browse: answered, unless the asker lists our PTR with at least half our TTL
    begin(1, 0);
    question("_airdrop._tcp.local", T_PTR);
    CHECK_VERDICT(QueryVerdict::Answer);

    begin(1, 1);
    question("_airdrop._tcp.local", T_PTR);
    known_ptr("2a848543b30c._airdrop._tcp.local", kPtrTtl);
    CHECK_VERDICT(QueryVerdict::AllKnown);

    begin(1, 1);
    question("_airdrop._tcp.local", T_PTR);
    known_ptr("2a848543b30c._airdrop._tcp.local", kPtrTtl / 2);
    CHECK_VERDICT(QueryVerdict::AllKnown);      // exactly half is still enough

    begin(1, 1);
    question("_airdrop._tcp.local", T_PTR);
    known_ptr("2a848543b30c._airdrop._tcp.local", kPtrTtl / 2 - 1);
    CHECK_VERDICT(QueryVerdict::Answer);

    // a known answer for another device does not silence us
    begin(1, 1);
    question("_airdrop._tcp.local", T_PTR);
    known_ptr("3219d6124af2._airdrop._tcp.local", kPtrTtl);
    CHECK_VERDICT(QueryVerdict::Answer);

    // ANY on the service name behaves like PTR
    begin(1, 1);
    question("_airdrop._tcp.local", T_ANY);
    known_ptr("2a848543b30c._airdrop._tcp.local", kPtrTtl);
    CHECK_VERDICT(QueryVerdict::AllKnown);

    // a question about our instance needs a fresh answer, known PTR or not
    begin(2, 1);
    question("_airdrop._tcp.local", T_PTR);
    question("2a848543b30c._airdrop._tcp.local", T_SRV);
    known_ptr("2a848543b30c._airdrop._tcp.local", kPtrTtl);
    CHECK_VERDICT(QueryVerdict::Answer);

    // our names at any type, also A, which we answer with NSEC
    const uint16_t types[] = {T_SRV, T_TXT, T_ANY};
    for (uint16_t t : types) {
        begin(1, 0);
        question("2a848543b30c._airdrop._tcp.local", t);
        CHECK_VERDICT(QueryVerdict::Answer);
    }
    begin(1, 0);
    question("2a848543b30c.local", T_AAAA);
    CHECK_VERDICT(QueryVerdict::Answer);
    begin(1, 0);
    question("2a848543b30c.local", T_A);
    CHECK_VERDICT(QueryVerdict::Answer);

    // other devices' names, and other services
    begin(1, 0);
    question("3219d6124af2._airdrop._tcp.local", T_SRV);
    CHECK_VERDICT(QueryVerdict::NotOurs);
    begin(1, 0);
    question("_companion-link._tcp.local", T_PTR);
    CHECK_VERDICT(QueryVerdict::NotOurs);
    begin(1, 0);
    question("_airdrop._tcp.local", T_SRV);     // the service name, but not as a browse
    CHECK_VERDICT(QueryVerdict::NotOurs);

    // names compare case-insensitively; the unicast-response bit changes nothing
    begin(1, 0);
    labels("_AIRDROP._TCP.Local");
    question_tail(T_PTR, 0x8001);
    CHECK_VERDICT(QueryVerdict::Answer);
    begin(1, 0);
    question("2A848543B30C.LOCAL", T_AAAA);
    CHECK_VERDICT(QueryVerdict::Answer);

    // a compressed name: our instance label, then a pointer to the service name of an
    // earlier question that is not ours by itself
    begin(2, 0);
    const size_t service_at = bn;
    question("_airdrop._tcp.local", T_A);
    labels("2a848543b30c", false);
    pointer(service_at);
    question_tail(T_SRV);
    CHECK_VERDICT(QueryVerdict::Answer);
    begin(1, 0);
    question("_airdrop._tcp.local", T_A);
    CHECK_VERDICT(QueryVerdict::NotOurs);

    // malformed names are answered as a precaution: a pointer to itself, a forward
    // pointer, a label running past the end
    begin(1, 0);
    pointer(12);
    question_tail(T_PTR);
    CHECK_VERDICT(QueryVerdict::Answer);
    begin(1, 0);
    pointer(40);
    question_tail(T_PTR);
    CHECK_VERDICT(QueryVerdict::Answer);
    begin(1, 0);
    u8(60);
    labels("short");
    CHECK_VERDICT(QueryVerdict::Answer);

    // a known-answer section cut short: answered
    begin(1, 1);
    question("_airdrop._tcp.local", T_PTR);
    known_ptr("2a848543b30c._airdrop._tcp.local", kPtrTtl);
    bn -= 5;
    CHECK_VERDICT(QueryVerdict::Answer);

    // not a query
    begin(1, 0);
    question("_airdrop._tcp.local", T_PTR);
    B[2] = 0x84;
    CHECK_VERDICT(QueryVerdict::NotOurs);
    begin(0, 0);
    CHECK_VERDICT(QueryVerdict::NotOurs);
    CHECK_EQ(static_cast<int>(classify_query(B, 11, INST)), static_cast<int>(QueryVerdict::NotOurs));
}

static void test_reply(const char *dir)
{
    FILE *f = ref_open(dir, "reference_c.txt");
    int cases = 0;
    while (ref_next(f, "MDNS_REPLY", &r)) {
        Ipv6 ll;
        uint8_t want[600], got[600];
        ref_hex(&r, "ll", ll.data(), ll.size());
        const size_t want_len = ref_hex(&r, "out", want, sizeof(want));
        const size_t got_len = build_reply(got, sizeof(got), ll, ref_get(&r, "instance"),
                                           static_cast<uint16_t>(ref_int(&r, "port")));
        CHECK_BYTES(got, got_len, want, want_len);
        cases++;
    }
    fclose(f);
    CHECK_EQ(cases, 3);

    f = ref_open(dir, "reference_c.txt");
    CHECK(ref_next(f, "MDNS_REPLY_SMALL", &r));
    uint8_t small[600];
    const Ipv6 ll = {0xfe, 0x80, 0, 0, 0, 0, 0, 0, 0xd0, 0xcf, 0x13, 0xff, 0xfe, 0xec, 0xaa, 0x5c};
    CHECK_EQ(build_reply(small, static_cast<size_t>(ref_int(&r, "cap")), ll, "d2cf13ecaa5c", 8770),
             ref_int(&r, "len"));
    fclose(f);
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "tests/reference";
    test_reference_queries(dir);
    test_built_queries();
    test_reply(dir);
    return check_summary("mdns");
}
