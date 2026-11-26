/*
 * AWDL frames: reading action frames, building Master Indication Frames (MIF) and the
 * header of IPv6 data frames. No ESP-IDF.
 *
 * Timing: 1 TU = 1024 us, one availability window (AW) = 16 TU, one AW cycle = 64 AW
 * = 2^20 us. The cycle is split into 16 slots of 4 AW; a peer's channel sequence says
 * which channel it listens on in each slot.
 */
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace c5::awdl {

constexpr uint32_t kTuUs = 1024;
constexpr uint32_t kAwUs = 16 * kTuUs;
constexpr uint32_t kAwcUs = 64 * kAwUs;         // 1,048,576 us = 2^20
constexpr uint32_t kSlotUs = 4 * kAwUs;
constexpr int kSlots = 16;
constexpr size_t kMifMax = 512;
constexpr size_t kDataHdrLen = 40;              // 802.11 (24), LLC/SNAP (8), AWDL (8)
constexpr size_t kDataSeqOffset = 34;           // AWDL sequence number (LE) in that header
constexpr uint16_t kAirdropPort = 8770;
constexpr size_t kInstanceLen = 12;             // service instance name: 12 characters

using Mac = std::array<uint8_t, 6>;
using ChannelSeq = std::array<uint8_t, kSlots>; // channel per slot, 0 = idle

extern const Mac kBssid;

// Fields read from one AWDL action frame. Absent fields stay zero.
struct Action {
    Mac src{};
    uint8_t subtype = 0;                        // 0 = PSF, 3 = MIF, as sent
    bool has_sync = false;
    Mac sync_master{};
    uint16_t aw_seq = 0;
    uint16_t tx_counter = 0;                    // TU to the end of the sender's slot
    uint8_t master_channel = 0;
    bool has_election = false;
    Mac elect_master{};
    uint32_t elect_counter = 0;
    uint32_t elect_metric = 0;
    bool has_chanseq = false;
    ChannelSeq chanseq{};
    uint8_t version = 0;
    uint8_t devclass = 0;
    std::array<char, 32> name{};                // printable characters of the ARPA TLV
    bool airdrop = false;                       // announces _airdrop._tcp

    // for diagnosis: which TLV types (below 32) the frame carries
    uint32_t tlv_types = 0;
    std::array<uint8_t, 31> sync{};             // sync parameters TLV, first bytes
    uint8_t sync_len = 0;
};

// Read an AWDL action frame (802.11 header included, an FCS may follow). False if it is
// not one. A TLV whose length runs past the end stops reading; the fields read before it
// are kept.
bool parse_action(const uint8_t *frame, size_t len, Action &out);

struct MifParams {
    Mac src{};                                  // our AWDL MAC
    Mac master{};                               // elected master (never ourselves)
    const char *instance = nullptr;             // exactly kInstanceLen characters
    uint8_t channel = 0;                        // our channel in the next AW, e.g. 44
    const ChannelSeq *seq = nullptr;            // our channel per slot; null: channel in all
    uint8_t master_channel = 0;                 // echoed from the master's sync TLV
    uint32_t master_metric = 0;
    uint32_t master_counter = 0;
    uint8_t version = 0;
    uint32_t tsf_us = 0;                        // our clock when the frame goes out
    uint16_t cur_aw_seq = 0;
    uint16_t remaining_tu = 0;
    uint16_t tx_counter_tu = 0;                 // TU to the end of the current slot (4 AW)
};

// Operating class of an AWDL channel (6, 44 or 149, Apple's social channels); false for
// any other channel.
bool channel_opclass(uint8_t channel, uint8_t &opclass);

// Build a MIF into buf (at least kMifMax bytes); returns its length.
size_t build_mif(uint8_t *buf, const MifParams &m);

// Header of an AWDL data frame carrying IPv6; the packet follows directly.
void build_data_hdr(uint8_t *buf, const Mac &dst, const Mac &src, uint16_t seq);

// Offset of the IPv6 packet in a received AWDL data frame (plain or QoS data, with or
// without HT control), or 0 if the frame carries no IPv6 packet.
size_t data_ip6_offset(const uint8_t *frame, size_t len);

}  // namespace c5::awdl
