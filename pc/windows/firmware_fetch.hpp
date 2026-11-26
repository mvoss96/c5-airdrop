// Firmware releases apart from the PC program: the GitHub release "firmware" holds
// firmware.tgz and firmware.txt (version, protocol major.minor, SHA-256), written by
// .github/workflows/firmware.yml.
#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace c5::pc::win {

// Where a downloaded package is kept (in data_dir()); it may not exist.
std::filesystem::path downloaded_firmware();

// If the release "firmware" has a version newer than have and exactly this program's
// protocol version, download its package to downloaded_firmware(), check its SHA-256 and
// return the path. nullopt if there is none, or on any failure (logged).
std::optional<std::filesystem::path> fetch_newer_firmware(
    const std::array<uint8_t, 3> &have, const std::function<void(const std::string &)> &log);

}  // namespace c5::pc::win
