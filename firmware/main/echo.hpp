/*
 * TCP test services (echo, discard, source) for protocol tests; does nothing unless
 * CONFIG_C5_ECHO_SERVICE is set.
 */
#pragma once

namespace c5::echo {

void start();

}  // namespace c5::echo
