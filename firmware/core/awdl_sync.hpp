/*
 * AWDL peers and meshes: who is in range, when each mesh's cycle starts, and which peers
 * accept AirDrop. The caller passes in parsed frames and the time.
 *
 * Several Apple devices nearby may run separate meshes with separate clocks. Each mesh is
 * named by the sync master its members follow and gets its own phase estimate.
 */
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

#include "awdl_frame.hpp"

namespace c5::awdl {

constexpr size_t kMaxPeers = 8;
constexpr size_t kMaxMeshes = 3;
constexpr int64_t kPeerTimeoutUs = 3'000'000;   // a peer or mesh silent this long is gone

// Histogram of where the AW cycle can start, in the radio's RX timestamp base.
struct Gauge {
    std::array<uint16_t, 1024> bins{};          // one bin per TU of the cycle
    uint32_t samples = 0;

    void add(uint32_t rx_ts, uint16_t aw_seq);
    // Cycle start (0 .. 2^20-1) in the RX timebase; false until enough samples agree.
    // Computed in add(): the scheduler asks for it far more often than samples arrive.
    bool phase(uint32_t &phase_us) const
    {
        phase_us = phase_us_;
        return locked_;
    }

private:
    bool compute(uint32_t &phase_us) const;

    bool locked_ = false;
    uint32_t phase_us_ = 0;
};

struct Peer {
    bool used = false;
    Mac addr{};
    std::array<char, 32> name{};
    ChannelSeq chanseq{};
    uint16_t mask = 0;                          // slots in which it is on our channel there
    uint8_t version = 0;
    uint8_t devclass = 0;
    int8_t rssi = 0;
    int64_t last_us = 0;                        // last frame from this peer
    Mac sync_master{};                          // the master it follows, i.e. its mesh
    int64_t airdrop_us = 0;                     // last _airdrop._tcp announcement
    bool airdrop_on = false;                    // announced within kPeerTimeoutUs
    // for diagnosis, from the last frame (see Action)
    uint32_t tlv_types = 0;                // union over all frames heard
    std::array<uint8_t, 31> sync{};
    uint8_t sync_len = 0;
    uint8_t subtypes = 0;                       // bit 0: PSF heard, bit 3: MIF heard
    // The peer's own timing, from its frames' AW number and tx counter: cycle start in the
    // RX timebase, the median of its last three frames (lessons.md).
    std::array<uint32_t, 3> own_phases{};
    uint8_t own_count = 0;                      // frames taken, counts up to 3
    uint8_t own_next = 0;
    uint32_t own_phase = 0;
    int64_t own_us = 0;                         // local time of the last frame taken
};

constexpr int64_t kOwnTimingUs = 1'500'000;     // own timing older than this is not used

// Cycle start (0 .. 2^20-1, RX timebase) told by one frame: received at rx_ts, announcing
// AW aw_seq, tx_counter TU before the end of its slot (4 AW).
uint32_t frame_phase(uint32_t rx_ts, uint16_t aw_seq, uint16_t tx_counter);
// The peer's own cycle start, if it is based on three frames and recent at now_us.
bool own_phase(const Peer &p, int64_t now_us, uint32_t &phase);

struct Mesh {
    bool used = false;
    Mac master{};
    Gauge gauge;
    uint16_t aw_base = 0;                       // last AW sequence announced here ...
    uint32_t aw_base_ts = 0;                    // ... and the RX time it arrived
    bool have_aw_base = false;
    uint32_t counter = 0;                       // the master's election values, echoed
    uint32_t metric = 0;
    uint8_t master_channel = 0;
    uint8_t version = 0;
    int64_t last_us = 0;                        // last frame naming this master
    // written by the scheduler (awdl_sched.cpp)
    int64_t last_mif = 0;
    bool open = false;                          // our channel's window is open right now
    bool synced = false;                        // phase known at the last scheduler tick
    uint32_t position = 0;                      // position in the AW cycle then
};

struct Receiver {
    Mac addr{};
    int8_t rssi = 0;
};

class State {
public:
    State(const Mac &mac, uint8_t channel, uint8_t opclass);

    // Take in one parsed action frame received at rx_ts (radio timestamp) and now_us
    // (local clock). True if the list of AirDrop receivers changed.
    bool on_action(const Action &a, uint32_t rx_ts, int64_t now_us, int8_t rssi);

    // End the AirDrop announcement of peers that stopped sending it. True if the list of
    // receivers changed. Call regularly.
    bool expire(int64_t now_us);

    const Peer *find_peer(const Mac &addr) const;
    Mesh *find_mesh(const Mac &master);

    // Peers that accept AirDrop now; returns how many were written to out.
    size_t receivers(Receiver *out, size_t max) const;

    const Mac &mac() const { return mac_; }
    const char *instance() const { return instance_.data(); }
    uint8_t channel() const { return channel_; }        // the home channel
    // Take a new own address (and instance name, its hex form).
    void set_mac(const Mac &mac);
    // Listen and send on another channel in every slot: the peers' slot masks are
    // computed anew.
    void set_channel(uint8_t channel, uint8_t opclass);
    // Our channel in each slot, as our MIFs announce it (channel hopping); set_channel
    // puts the home channel into every slot.
    void set_sequence(const ChannelSeq &seq);
    const ChannelSeq &sequence() const { return seq_; }
    // Our channel at a position (0 .. 2^20-1) in the AW cycle.
    uint8_t channel_at(uint32_t position) const { return seq_[(position / kSlotUs) % kSlots]; }
    uint8_t opclass() const { return opclass_; }
    uint32_t ts_off() const { return ts_off_; }     // local clock minus RX timestamp
    // The time of the last scheduler tick, local and in the RX timebase (sched_tick).
    void set_tick(int64_t now_us, uint32_t rx_now)
    {
        tick_us_ = now_us;
        tick_rx_ = rx_now;
    }
    int64_t tick_us() const { return tick_us_; }
    uint32_t tick_rx() const { return tick_rx_; }

    const std::array<Peer, kMaxPeers> &peers() const { return peers_; }
    std::array<Mesh, kMaxMeshes> &meshes() { return meshes_; }
    const std::array<Mesh, kMaxMeshes> &meshes() const { return meshes_; }
    // The channel the radio is on right now; 0 until set (then the home channel counts).
    void set_tuned(uint8_t channel) { tuned_ = channel; }
    uint8_t tuned() const { return tuned_ ? tuned_ : channel_; }

private:

    Peer &peer_for(const Mac &addr);
    Mesh *mesh_for(const Mac &master, int64_t now_us);

    Mac mac_;
    std::array<char, kInstanceLen + 1> instance_{};  // service instance name: MAC in hex
    uint8_t channel_;
    uint8_t opclass_;
    ChannelSeq seq_{};
    uint8_t tuned_ = 0;
    uint32_t ts_off_ = 0;
    int64_t tick_us_ = 0;
    uint32_t tick_rx_ = 0;
    std::array<Peer, kMaxPeers> peers_{};
    std::array<Mesh, kMaxMeshes> meshes_{};
};

}  // namespace c5::awdl
