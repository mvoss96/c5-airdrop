/*
 * mDNS for the AirDrop service: recognise queries about it and build the answer.
 *
 * A Mac resolves the service before /Ask and waits forever without an answer. The answer
 * is one fixed message with PTR, SRV, TXT, AAAA and two NSEC records, inside an IPv6/UDP
 * packet to ff02::fb. The caller sends it to the querier's MAC (lessons.md: the driver
 * refuses group-addressed data frames). Record layout follows ESP32Drop (ISC licence).
 */
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace c5::mdns {

using Ipv6 = std::array<uint8_t, 16>;

constexpr uint32_t kPtrTtl = 4500;              // TTL of our PTR record, in seconds

enum class QueryVerdict : uint8_t {
    Answer = 0,         // a question is about us and the asker does not hold our answer
    NotOurs = 1,        // no question is about us, or it is not a query at all
    AllKnown = 2,       // the asker already lists our answer with at least half our TTL
};

/*
 * Decide whether to answer a DNS message (RFC 6762). A question is about us when it asks
 * for _airdrop._tcp.local (PTR or ANY), or for <instance>._airdrop._tcp.local or
 * <instance>.local at any type. A query whose names cannot be read is answered: a wrong
 * answer costs airtime, a wrong silence makes the stick undiscoverable. Rules after
 * ESP32Drop's ad_dnssd.h (ISC licence).
 */
QueryVerdict classify_query(const uint8_t *dns, size_t len, const char *instance);

// Build the IPv6/UDP answer from our link-local address; returns its length, or 0 if
// cap is too small.
size_t build_reply(uint8_t *out, size_t cap, const Ipv6 &ll, const char *instance,
                   uint16_t port);

}  // namespace c5::mdns
