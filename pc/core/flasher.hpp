// Writing the firmware package through the C5's ROM loader over USB Serial/JTAG. The ROM
// loader answers whatever the flash holds: our firmware, other firmware or none
// (lessons.md, "recover a C5 without working firmware through the ROM loader"). The
// protocol follows esptool 5.3 without its stub flasher.
#pragma once
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>

#include "firmware.hpp"

namespace c5::pc {

class FlashError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// The device is not an ESP32-C5; it was restarted into its own firmware unchanged.
class WrongChip : public FlashError {
public:
    explicit WrongChip(const std::string &chip_name)
        : FlashError("the chip is an " + chip_name + ", not an ESP32-C5; nothing written"),
          chip(chip_name)
    {
    }
    std::string chip;                           // e.g. "ESP32-C3"
};

// Write each part of pkg at its offset and verify it; the rest of the flash, with the
// settings in NVS, stays. Restarts the chip into the new firmware at the end. progress
// gets the bytes sent so far and the total. Throws FlashError, or WrongChip for a chip
// other than an ESP32-C5.
void flash_firmware(const std::string &port, const FirmwarePackage &pkg,
                    const std::function<void(uint64_t done, uint64_t total)> &progress);

// The name of a chip by its ROM chip ID, which ESP-IDF also uses as esp_chip_model_t
// (e.g. 23: "ESP32-C5").
std::string chip_name(uint32_t id);

// The chip behind port, e.g. "ESP32-C3", from its ROM loader. The chip restarts into the
// ROM loader for this and then into its own firmware. Throws FlashError.
std::string identify_chip(const std::string &port);

}  // namespace c5::pc
