/*
 * lwIP network interface for IPv6 over AWDL.
 *
 * AWDL peers do not answer neighbour solicitations, so lwIP's ND is bypassed: output maps
 * the destination address to a MAC itself, from addresses learned on receive or from the
 * EUI-64 form that Apple devices use for their link-local addresses (lessons.md).
 * Outgoing packets wait in a queue as references to lwIP's pbufs, not copies: lwIP keeps
 * unacknowledged TCP data anyway (lessons.md).
 */
#pragma once
#include <cstddef>
#include <cstdint>

#include "awdl_frame.hpp"

struct pbuf;

namespace c5::netif {

using awdl::Mac;

// esp_wifi_80211_tx() sends at most 1500 bytes; the AWDL data header takes 40.
constexpr size_t kMtu = 1460;

// Create the interface with link-local address fe80::EUI-64(mac); needs esp_netif_init.
void start(const Mac &mac);

// Take a new MAC and link-local address fe80::EUI-64(mac). Call from the task that sends
// (it reads the source address in build()), while no connection is open.
void set_address(const Mac &mac);

// Interface index, used as sin6_scope_id for link-local peer addresses.
uint8_t index();

// The AWDL MAC of the peer with IPv6 address ip (16 bytes): learned on receive, or from
// the EUI-64 form. False if unknown.
bool mac_for(const uint8_t *ip, Mac &mac);

// Pass one received IPv6 packet from the AWDL peer src to lwIP.
void input(const uint8_t *ip6, size_t len, const Mac &src);

// Queue a ready IPv6 packet for dst, bypassing lwIP (used for mDNS replies, whose
// multicast destination lwIP would drop).
void send_ip6(const Mac &dst, const uint8_t *ip6, size_t len);

// One IPv6 packet waiting to be sent.
struct Tx {
    int64_t queued_us = 0;
    Mac dst{};
    struct pbuf *p = nullptr;
};

// Take the next packet to transmit; false if the queue is empty.
bool next_tx(Tx &out);

// Write the AWDL data frame for t into buf (awdl::kDataHdrLen + kMtu bytes); returns its
// length. Call from the task that sends, which numbers the frames.
size_t build(const Tx &t, uint8_t *buf);

// Drop the packet's reference once the frame has gone to the driver.
void release(Tx &t);

uint32_t dropped();             // packets lwIP wanted to send but that were dropped
uint32_t rx_lost();             // received packets lost: no buffer, or lwIP queue full

}  // namespace c5::netif
