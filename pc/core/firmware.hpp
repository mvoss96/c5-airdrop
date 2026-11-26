// The firmware package the program brings along (firmware-v2/tools/package.sh): bootloader,
// partition table and firmware with the offsets ESP-IDF wrote into flasher_args.json.
#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace c5::pc {

struct FirmwarePackage {
    std::array<uint8_t, 3> version{};           // from VERSION, e.g. {0, 5, 0}
    uint32_t flash_size = 0;                    // bytes, from flash_settings.flash_size
    struct Part {
        uint32_t offset = 0;
        std::string name;                       // e.g. "bootloader/bootloader.bin"
        std::vector<uint8_t> data;
    };
    std::vector<Part> parts;                    // ordered by offset
};

// Read a firmware.tgz; throws std::runtime_error if it is missing or malformed.
FirmwarePackage load_firmware(const std::filesystem::path &tgz);

// The package next to the program (firmware/firmware.tgz), or in the source tree when
// run from a build folder.
std::filesystem::path bundled_firmware();

std::string version_text(const std::array<uint8_t, 3> &v);

}  // namespace c5::pc
