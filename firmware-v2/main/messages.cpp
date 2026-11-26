/*
 * Mailboxes between the tasks; see messages.hpp. Values go through FreeRTOS queues of
 * length 1 (overwritten when full); the two flags are atomics.
 */
#include "messages.hpp"

#include <atomic>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

namespace c5::messages {

namespace {

std::atomic<bool> s_ready{false};
std::atomic<bool> s_snapshot{false};
std::atomic<bool> s_wake{false}, s_wake_new{false}, s_wake_done{true};
std::atomic<uint8_t> s_channel{0};              // 0 until main sets the default
std::atomic<link::LedMode> s_led{link::LedMode::Traffic};
std::atomic<uint8_t> s_led_pin{link::kNoLedPin};
QueueHandle_t s_receivers;
QueueHandle_t s_state;
Counters s_counters;

}  // namespace

void init()
{
    s_receivers = xQueueCreate(1, sizeof(link::Receivers));
    s_state = xQueueCreate(1, sizeof(link::RadioState));
}

void set_ready(bool ready)
{
    s_ready.store(ready);
}

bool ready()
{
    return s_ready.load(std::memory_order_relaxed);
}

void set_channel(uint8_t channel)
{
    s_channel.store(channel);
}

uint8_t channel()
{
    return s_channel.load(std::memory_order_relaxed);
}

void set_led(link::LedMode mode)
{
    s_led.store(mode);
}

link::LedMode led()
{
    return s_led.load(std::memory_order_relaxed);
}

void set_led_pin(uint8_t pin)
{
    s_led_pin.store(pin);
}

uint8_t led_pin()
{
    return s_led_pin.load(std::memory_order_relaxed);
}

void request_wake(bool new_address)
{
    s_wake_done.store(false);
    s_wake_new.store(new_address);
    s_wake.store(true);
}

void wake_done()
{
    s_wake_done.store(true);
}

bool is_wake_done()
{
    return s_wake_done.load();
}

bool take_wake_request(bool &new_address)
{
    if (!s_wake.exchange(false)) {
        return false;
    }
    new_address = s_wake_new.load();
    return true;
}

void request_snapshot()
{
    s_snapshot.store(true);
}

bool take_snapshot_request()
{
    return s_snapshot.exchange(false);
}

void post(const link::Receivers &r)
{
    xQueueOverwrite(s_receivers, &r);
}

void post(const link::RadioState &s)
{
    xQueueOverwrite(s_state, &s);
}

bool take(link::Receivers &r)
{
    return xQueueReceive(s_receivers, &r, 0) == pdTRUE;
}

bool take(link::RadioState &s)
{
    return xQueueReceive(s_state, &s, 0) == pdTRUE;
}

Counters &counters()
{
    return s_counters;
}

}  // namespace c5::messages
