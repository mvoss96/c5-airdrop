/*
 * AWDL frames; see awdl_frame.hpp.
 *
 * The MIF layout, the leaf-election values and the service-response TLVs follow
 * ESP32Drop (ISC licence), which verified them against iPhone and Mac; docs/lessons.md
 * lists what differs and why.
 */
#include "awdl_frame.hpp"

#include <cstring>

namespace c5::awdl {

const Mac kBssid = {0x00, 0x25, 0x00, 0xff, 0x94, 0x73};

namespace {

constexpr uint8_t kAppleVendor[4] = {0x7f, 0x00, 0x17, 0xf2};

enum class Tlv : uint8_t {
    SsthRequest = 0,
    ServiceResponse = 2,
    SyncParams = 4,
    Election = 5,
    ServiceParams = 6,
    HtCaps = 7,
    DataPathState = 12,
    Arpa = 16,
    Ieee80211Container = 17,
    ChanSeq = 18,
    Version = 21,
    ElectionV2 = 24,
};

// Names in service responses use AWDL's fixed dictionary instead of text.
enum class Dict : uint8_t {
    Root = 0x00,
    AirdropTcpLocal = 0x07,                     // _airdrop._tcp.local
    Local = 0x0c,                               // local
};

enum class DnsType : uint8_t { Ptr = 0x0c, Txt = 0x10, Srv = 0x21 };

// Channel sequence encodings: where an entry keeps its channel number.
enum class SeqEncoding : uint8_t { ChannelSecond = 1, ChannelFirst = 3 };

constexpr uint32_t kLeafMetric = 60;            // weak, so we never become master
// Apple peers announced distances up to 3; with 1 and correct AW numbers they took us as
// their sync source (lessons.md).
constexpr uint8_t kLeafDistance = 4;

uint16_t get16le(const uint8_t *d)
{
    return static_cast<uint16_t>(d[0] | (d[1] << 8));
}

uint32_t get32le(const uint8_t *d)
{
    return static_cast<uint32_t>(d[0]) | (static_cast<uint32_t>(d[1]) << 8) |
           (static_cast<uint32_t>(d[2]) << 16) | (static_cast<uint32_t>(d[3]) << 24);
}

void copy_mac(Mac &dst, const uint8_t *src)
{
    std::memcpy(dst.data(), src, dst.size());
}

}  // namespace

bool parse_action(const uint8_t *f, size_t len, Action &o)
{
    o = Action{};
    if (len < 40 || f[0] != 0xd0 || std::memcmp(&f[24], kAppleVendor, 4) != 0) {
        return false;
    }
    copy_mac(o.src, &f[10]);
    o.subtype = f[30];

    size_t pos = 40;
    while (pos + 3 <= len) {
        const auto type = static_cast<Tlv>(f[pos]);
        const size_t tlen = get16le(&f[pos + 1]);
        const uint8_t *v = &f[pos + 3];
        if (pos + 3 + tlen > len) {
            break;
        }
        if (f[pos] < 32) {
            o.tlv_types |= 1u << f[pos];
        }
        switch (type) {
        case Tlv::SyncParams:
            o.sync_len = static_cast<uint8_t>(tlen < o.sync.size() ? tlen : o.sync.size());
            std::memcpy(o.sync.data(), v, o.sync_len);
            // tx counter at [1..2], master channel at [3], master address at [21..26],
            // AW sequence number at [29..30]
            if (tlen >= 31) {
                o.has_sync = true;
                o.tx_counter = get16le(&v[1]);
                o.master_channel = v[3];
                copy_mac(o.sync_master, &v[21]);
                o.aw_seq = get16le(&v[29]);
            }
            break;
        case Tlv::ElectionV2:
            if (tlen >= 24) {
                o.has_election = true;
                copy_mac(o.elect_master, &v[0]);
                o.elect_counter = get32le(&v[12]);
                o.elect_metric = get32le(&v[20]);
            }
            break;
        case Tlv::ChanSeq: {
            // 6 header bytes, then 16 two-byte entries; other encodings are skipped
            const auto enc = static_cast<SeqEncoding>(v[1]);
            if (tlen >= 6 + 2 * kSlots &&
                (enc == SeqEncoding::ChannelSecond || enc == SeqEncoding::ChannelFirst)) {
                o.has_chanseq = true;
                for (int i = 0; i < kSlots; i++) {
                    const uint8_t *e = &v[6 + 2 * i];
                    o.chanseq[i] = enc == SeqEncoding::ChannelSecond ? e[1] : e[0];
                }
            }
            break;
        }
        case Tlv::ServiceResponse:
            // name length (2), then the name; _airdrop._tcp.local announced as PTR
            if (tlen >= 5 && v[2] == 0xc0 &&
                v[3] == static_cast<uint8_t>(Dict::AirdropTcpLocal) &&
                v[4] == static_cast<uint8_t>(DnsType::Ptr)) {
                o.airdrop = true;
            }
            break;
        case Tlv::Arpa: {
            size_t n = 0;
            for (size_t i = 0; i < tlen && n + 1 < o.name.size(); i++) {
                if (v[i] >= 0x20 && v[i] < 0x7f) {
                    o.name[n++] = static_cast<char>(v[i]);
                }
            }
            o.name[n] = '\0';
            break;
        }
        case Tlv::Version:
            if (tlen >= 2) {
                o.version = v[0];
                o.devclass = v[1];
            }
            break;
        default:
            break;
        }
        pos += 3 + tlen;
    }
    return true;
}

namespace {

class Writer {
public:
    explicit Writer(uint8_t *b) : b_(b) {}

