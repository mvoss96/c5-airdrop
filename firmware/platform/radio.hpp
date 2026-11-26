/*
 * The Wi-Fi radio for AWDL: an unconnected STA whose MAC is our AWDL address (the chip
 * then ACKs frames sent to us, lessons.md), in promiscuous mode on one channel.
 *
 * Received AWDL action frames and mDNS queries go into a ring buffer for the radio task.
 * Data frames addressed to us carry TCP and go straight to lwIP (netif::input) from the
 * Wi-Fi task, with one copy, as the regular Wi-Fi driver does.
 */
#pragma once
#include <cstddef>
#include <cstdint>

#include "awdl_frame.hpp"

namespace c5::radio {

using awdl::Mac;

enum class RxKind : uint8_t {
    Action = 0,                 // AWDL action frame
    Mdns = 1,                   // multicast data frame with an mDNS packet
};

// A received frame in the ring buffer; the frame bytes follow this header.
struct RxFrame {
    uint32_t rx_ts;             // radio RX timestamp, microseconds
    int64_t local_us;           // esp_timer when the callback ran
    int8_t rssi;
    RxKind kind;
    uint16_t len;
};

struct Stats {
    uint32_t action;            // action frames queued
    uint32_t dropped;           // frames lost: ring buffer full
    uint32_t data;              // AWDL data frames seen
    uint32_t to_us;             // data frames addressed to us, passed to lwIP
    uint32_t mdns;              // mDNS frames queued
    uint32_t tx_ok;             // frames sent and acknowledged (or multicast-free sent)
    uint32_t tx_fail;           // frames the driver gave up on
    uint32_t tx_refused;        // frames esp_wifi_80211_tx() did not accept
};

// Transmit rate per kind of frame (lessons.md).
enum class Rate : uint8_t {
    Mif,                        // 6 Mbit/s, so peers with a weak signal still decode it
    Data,                       // HT20 MCS 4: less airtime for TCP
};

constexpr size_t kRingBytes = 8192;
constexpr size_t kMaxFrame = 1600;

// A random, locally administered unicast address from the hardware random generator.
// Call before start(): the address can only be set while the radio is off.
Mac random_address();

// Start the radio with our address and listen on channel. country (two letters) sets the
// regulatory domain; it must allow the channel. False on failure, which is logged.
bool start(const Mac &mac, const char *country, uint8_t channel);

// A new random locally administered address, once the radio runs.
Mac new_address();

// Take a new AWDL address: the radio stops for a moment and starts again on the same
// channel. Call from the radio task while no connection is open.
bool change_address(const Mac &mac);

// Change the regulatory domain (two letters).
bool set_country(const char *country);

// Listen and send on another channel.
bool set_channel(uint8_t channel);
// Switch to a channel of our sequence for the current slot (channel hopping); unlike
// set_channel it logs nothing. Call from the radio task only.
bool hop(uint8_t channel);

// The next received frame, waiting up to wait_ms; nullptr if none. data points to its
// bytes. Give it back with release() before the next receive().
const RxFrame *receive(uint32_t wait_ms, const uint8_t *&data);
void release(const RxFrame *frame);

// Transmit one raw 802.11 frame. Call from the radio task only. False if the driver did
// not take it (e.g. ESP_ERR_NO_MEM while earlier frames still wait for their ACK).
bool send(const uint8_t *frame, size_t len, Rate rate);
// The TX result of one of our data frames, oldest first: its AWDL sequence number and
// whether it was acknowledged. False if there is none. Call from the radio task only.
bool next_result(uint16_t &seq, bool &ok);

Stats stats();
// Log how many frames went out at each PHY rate since the last call.
void log_rates();

}  // namespace c5::radio
