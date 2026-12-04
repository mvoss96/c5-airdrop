/*
 * Messages between the radio task and the connection task (docs/plan.md, structure 4).
 * Each kind holds only its latest value: a newer one replaces an unread older one.
 */
#pragma once
#include <atomic>
#include <cstdint>

#include "link_msg.hpp"

namespace c5::messages {

// Create the mailboxes; call before either task starts.
void init();

// Connection task to radio task: transmit (MIFs, data, mDNS answers) only while true.
void set_ready(bool ready);
bool ready();


// Connection task to radio task: the channel to use (awdl::channel_opclass knows it).
void set_channel(uint8_t channel);
uint8_t channel();

// Connection task to radio task: when the LED lights, and its setting: GPIO and polarity
// (link_types.hpp; kNoLedPin: none).
void set_led(link::LedMode mode);
link::LedMode led();
void set_led_pin(uint8_t pin);
uint8_t led_pin();

// Connection task to radio task: send the receiver list and radio state again, e.g. to a
// new session.
void request_snapshot();
bool take_snapshot_request();

// Connection task to radio task: a search starts. new_address: no connection is open,
// so the radio task may take a new AWDL address before it sends the BLE wake.
void request_wake(bool new_address);
bool take_wake_request(bool &new_address);
// Radio task to connection task: the last wake request is done (a new address is set).
void wake_done();
bool is_wake_done();

// Radio task to connection task.
void post(const link::Receivers &r);
void post(const link::RadioState &s);
bool take(link::Receivers &r);
bool take(link::RadioState &s);

// Counters the radio task keeps for the statistics.
struct Counters {
    std::atomic<uint32_t> mifs{0};
    std::atomic<uint32_t> mdns_replies{0};
};
Counters &counters();

}  // namespace c5::messages
