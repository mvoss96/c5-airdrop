/*
 * Settings kept across restarts, in NVS.
 */
#pragma once
#include <cstdint>

namespace c5::store {

// Open NVS; erases it if its format changed. False on failure, which is logged.
bool init();

// The country last set by the PC program (two letters and a terminating zero); false
// if none was ever set.
bool country(char out[3]);

bool set_country(const char *cc);

// The LED's GPIO the PC program set, or link::kNoLedPin if none was ever set.
uint8_t led_pin();

bool set_led_pin(uint8_t pin);

}  // namespace c5::store
