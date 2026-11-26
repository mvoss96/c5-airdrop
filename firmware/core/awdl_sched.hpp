/*
 * When to transmit: our channel's window in each mesh, MIFs into open windows, and
 * whether a data frame to a given peer may go out now.
 */
#pragma once
#include <cstddef>
#include <cstdint>

#include "awdl_sync.hpp"

namespace c5::awdl {

constexpr int64_t kMifIntervalUs = 40'000;      // Apple uses 110 TU; 40 ms gives 1-2 per slot
constexpr uint32_t kWinLeadUs = 1'000;          // no TX this long after a run of slots begins
constexpr uint32_t kWinGuardUs = 12'000;        // nor this long before it ends (5 GHz)
// On 2.4 GHz: with 12 ms a Mac on channel 6 took about 50 KB per visit, with 4 ms about
// 200 KB: it stays on while frames keep coming (lessons.md). Not measured on 5 GHz.
constexpr uint32_t kWinGuard24Us = 4'000;

// Is position (0 .. 2^20-1 in the cycle) inside a usable part of a slot set in mask? The
// lead and guard apply only at the edges of a run of slots.
bool window_open(uint16_t mask, uint32_t position, uint32_t guard_us = kWinGuardUs);
// The guard before the end of a run of slots on our channel.
uint32_t guard_for(uint8_t channel);

// The AW sequence number now: the one counted on from the last frame heard (aw_base,
// received at aw_base_ts), corrected to the AW that position (from the phase) lies in.
// Counting alone runs up to one AW behind: that frame came somewhere inside its AW.
uint16_t current_aw_seq(uint16_t aw_base, uint32_t aw_base_ts, uint32_t rx_now,
                        uint32_t position);

// Union of our-channel slots of the peers heard recently in mesh m.
uint16_t mesh_mask(const State &s, const Mesh &m, int64_t now_us);

// Receives the MIFs the scheduler wants sent.
class MifSink {
public:
    virtual void send_mif(const uint8_t *frame, size_t len) = 0;

protected:
    ~MifSink() = default;
};

// Update every mesh's window for now_us, and send a MIF into each open window whose last
// MIF is kMifIntervalUs old. Call often (every millisecond or so).
void sched_tick(State &s, int64_t now_us, MifSink &sink);

// May a data frame to dst go out now? Only while dst itself listens on the channel we are
// tuned to and have in this slot: its own slot mask, timed by its mesh. The mesh window
// alone is not enough (lessons.md). For a peer without a known mesh: while any window is
// open. Uses the last sched_tick.
bool may_send(State &s, const Mac &dst);

// The channel to be on now: ours in the current slot, timed by peer (its own timing, else
// its mesh) as of the last sched_tick. Other meshes run on other clocks (lessons.md). The
// home channel without a peer or its timing.
uint8_t hop_channel(const State &s, const Mac *peer);

}  // namespace c5::awdl
