/*
 * mDNS for the AirDrop service; see mdns.hpp.
 */
#include "mdns.hpp"

#include <cstdio>
#include <cstring>

namespace c5::mdns {

namespace {

enum class RecordType : uint16_t { Ptr = 12, Txt = 16, Aaaa = 28, Srv = 33, Nsec = 47, Any = 255 };
enum class RecordClass : uint16_t {
    In = 0x0001,
    InFlush = 0x8001,                           // unique record: replaces cached copies
};

constexpr uint32_t kTtlUnique = 120;
constexpr uint16_t kMdnsPort = 5353;
constexpr uint8_t kIpProtoUdp = 17;
constexpr Ipv6 kMdnsGroup = {0xff, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xfb};
constexpr char kTxtFlags[] = "flags=1019";
constexpr char kService[] = "_airdrop._tcp.local";
constexpr int kMaxJumps = 16;                   // compression pointers per name

uint16_t get16(const uint8_t *p)
{
    return static_cast<uint16_t>(p[0] << 8 | p[1]);
}

uint32_t get32(const uint8_t *p)
{
    return static_cast<uint32_t>(get16(p)) << 16 | get16(p + 2);
}

int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

// Offset after the name at p, which ends at its terminating zero or at a compression
// pointer. False if the name runs past the end or uses a reserved label type.
bool skip_name(const uint8_t *m, size_t len, size_t p, size_t &after)
{
    while (p < len) {
        const uint8_t l = m[p];
        if (l == 0) {
            after = p + 1;
            return true;
        }
        if ((l & 0xc0) == 0xc0) {
            after = p + 2;
            return after <= len;
        }
        if (l & 0xc0) {
            return false;
        }
        p += 1 + static_cast<size_t>(l);
    }
    return false;
}

// Follow a compression pointer at p. Only backward pointers are allowed, which rules out
// loops; the jump count is a second guard.
bool follow(const uint8_t *m, size_t len, size_t &p, int &jumps)
{
    if (p + 2 > len || ++jumps > kMaxJumps) {
        return false;
    }
    const size_t target = static_cast<size_t>(m[p] & 0x3f) << 8 | m[p + 1];
    if (target >= p) {
        return false;
    }
    p = target;
    return true;
}

// Can the name at p be read completely, pointers included?
bool name_ok(const uint8_t *m, size_t len, size_t p)
{
    int jumps = 0;
    while (p < len) {
        const uint8_t l = m[p];
        if (l == 0) {
            return true;
        }
        if ((l & 0xc0) == 0xc0) {
            if (!follow(m, len, p, jumps)) {
                return false;
            }
            continue;
        }
        if ((l & 0xc0) || p + 1 + l > len) {
            return false;
        }
        p += 1 + static_cast<size_t>(l);
    }
    return false;
}

// Does the name at p equal "<first>.<rest>", or "<rest>" when first is null? DNS names
// compare case-insensitively. False also for a malformed name; check name_ok first.
bool name_eq(const uint8_t *m, size_t len, size_t p, const char *first, const char *rest)
{
    const char *want = first ? first : rest;
    bool in_first = first != nullptr;
    int jumps = 0;
    while (p < len) {
        const uint8_t l = m[p];
        if (l == 0) {
            return *want == 0 && !in_first;
        }
        if ((l & 0xc0) == 0xc0) {
            if (!follow(m, len, p, jumps)) {
                return false;
            }
            continue;
        }
        if ((l & 0xc0) || p + 1 + l > len) {
            return false;
        }
        for (size_t i = 0; i < l; i++) {
            if (want[i] == 0 || want[i] == '.' ||
                lower(m[p + 1 + i]) != lower(static_cast<unsigned char>(want[i]))) {
                return false;
            }
        }
        want += l;
        if (in_first) {
            if (*want != 0) {
                return false;                   // first is exactly one label
            }
            want = rest;
            in_first = false;
        } else if (*want == '.') {
            want++;
        } else if (*want != 0) {
            return false;
        }
        p += 1 + static_cast<size_t>(l);
    }
    return false;
}

uint8_t *put16(uint8_t *p, uint16_t v)
{
    *p++ = static_cast<uint8_t>(v >> 8);
    *p++ = static_cast<uint8_t>(v);
    return p;
}

// A dotted name as DNS labels: "a.b.local" becomes 1 a 1 b 5 local 0.
uint8_t *put_name(uint8_t *p, const char *name)
{
    while (*name) {
        const char *dot = std::strchr(name, '.');
        const size_t n = dot ? static_cast<size_t>(dot - name) : std::strlen(name);
        *p++ = static_cast<uint8_t>(n);
        std::memcpy(p, name, n);
        p += n;
        name += n + (dot ? 1 : 0);
    }
    *p++ = 0;
    return p;
}

// Record header; returns where the 2-byte data length goes.
uint8_t *put_record(uint8_t *p, const char *name, RecordType type, RecordClass cls,
                    uint32_t ttl)
{
    p = put_name(p, name);
    p = put16(p, static_cast<uint16_t>(type));
    p = put16(p, static_cast<uint16_t>(cls));
    p = put16(p, static_cast<uint16_t>(ttl >> 16));
    p = put16(p, static_cast<uint16_t>(ttl));
    return p;
}

// Fill in the data length of the record whose length field is at len_pos.
void end_record(uint8_t *len_pos, const uint8_t *end)
{
    put16(len_pos, static_cast<uint16_t>(end - (len_pos + 2)));
}

size_t build_dns(uint8_t *d, const Ipv6 &ll, const char *instance, uint16_t port)
{
    char inst[48], host[32];
    std::snprintf(inst, sizeof(inst), "%s._airdrop._tcp.local", instance);
    std::snprintf(host, sizeof(host), "%s.local", instance);

    uint8_t *p = d;
    p = put16(p, 0);                            // id
    p = put16(p, 0x8400);                       // response, authoritative
    p = put16(p, 0);                            // questions
    p = put16(p, 6);                            // answers
    p = put16(p, 0);                            // authority
    p = put16(p, 0);                            // additional

    uint8_t *len;
    p = put_record(p, kService, RecordType::Ptr, RecordClass::In, kPtrTtl);
    len = p;
    p += 2;
    p = put_name(p, inst);
    end_record(len, p);

    p = put_record(p, inst, RecordType::Srv, RecordClass::InFlush, kTtlUnique);
    len = p;
    p += 2;
    p = put16(p, 0);                            // priority
    p = put16(p, 0);                            // weight
    p = put16(p, port);
    p = put_name(p, host);
    end_record(len, p);

    p = put_record(p, inst, RecordType::Txt, RecordClass::InFlush, kTtlUnique);
    len = p;
    p += 2;
    *p++ = sizeof(kTxtFlags) - 1;
    std::memcpy(p, kTxtFlags, sizeof(kTxtFlags) - 1);
    p += sizeof(kTxtFlags) - 1;
    end_record(len, p);

    p = put_record(p, host, RecordType::Aaaa, RecordClass::InFlush, kTtlUnique);
    p = put16(p, 16);
    std::memcpy(p, ll.data(), ll.size());
    p += ll.size();

    // NSEC for the host: only AAAA exists, so resolvers stop asking for an A record
    static constexpr uint8_t host_types[6] = {0x00, 0x04, 0x00, 0x00, 0x00, 0x08};
    p = put_record(p, host, RecordType::Nsec, RecordClass::InFlush, kTtlUnique);
    len = p;
    p += 2;
    p = put_name(p, host);
    std::memcpy(p, host_types, sizeof(host_types));
    p += sizeof(host_types);
    end_record(len, p);

    // NSEC for the instance: SRV and TXT exist
    static constexpr uint8_t inst_types[7] = {0x00, 0x05, 0x00, 0x00, 0x80, 0x00, 0x40};
    p = put_record(p, inst, RecordType::Nsec, RecordClass::InFlush, kTtlUnique);
    len = p;
    p += 2;
    p = put_name(p, inst);
    std::memcpy(p, inst_types, sizeof(inst_types));
    p += sizeof(inst_types);
    end_record(len, p);

    return static_cast<size_t>(p - d);
}

// UDP checksum over the IPv6 pseudo-header and the UDP segment (RFC 8200 section 8.1).
uint16_t udp6_checksum(const Ipv6 &src, const Ipv6 &dst, const uint8_t *udp, size_t len)
{
    uint32_t sum = 0;
    for (size_t i = 0; i < 16; i += 2) {
        sum += static_cast<uint32_t>(src[i] << 8 | src[i + 1]);
        sum += static_cast<uint32_t>(dst[i] << 8 | dst[i + 1]);
    }
    sum += static_cast<uint32_t>(len);
    sum += kIpProtoUdp;
    for (size_t i = 0; i + 1 < len; i += 2) {
        sum += static_cast<uint32_t>(udp[i] << 8 | udp[i + 1]);
    }
    if (len & 1) {
        sum += static_cast<uint32_t>(udp[len - 1] << 8);
    }
    while (sum >> 16) {
        sum = (sum & 0xffff) + (sum >> 16);
    }
    const auto ck = static_cast<uint16_t>(~sum);
    return ck ? ck : 0xffff;
}

}  // namespace

QueryVerdict classify_query(const uint8_t *m, size_t len, const char *instance)
{
    // header: id, flags (bit 0x80 of byte 2 = response), questions, answers, ...
    if (len < 12 || (m[2] & 0x80)) {
        return QueryVerdict::NotOurs;           // never answer a response
    }
    const uint16_t questions = get16(&m[4]);
    const uint16_t known = get16(&m[6]);
    if (questions == 0) {
        return QueryVerdict::NotOurs;
    }

    bool ours = false;
    bool beyond_ptr = false;                    // a question only a fresh answer satisfies
    size_t p = 12;
    for (uint16_t i = 0; i < questions; i++) {
        const size_t name = p;
        size_t after = 0;
        if (!skip_name(m, len, p, after) || after + 4 > len || !name_ok(m, len, name)) {
            return QueryVerdict::Answer;        // cannot read it: answer as a precaution
        }
        const auto type = static_cast<RecordType>(get16(&m[after]));
        p = after + 4;
        if ((type == RecordType::Ptr || type == RecordType::Any) &&
            name_eq(m, len, name, nullptr, kService)) {
            ours = true;
        } else if (name_eq(m, len, name, instance, kService) ||
                   name_eq(m, len, name, instance, "local")) {
            ours = true;
            beyond_ptr = true;
        }
    }
    if (!ours) {
        return QueryVerdict::NotOurs;
    }
    if (beyond_ptr || known == 0) {
        return QueryVerdict::Answer;
    }

    // Known answers: our PTR counts while it has at least half our TTL (RFC 6762 7.1).
    for (uint16_t i = 0; i < known; i++) {
        const size_t name = p;
        size_t after = 0;
        if (!skip_name(m, len, p, after) || after + 10 > len) {
            return QueryVerdict::Answer;
        }
        const auto type = static_cast<RecordType>(get16(&m[after]));
        const uint32_t ttl = get32(&m[after + 4]);
        const size_t rdata = after + 10;
        const size_t rdlen = get16(&m[after + 8]);
        if (rdata + rdlen > len) {
            return QueryVerdict::Answer;
        }
        p = rdata + rdlen;
        if (type == RecordType::Ptr && 2 * static_cast<uint64_t>(ttl) >= kPtrTtl &&
            name_eq(m, len, name, nullptr, kService) &&
            name_eq(m, len, rdata, instance, kService)) {
            return QueryVerdict::AllKnown;
        }
    }
    return QueryVerdict::Answer;
}

size_t build_reply(uint8_t *out, size_t cap, const Ipv6 &ll, const char *instance,
                   uint16_t port)
{
    uint8_t dns[512];
    const size_t dlen = build_dns(dns, ll, instance, port);
    const size_t udp_len = 8 + dlen;
    if (cap < 40 + udp_len) {
        return 0;
    }
    uint8_t *p = out;
    *p++ = 0x60;                                // IPv6, no traffic class, no flow label
    *p++ = 0x00;
    *p++ = 0x00;
    *p++ = 0x00;
    p = put16(p, static_cast<uint16_t>(udp_len));
    *p++ = kIpProtoUdp;
    *p++ = 255;                                 // hop limit required by mDNS
    std::memcpy(p, ll.data(), 16);
    p += 16;
    std::memcpy(p, kMdnsGroup.data(), 16);
    p += 16;
    uint8_t *udp = p;
    p = put16(p, kMdnsPort);
    p = put16(p, kMdnsPort);
    p = put16(p, static_cast<uint16_t>(udp_len));
    p = put16(p, 0);                            // checksum, filled in below
    std::memcpy(p, dns, dlen);
    put16(&udp[6], udp6_checksum(ll, kMdnsGroup, udp, udp_len));
    return 40 + udp_len;
}

}  // namespace c5::mdns
