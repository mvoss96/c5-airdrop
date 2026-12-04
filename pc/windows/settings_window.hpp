// The settings in the style of the Windows 11 settings: one card per setting, changes
// apply at once, and two pages behind them: the stick's (devices and LED) and the info page. Drawn by the program itself, since Win32
// has no cards or toggle switches. They are a page of the program's window (see
// send_window.hpp), or a window of their own for settingscheck.
#pragma once
#include <windows.h>

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "receiver.hpp"
#include "settings.hpp"

namespace c5::pc::win {

// One line of the stick's card: a device, or "no stick".
struct StickRow {
    enum class Dot { Off, Ok, Warn, Error } dot = Dot::Off;
    std::wstring title;                         // e.g. "Stick verbunden"
    std::wstring tag;                           // after the title, e.g. "in Benutzung"
    std::wstring line;                          // e.g. "COM4 · Firmware 0.5.0 · Land DE"
    std::wstring button;                        // e.g. "Aktualisieren"; empty: none
    enum class Action { None, Flash, Use, Identify } action = Action::None;
    std::string port;                           // the device the button acts on
    std::string serial;                         // its USB serial number (the chip's MAC)
    double progress = -1;                       // 0 to 1: a bar under the line
    bool operator==(const StickRow &) const = default;
};

// What the stick's page shows: one row is drawn as a plain card, several under a heading.
// The settings page shows only summary: the stick in use, an update or the flash, no button.
struct StickView {
    std::vector<StickRow> rows;
    StickRow summary;
    int led_pin = -1;                           // the connected stick's LED setting, -1: no stick
    bool operator==(const StickView &) const = default;
};

// The firmware update the program runs.
struct FlashStatus {
    enum class Phase { Idle, Writing, Restarting, Failed } phase = Phase::Idle;
    double fraction = 0;                        // while writing
    std::string port;                           // the device being written
};

// The card for these devices and update state. bundled: the version of the firmware the
// program brings (none: nothing to offer). chips: chip names found so far by USB serial
// number. identifying: the port whose chip is being read.
StickView stick_view(const std::vector<Device> &devices, const FlashStatus &flash,
                     const std::optional<std::array<uint8_t, 3>> &bundled,
                     const std::map<std::string, std::string> &chips,
                     const std::string &identifying);

// What the page reads and changes. All are called on the thread of the page's window.
struct SettingsHooks {
    std::function<Settings()> get;
    std::function<void(const Settings &)> set;          // save and apply
    std::function<bool()> autostart;
    std::function<void(bool)> set_autostart;
    std::function<StickView()> stick;
    std::function<void(const StickRow &)> stick_button; // a row's button was clicked
    std::function<void(uint8_t)> set_led_pin;           // store it on the connected stick
};

// What the page asks of the window holding it; called on that window's thread.
struct PageHost {
    std::function<void()> back;                 // leave the page: "Senden" in its path, or Esc
    std::function<void()> resized;              // the page's content changed its height
};

// The page in hwnd, one at a time. The window hands it its input and timer messages
// while it shows and draws it with settings_page_paint. Opening calls no hook.
void settings_page_open(HWND hwnd, const SettingsHooks &hooks, const PageHost &host);
void settings_page_close();
// Shown: start keeping the stick's card current, on the settings page; hidden: stop.
void settings_page_show(bool shown);
// The height of the window's client area; the page scrolls under its title if it needs more.
void settings_page_view(int height);
void settings_page_paint(HDC dc);
// Handle a message of the window while the page shows; false if the page takes none.
bool settings_page_message(UINT msg, WPARAM wp, LPARAM lp, LRESULT &result);

// The settings alone in a window of their own, as settingscheck shows them.
void open_settings_window(const SettingsHooks &hooks);

// "COM4, firmware 0.5.0, country DE, channel 44" from the core, as the page shows it:
// "COM4 · Firmware 0.5.0 · Land DE · Kanal 44" in German.
std::wstring detail_text(const std::string &detail);

}  // namespace c5::pc::win