    size_t size() const { return p_; }
    void u8(uint8_t v) { b_[p_++] = v; }
    void u16le(uint16_t v)
    {
        u8(static_cast<uint8_t>(v));
        u8(static_cast<uint8_t>(v >> 8));
    }
    void u16be(uint16_t v)
    {
        u8(static_cast<uint8_t>(v >> 8));
        u8(static_cast<uint8_t>(v));
    }
    void u32le(uint32_t v)
    {
        u16le(static_cast<uint16_t>(v));
        u16le(static_cast<uint16_t>(v >> 16));
    }
    void bytes(const void *d, size_t n)
    {
        std::memcpy(&b_[p_], d, n);
        p_ += n;
    }
    void mac(const Mac &m) { bytes(m.data(), m.size()); }
    void zeros(size_t n)
    {
        std::memset(&b_[p_], 0, n);
        p_ += n;
    }

    // Start a TLV; returns the position of its length field for tlv_end.
    size_t tlv_begin(Tlv type)
    {
        u8(static_cast<uint8_t>(type));
        const size_t at = p_;
        u16le(0);
        return at;
    }
    void tlv_end(size_t at)
    {
        const auto len = static_cast<uint16_t>(p_ - at - 2);
        b_[at] = static_cast<uint8_t>(len);
        b_[at + 1] = static_cast<uint8_t>(len >> 8);
    }

    // Instance name as a length-prefixed label followed by a dictionary name.
    void instance(const char *name, Dict dict)
    {
        u8(kInstanceLen);
        bytes(name, kInstanceLen);
        u8(0xc0);
        u8(static_cast<uint8_t>(dict));
    }

