/*
 * BLE wake for AirDrop receivers: one second of the Apple Continuity "AirDrop"
 * advertisement makes nearby Apple devices with AirDrop open start announcing themselves
 * on AWDL (lessons.md). Raw HCI over VHCI, no host stack.
 *
 * The controller runs only for that second; afterwards it is shut down and its RAM is
 * free again for the TCP buffers.
 */
#pragma once

namespace c5::ble {

// Create the helper task. Call once.
void start();

// Advertise for one second. A call while advertising is ignored.
void wake();

}  // namespace c5::ble
