/*
 * The native USB port (USB Serial/JTAG) as the frame link to the PC program.
 *
 * Every frame goes into the driver's send buffer as one piece or not at all, so frames
 * from several tasks never interleave and a timeout never leaves half a frame behind.
 * ESP-IDF log output becomes Log frames while a session is active.
 */
#pragma once
#include <cstddef>
#include <cstdint>

#include "link_types.hpp"

namespace c5::usb {

// Install the driver and take over the log output.
void start();

// Bytes received from the PC so far, without waiting; 0 if none.
size_t read(uint8_t *buf, size_t cap);

// A file descriptor that select() reports readable when bytes from the PC are waiting,
// so one select() can wait for USB and sockets together. Read with read(), not with it.
int select_fd();

// Queue one whole frame, waiting at most timeout_ms for room. False on timeout.
bool send(const uint8_t *frame, size_t len, uint32_t timeout_ms);

// Forward log lines of level lowest and more severe while active is true.
void set_log(bool active, link::LogLevel lowest);

uint32_t timeouts();            // frames not sent because the PC did not take them

}  // namespace c5::usb
