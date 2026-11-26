// The user's settings: name shown on Apple devices, folder for received files, the stick
// to use when several are plugged in, whether being visible is paused, how files are
// received, and when the stick's LED lights.
// Stored as "key=value" lines (UTF-8) in settings.txt in the program's data folder.
#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

#include "link_types.hpp"

namespace c5::pc {

struct Settings {
    std::string name;                           // empty: the computer's name
    std::filesystem::path download_dir;         // empty: the user's Downloads folder
    // USB serial number (the chip's MAC) of the stick to use; empty: the first found
    std::string stick;
    bool paused = false;                        // invisible to Apple devices until resumed
    bool auto_accept = false;                   // accept every transfer without asking
    bool originals = false;                     // ask for HEIC photos and HEVC videos as they are
    link::LedMode led = link::LedMode::Traffic; // when the stick's LED lights
};

// The settings in file; defaults for anything missing or unreadable.
Settings load_settings(const std::filesystem::path &file);
// Write them; false if the file could not be written.
bool save_settings(const std::filesystem::path &file, const Settings &s);

// The name shown on Apple devices: the setting, or the computer's name.
std::string shown_name(const Settings &s);
// The computer's name as the user set it (Windows device name, Linux host name).
std::string computer_name();

// The country for the stick's radio rules and channel: the system's region as a two-letter
// code (Windows region setting, Linux locale); "DE" if it cannot be found.
std::string system_country();
// The AWDL channel to use in a country (6, 44 or 149).
uint8_t channel_for_country(std::string_view code);

}  // namespace c5::pc
