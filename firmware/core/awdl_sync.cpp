/*
 * AWDL peers, meshes and phase estimate; see awdl_sync.hpp.
 */
#include "awdl_sync.hpp"

#include <cstdio>

namespace c5::awdl {

/*
 * A frame announcing AW number k (aw_seq mod 64) was sent somewhere inside that AW, so the
 * cycle start lies in (h - AW, h] with h = rx_ts - k*AW (mod cycle). Every frame from
 * every peer votes for that interval; the bin with the most votes is the start.
 */
void Gauge::add(uint32_t rx_ts, uint16_t aw_seq)
{
    const uint32_t k = aw_seq % 64;
    const uint32_t h = (rx_ts - k * kAwUs) & (kAwcUs - 1);
    const uint32_t hb = h / kTuUs;
    for (uint32_t d = 0; d < 16; d++) {
        bins[(hb - d) & 1023]++;
    }
    samples++;
    // Halve the history now and then so a re-synced mesh can take over.
    if (samples % 128 == 0) {
        for (auto &b : bins) {
            b /= 2;
        }
    }
    locked_ = compute(phase_us_);
}

bool Gauge::compute(uint32_t &phase_us) const
{
    uint16_t best = 0;
    int best_i = 0;
    for (int i = 0; i < 1024; i++) {
        if (bins[i] > best) {
            best = bins[i];
            best_i = i;
        }
    }
    if (samples < 6 || best < 4) {
        return false;
    }
    // centre of the plateau of equal maximum bins around best_i
    int lo = 0, hi = 0;
    while (lo < 512 && bins[(best_i - lo - 1) & 1023] == best) {
        lo++;
    }
    while (hi < 512 && bins[(best_i + hi + 1) & 1023] == best) {
        hi++;
    }
    const int centre = (best_i + (hi - lo) / 2) & 1023;
    phase_us = static_cast<uint32_t>(centre) * kTuUs + kTuUs / 2;
    return true;
}

uint32_t frame_phase(uint32_t rx_ts, uint16_t aw_seq, uint16_t tx_counter)
{
    const uint32_t slot = (aw_seq % 64) / 4;
    return (rx_ts + tx_counter * kTuUs - (slot + 1) * kSlotUs) & (kAwcUs - 1);
}

bool own_phase(const Peer &p, int64_t now_us, uint32_t &phase)
{
    if (p.own_count < 3 || now_us - p.own_us > kOwnTimingUs) {
        return false;
    }
    phase = p.own_phase;
    return true;
}

namespace {

// Signed distance a - b around the cycle.
int32_t cycle_diff(uint32_t a, uint32_t b)
{
    int32_t d = static_cast<int32_t>((a - b) & (kAwcUs - 1));
    return d >= static_cast<int32_t>(kAwcUs / 2) ? d - static_cast<int32_t>(kAwcUs) : d;
}

void take_own_timing(Peer &p, const Action &a, uint32_t rx_ts, int64_t now_us)
{
    if (!a.has_sync || a.tx_counter == 0 || a.tx_counter > 64) {
        return;                                 // our sticks before 0.6.2 sent 0
    }
    const uint32_t ph = frame_phase(rx_ts, a.aw_seq, a.tx_counter);
    p.own_phases[p.own_next] = ph;
    p.own_next = static_cast<uint8_t>((p.own_next + 1) % 3);
    if (p.own_count < 3) {
        p.own_count++;
    }
    p.own_us = now_us;
    if (p.own_count < 3) {
        p.own_phase = ph;
        return;
    }
    // median of the three, measured from the newest
    int32_t d[3];
    for (int i = 0; i < 3; i++) {
        d[i] = cycle_diff(p.own_phases[i], ph);
    }
    const int32_t lo = d[0] < d[1] ? d[0] : d[1], hi = d[0] < d[1] ? d[1] : d[0];
    const int32_t mid = d[2] < lo ? lo : (d[2] > hi ? hi : d[2]);
    p.own_phase = (ph + static_cast<uint32_t>(mid)) & (kAwcUs - 1);
}

}  // namespace

// Slots in which seq is on the channel ours has there.
uint16_t slot_mask(const ChannelSeq &seq, const ChannelSeq &ours)
{
    uint16_t mask = 0;
    for (int i = 0; i < kSlots; i++) {
        if (ours[i] && seq[i] == ours[i]) {
            mask = static_cast<uint16_t>(mask | (1u << i));
        }
    }
    return mask;
}

void State::set_channel(uint8_t channel, uint8_t opclass)
{
    channel_ = channel;
    opclass_ = opclass;
    ChannelSeq seq;
    seq.fill(channel);
    set_sequence(seq);
}

void State::set_sequence(const ChannelSeq &seq)
{
    seq_ = seq;
    for (Peer &p : peers_) {
        p.mask = slot_mask(p.chanseq, seq_);
    }
}

State::State(const Mac &mac, uint8_t channel, uint8_t opclass)
    : channel_(channel), opclass_(opclass)
{
    seq_.fill(channel);
    set_mac(mac);
}

void State::set_mac(const Mac &mac)
{
    mac_ = mac;
    std::snprintf(instance_.data(), instance_.size(), "%02x%02x%02x%02x%02x%02x", mac[0],
                  mac[1], mac[2], mac[3], mac[4], mac[5]);
}

const Peer *State::find_peer(const Mac &addr) const
{
    for (const auto &p : peers_) {
        if (p.used && p.addr == addr) {
            return &p;
        }
    }
    return nullptr;
}

Mesh *State::find_mesh(const Mac &master)
{
    for (auto &m : meshes_) {
        if (m.used && m.master == master) {
            return &m;
        }
    }
    return nullptr;
}

// The entry for this address; a new peer takes a free entry, or the one heard from
// longest ago.
Peer &State::peer_for(const Mac &addr)
{
    for (auto &p : peers_) {
        if (p.used && p.addr == addr) {
            return p;
        }
    }
    Peer *slot = nullptr;
    for (auto &p : peers_) {
        if (!p.used) {
            slot = &p;
            break;
        }
        if (!slot || p.last_us < slot->last_us) {
            slot = &p;
        }
    }
    *slot = Peer{};
    slot->used = true;
    slot->addr = addr;
    return *slot;
}

// The mesh with this master; a new one takes a free or expired entry, or nullptr.
Mesh *State::mesh_for(const Mac &master, int64_t now_us)
{
    if (Mesh *m = find_mesh(master)) {
        return m;
    }
    for (auto &m : meshes_) {
        if (!m.used || now_us - m.last_us > kPeerTimeoutUs) {
            m = Mesh{};
            m.used = true;
            m.master = master;
            m.master_channel = 6;               // until the master's own frame says otherwise
            m.version = 0x93;
            return &m;
        }
    }
    return nullptr;
}

bool State::on_action(const Action &a, uint32_t rx_ts, int64_t now_us, int8_t rssi)
{
    bool changed = false;
    ts_off_ = static_cast<uint32_t>(now_us) - rx_ts;

    Peer &p = peer_for(a.src);
    p.tlv_types |= a.tlv_types;
    if (a.sync_len) {
        p.sync = a.sync;
        p.sync_len = a.sync_len;
    }
    if (a.subtype < 8) {
        p.subtypes = static_cast<uint8_t>(p.subtypes | (1u << a.subtype));
    }
    p.last_us = now_us;
    p.rssi = rssi;
    if (a.name[0]) {
        p.name = a.name;
    }
    if (a.version) {
        p.version = a.version;
        p.devclass = a.devclass;
    }
    if (a.has_chanseq) {
        p.chanseq = a.chanseq;
        p.mask = slot_mask(p.chanseq, seq_);
    }
    if (a.has_sync) {
        p.sync_master = a.sync_master;
    }
    take_own_timing(p, a, rx_ts, now_us);
    if (a.airdrop) {
        if (!p.airdrop_on) {
            p.airdrop_on = true;
            changed = true;
        }
        p.airdrop_us = now_us;
    }

    // Every frame with sync parameters times the mesh of the master it names.
    if (!a.has_sync || a.sync_master == mac_) {
        return changed;
    }
    Mesh *m = mesh_for(a.sync_master, now_us);
    if (!m) {
        return changed;
    }
    m->last_us = now_us;
    m->gauge.add(rx_ts, a.aw_seq);
    m->aw_base = a.aw_seq;
    m->aw_base_ts = rx_ts;
    m->have_aw_base = true;
    if (a.has_election && a.elect_master == m->master) {
        m->counter = a.elect_counter;
        m->metric = a.elect_metric;
    }
    if (a.src == m->master) {
        if (a.master_channel) {
            m->master_channel = a.master_channel;
        }
        if (a.version) {
            m->version = a.version;
        }
    }
    return changed;
}

bool State::expire(int64_t now_us)
{
    bool changed = false;
    for (auto &p : peers_) {
        if (p.airdrop_on && now_us - p.airdrop_us > kPeerTimeoutUs) {
            p.airdrop_on = false;
            changed = true;
        }
    }
    return changed;
}

size_t State::receivers(Receiver *out, size_t max) const
{
    size_t n = 0;
    for (const auto &p : peers_) {
        if (n < max && p.used && p.airdrop_on) {
            out[n].addr = p.addr;
            out[n].rssi = p.rssi;
            n++;
        }
    }
    return n;
}

}  // namespace c5::awdl