    // Channel sequence: count 16 (0x0f), encoding 3, duplicate count, step, fill, then
    // our channel and its operating class in each slot.
    void chanseq(const ChannelSeq &seq)
    {
        static constexpr uint8_t head[6] = {0x0f, 0x03, 0x00, 0x03, 0xff, 0xff};
        bytes(head, sizeof(head));
        for (int i = 0; i < kSlots; i++) {
            uint8_t opclass = 0;
            channel_opclass(seq[i], opclass);
            u8(seq[i]);
            u8(opclass);
        }
    }

private:
    uint8_t *b_;
    size_t p_ = 0;
};

}  // namespace

size_t build_mif(uint8_t *buf, const MifParams &m)
{
    static constexpr Mac broadcast = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    Writer w(buf);
    size_t t;
    ChannelSeq seq;
    if (m.seq) {
        seq = *m.seq;
    } else {
        seq.fill(m.channel);
    }

    // 802.11 action frame header
    w.u8(0xd0);
    w.u8(0x00);
    w.u16le(0);                                 // duration
    w.mac(broadcast);
    w.mac(m.src);
    w.mac(kBssid);
    w.u16le(0);                                 // sequence control, set by the driver

    // AWDL fixed header: type 8, version 1.0, subtype MIF, then the TX times
    w.bytes(kAppleVendor, sizeof(kAppleVendor));
    w.u8(0x08);
    w.u8(0x10);
    w.u8(0x03);
    w.u8(0x00);
    w.u32le(m.tsf_us);                          // phy_tx
    w.u32le(m.tsf_us);                          // target_tx

    t = w.tlv_begin(Tlv::SyncParams);
    w.u8(m.channel);                            // next AW channel
    w.u16le(m.tx_counter_tu);                   // tx down counter, as Apple fills it
    w.u8(m.master_channel);
    w.u8(0);                                    // guard time
    w.u16le(16);                                // AW period, TU
    w.u16le(110);                               // action frame period, TU
    w.u16le(0x1800);                            // flags
    w.u16le(16);                                // AW extension length
    w.u16le(16);                                // AW common length
    w.u16le(m.remaining_tu);
    w.u8(3);                                    // min/max extension counts
    w.u8(3);
    w.u8(3);
    w.u8(3);
    w.mac(m.master);
    w.u8(4);                                    // presence mode
    w.u8(0);
    w.u16le(m.cur_aw_seq);
    w.u16le(0);                                 // AP alignment
    w.chanseq(seq);
    w.u16le(0);
    w.tlv_end(t);

    // election v1: a leaf further from the master than any Apple peer, so that none takes
    // us as its sync source (lessons.md)
    t = w.tlv_begin(Tlv::Election);
    w.zeros(3);
    w.u8(kLeafDistance);                        // distance to top
    w.u8(0);
    w.mac(m.master);
    w.u32le(m.master_metric);
    w.u32le(kLeafMetric);
    w.u16le(0);
    w.tlv_end(t);

    t = w.tlv_begin(Tlv::ChanSeq);
    w.chanseq(seq);
    w.zeros(3);
    w.tlv_end(t);

    t = w.tlv_begin(Tlv::ElectionV2);
    w.mac(m.master);                            // master
    w.mac(m.master);                            // sync source
    w.u32le(m.master_counter);
    w.u32le(kLeafDistance);                     // distance to master
    w.u32le(m.master_metric);
    w.u32le(kLeafMetric);
    w.zeros(12);                                // unknown, reserved, own counter
    w.tlv_end(t);

    t = w.tlv_begin(Tlv::ServiceParams);
    w.zeros(9);
    w.tlv_end(t);

    // service responses announcing _airdrop._tcp
    t = w.tlv_begin(Tlv::ServiceResponse);      // PTR _airdrop._tcp.local -> instance
    w.u16le(3);                                 // name length
    w.u8(0xc0);
    w.u8(static_cast<uint8_t>(Dict::AirdropTcpLocal));
    w.u8(static_cast<uint8_t>(DnsType::Ptr));
    w.u16le(15);                                // data length
    w.u16le(0);
    w.instance(m.instance, Dict::Root);
    w.tlv_end(t);

    t = w.tlv_begin(Tlv::ServiceResponse);      // SRV instance -> instance.local:port
    w.u16le(16);
    w.instance(m.instance, Dict::AirdropTcpLocal);
    w.u8(static_cast<uint8_t>(DnsType::Srv));
    w.u16le(21);
    w.u16le(0);
    w.u16le(0);                                 // priority
    w.u16le(0);                                 // weight
    w.u16be(kAirdropPort);
    w.instance(m.instance, Dict::Local);
    w.tlv_end(t);

    static constexpr char txt[] = "flags=1019";
    t = w.tlv_begin(Tlv::ServiceResponse);      // TXT flags=1019
    w.u16le(16);
    w.instance(m.instance, Dict::AirdropTcpLocal);
    w.u8(static_cast<uint8_t>(DnsType::Txt));
    w.u16le(11);
    w.u16le(0);
    w.u8(sizeof(txt) - 1);
    w.bytes(txt, sizeof(txt) - 1);
    w.tlv_end(t);

    // HT capabilities 0x018c: SM power save off, TX/RX STBC, no 40 MHz. The C5 receives
    // only 20 MHz on 5 GHz, so a peer must not send wider (lessons.md).
    static constexpr uint8_t ht[8] = {0x00, 0x00, 0x8c, 0x01, 0x1b, 0xff, 0x00, 0x00};
    t = w.tlv_begin(Tlv::HtCaps);
    w.bytes(ht, sizeof(ht));
    w.tlv_end(t);

    t = w.tlv_begin(Tlv::Arpa);                 // host name instance.local
    w.u8(0x03);
    w.instance(m.instance, Dict::Local);
    w.tlv_end(t);

    const uint16_t social = m.channel == 6 ? 0x0001 : m.channel == 44 ? 0x0002 : 0x0004;
    t = w.tlv_begin(Tlv::DataPathState);
    {
        w.u16le(0x8f24);
        w.u8('X');                              // country code
        w.u8('0');
        w.u8(0x00);
        w.u16le(social);
        w.mac(m.src);
        w.u16le(0);
    }
    w.tlv_end(t);

    t = w.tlv_begin(Tlv::Version);
    w.u8(m.version);
    w.u8(0x01);                                 // device class: macOS
    w.tlv_end(t);

    return w.size();
}

void build_data_hdr(uint8_t *buf, const Mac &dst, const Mac &src, uint16_t seq)
{
    static constexpr uint8_t llc[8] = {0xaa, 0xaa, 0x03, 0x00, 0x17, 0xf2, 0x08, 0x00};
    Writer w(buf);
    w.u8(0x08);                                 // plain data frame, no DS bits
    w.u8(0x00);
    w.u16le(0);
    w.mac(dst);
    w.mac(src);
    w.mac(kBssid);
    w.u16le(0);
    w.bytes(llc, sizeof(llc));                  // LLC/SNAP, Apple OUI, protocol 0x0800
    w.u8(0x03);                                 // AWDL data header
    w.u8(0x04);
    w.u16le(seq);
    w.u16le(0);
    w.u16be(0x86dd);                            // ethertype IPv6
}

bool channel_opclass(uint8_t channel, uint8_t &opclass)
{
    switch (channel) {
    case 6:
        opclass = 81;                           // 2.4 GHz, 20 MHz
        return true;
    case 44:
        opclass = 115;                          // 5 GHz channels 36-48, 20 MHz
        return true;
    case 149:
        opclass = 124;                          // 5 GHz channels 149-161, 20 MHz
        return true;
    default:
        return false;
    }
}

size_t data_ip6_offset(const uint8_t *d, size_t len)
{
    static constexpr uint8_t llc[8] = {0xaa, 0xaa, 0x03, 0x00, 0x17, 0xf2, 0x08, 0x00};
    if (len < 24) {
        return 0;
    }
    size_t hdr = 24;
    if (d[0] & 0x80) {                          // QoS data: QoS control field
        hdr += 2;
        if (d[1] & 0x80) {                      // order bit: HT control field
            hdr += 4;
        }
    }
    const size_t off = hdr + 16;                // LLC/SNAP (8), AWDL data header (8)
    if (len < off + 40 || std::memcmp(&d[hdr], llc, sizeof(llc)) != 0 || (d[off] >> 4) != 6) {
        return 0;
    }
    return off;
}

}  // namespace c5::awdl
