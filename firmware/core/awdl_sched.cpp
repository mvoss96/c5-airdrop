/*
 * Transmit timing; see awdl_sched.hpp.
 */
#include "awdl_sched.hpp"

namespace c5::awdl {

namespace {

constexpr uint32_t kDefaultMasterMetric = 60;   // used until the master's value is known

void send_mif(State &s, Mesh &m, int64_t now_us, uint32_t rx_now, uint32_t position,
              MifSink &sink)
{
    static uint8_t buf[kMifMax];
    MifParams p;
    p.src = s.mac();
    p.master = m.master;
    p.instance = s.instance();
    p.channel = s.channel_at(position + kAwUs);    // the next AW's
    p.seq = &s.sequence();
    p.master_channel = m.master_channel;
    p.master_metric = m.metric ? m.metric : kDefaultMasterMetric;
    p.master_counter = m.counter;
    p.version = m.version;
    p.tsf_us = static_cast<uint32_t>(now_us);
    p.cur_aw_seq = current_aw_seq(m.aw_base, m.aw_base_ts, rx_now, position);
    p.remaining_tu = static_cast<uint16_t>((kAwUs - position % kAwUs) / kTuUs);
    p.tx_counter_tu = static_cast<uint16_t>((kSlotUs - position % kSlotUs) / kTuUs);
    sink.send_mif(buf, build_mif(buf, p));
}

}  // namespace

uint16_t current_aw_seq(uint16_t aw_base, uint32_t aw_base_ts, uint32_t rx_now,
                        uint32_t position)
{
    const uint32_t counted = aw_base + (rx_now - aw_base_ts) / kAwUs;
    // The cycle starts at an AW whose number is a multiple of 64 (awdl_sync.cpp, Gauge).
    int diff = static_cast<int>((position / kAwUs - counted) & 63);
    if (diff >= 32) {
        diff -= 64;
    }
    return static_cast<uint16_t>(counted + diff);
}

bool window_open(uint16_t mask, uint32_t position, uint32_t guard_us)
{
    const uint32_t s = position / kSlotUs;
    if (s >= kSlots || !(mask & (1u << s))) {
        return false;
    }
    const uint32_t into = position - s * kSlotUs;
    const bool prev = mask & (1u << ((s + kSlots - 1) % kSlots));
    const bool next = mask & (1u << ((s + 1) % kSlots));
    if (!prev && into < kWinLeadUs) {
        return false;
    }
    if (!next && into >= kSlotUs - guard_us) {
        return false;
    }
    return true;
}

uint32_t guard_for(uint8_t channel)
{
    return channel <= 14 ? kWinGuard24Us : kWinGuardUs;
}

uint16_t mesh_mask(const State &s, const Mesh &m, int64_t now_us)
{
    uint16_t mask = 0;
    for (const auto &p : s.peers()) {
        if (p.used && now_us - p.last_us < kPeerTimeoutUs && p.sync_master == m.master) {
            mask = static_cast<uint16_t>(mask | p.mask);
        }
    }
    return mask;
}

void sched_tick(State &s, int64_t now_us, MifSink &sink)
{
    const uint32_t rx_now = static_cast<uint32_t>(now_us) - s.ts_off();
    s.set_tick(now_us, rx_now);
    for (auto &m : s.meshes()) {
        uint32_t phase;
        m.open = false;
        m.synced = false;
        if (!m.used || now_us - m.last_us > kPeerTimeoutUs || !m.have_aw_base ||
            !m.gauge.phase(phase)) {
            continue;
        }
        const uint32_t position = (rx_now - phase) & (kAwcUs - 1);
        m.synced = true;
        m.position = position;
        const uint16_t mask = mesh_mask(s, m, now_us);
        if (!mask || s.channel_at(position) != s.tuned() ||
            !window_open(mask, position, guard_for(s.channel_at(position)))) {
            continue;
        }
        m.open = true;
        if (now_us - m.last_mif >= kMifIntervalUs) {
            send_mif(s, m, now_us, rx_now, position, sink);
            m.last_mif = now_us;
        }
    }
}

bool may_send(State &s, const Mac &dst)
{
    const Peer *p = s.find_peer(dst);
    // Its own timing first: it holds when the peer changes masters or its mesh is not
    // locked or not among those we follow (lessons.md).
    uint32_t phase;
    if (p && p->mask && own_phase(*p, s.tick_us(), phase)) {
        const uint32_t pos = (s.tick_rx() - phase) & (kAwcUs - 1);
        return s.channel_at(pos) == s.tuned() &&
               window_open(p->mask, pos, guard_for(s.channel_at(pos)));
    }
    const Mesh *m = p ? s.find_mesh(p->sync_master) : nullptr;
    if (m && m->synced && s.channel_at(m->position) != s.tuned()) {
        return false;
    }
    if (m) {
        return m->open &&
               (!p->mask || window_open(p->mask, m->position, guard_for(s.channel_at(m->position))));
    }
    for (const auto &mesh : s.meshes()) {
        if (mesh.open) {
            return true;
        }
    }
    return false;
}

uint8_t hop_channel(const State &s, const Mac *peer)
{
    const Peer *p = peer ? s.find_peer(*peer) : nullptr;
    if (!p) {
        return s.channel();
    }
    uint32_t phase;
    if (own_phase(*p, s.tick_us(), phase)) {
        return s.channel_at((s.tick_rx() - phase) & (kAwcUs - 1));
    }
    for (const auto &m : s.meshes()) {
        if (m.synced && m.master == p->sync_master) {
            return s.channel_at(m.position);
        }
    }
    return s.channel();
}

}  // namespace c5::awdl
