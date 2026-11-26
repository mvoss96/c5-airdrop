/*
 * The connection task: speaks the USB protocol with the PC program (link::Session) and
 * carries its TCP connections over lwIP sockets. Priority 5, below the radio task.
 */
#pragma once

#include "awdl_frame.hpp"

namespace c5::connections {

// Start the task; mac is the AWDL address reported in the handshake.
void start(const awdl::Mac &mac);

}  // namespace c5::connections
