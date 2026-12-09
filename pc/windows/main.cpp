// C5 AirDrop for Windows: status icon, notifications to accept or decline, and the
// receiver running in the background (milestone P3).
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <winrt/base.h>

#include <Velopack.hpp>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <mutex>
#include <map>
#include <optional>
#include <string>
#include <thread>

#include "firmware.hpp"
#include "firmware_fetch.hpp"
#include "flasher.hpp"
#include "paths.hpp"
#include "receiver.hpp"
#include "resource.h"
#include "settings.hpp"
#include "send_window.hpp"
#include "settings_window.hpp"
#include "toast.hpp"
#include "ui.hpp"
#include "update.hpp"
#include "version.hpp"

using namespace c5::pc;
namespace fs = std::filesystem;

namespace {

// The app ID Velopack gives the Start menu shortcut it installs ("velopack." + package ID).
const wchar_t *kAppId = L"velopack.C5AirDrop";
const wchar_t *kName = L"C5 AirDrop";
const wchar_t *kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr UINT WM_TRAY = WM_APP + 1;            // messages from the status icon
constexpr UINT WM_STATUS = WM_APP + 2;          // the status text changed
constexpr UINT WM_PROGRESS = WM_APP + 3;        // show g_progress
constexpr UINT WM_RESULT = WM_APP + 4;          // show g_result
constexpr UINT WM_FILES = WM_APP + 5;           // lParam: files to send (vector<path>*)
constexpr UINT WM_OFFER = WM_APP + 6;           // offer the firmware update
constexpr UINT WM_FLASH = WM_APP + 7;           // the offer was taken: write the firmware
constexpr UINT WM_FIRMWARE = WM_APP + 8;        // lParam: a newer downloaded package
constexpr UINT WM_RESUME = WM_APP + 9;          // the send window asks to be visible again
constexpr UINT WM_CALL = WM_APP + 10;           // lParam: function<void()>* to run here (on_main)
const wchar_t *paused_status()
{
    return win::tr(L"paused, hidden from Apple devices");
}
const wchar_t *searching_status()
{
    return win::tr(L"Looking for the ESP32-C5 …");
}

void open_send(const std::vector<fs::path> &files, bool settings = false);
void set_paused(bool on);
enum MenuId : UINT { kSendFiles = 1, kOpenFolder, kPause, kSettings, kQuit };

HWND g_window;
HINSTANCE g_instance;
fs::path g_downloads;
std::mutex g_status_mu;
std::wstring g_status = searching_status();
bool g_present = false;
std::atomic<bool> g_paused{false};              // visibility paused; the setting, set by the window thread
std::atomic<bool> g_auto_accept{false};         // the setting, read by the receiver's threads
std::vector<Device> g_devices;                  // guarded by g_status_mu
win::FlashStatus g_flash;                       // guarded by g_status_mu

// Latest notification contents, handed from the receiver's threads to the window thread.
struct ProgressNote {
    std::wstring title, file;
    double fraction = 0;
    std::wstring status;
};
struct ResultNote {
    bool complete = false;
    std::wstring detail;
    std::vector<fs::path> items;                // what was received, in the receiving folder
};
std::mutex g_note_mu;
ProgressNote g_progress;
bool g_progress_posted = false;                 // a WM_PROGRESS is on its way
ResultNote g_result;

using win::size_text;
using win::wide;

// ---- log file --------------------------------------------------------------------------

std::mutex g_log_mu;

void log_line(const std::string &text)
{
    std::lock_guard lock(g_log_mu);
    const fs::path p = data_dir() / "c5airdrop.log";
    std::error_code ec;
    if (fs::file_size(p, ec) > 1024 * 1024) {
        fs::rename(p, data_dir() / "c5airdrop.old.log", ec);
    }
    const std::time_t t = std::time(nullptr);
    std::tm local{};
    localtime_s(&local, &t);
    char stamp[32];
    std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &local);
    std::ofstream(p, std::ios::app) << stamp << " " << text << "\n";
}

// ---- status icon -----------------------------------------------------------------------

void set_status(const std::wstring &text, bool present)
{
    {
        std::lock_guard lock(g_status_mu);
        g_status = text;
        g_present = present;
    }
    PostMessageW(g_window, WM_STATUS, 0, 0);
}

// Redraw the status icon when the colour settings change, so it suits the taskbar. The
// program's window only takes messages and gets no WM_SETTINGCHANGE.
void watch_taskbar_colour()
{
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                      0, KEY_NOTIFY, &key) != ERROR_SUCCESS) {
        return;
    }
    while (RegNotifyChangeKeyValue(key, FALSE, REG_NOTIFY_CHANGE_LAST_SET, nullptr, FALSE) == ERROR_SUCCESS) {
        PostMessageW(g_window, WM_STATUS, 0, 0);
    }
    RegCloseKey(key);
}

void update_icon(DWORD action)
{
    NOTIFYICONDATAW n = {};
    n.cbSize = sizeof(n);
    n.hWnd = g_window;
    n.uID = 1;
    n.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE | NIF_SHOWTIP;
    n.uCallbackMessage = WM_TRAY;
    std::wstring tip;
    bool present;
    {
        std::lock_guard lock(g_status_mu);
        tip = std::wstring(dev_build() ? L"C5 AirDrop Dev" : kName) + L" – " + g_status;
        present = g_present;
    }
    const bool light = win::light_taskbar();
    const int icon = dev_build() ? (light ? (present ? IDI_TRAY_DARK_DEV : IDI_TRAY_DARK_OFF_DEV)
                                          : (present ? IDI_TRAY_LIGHT_DEV : IDI_TRAY_LIGHT_OFF_DEV))
                                 : (light ? (present ? IDI_TRAY_DARK : IDI_TRAY_DARK_OFF)
                                          : (present ? IDI_TRAY_LIGHT : IDI_TRAY_LIGHT_OFF));
    n.hIcon = static_cast<HICON>(LoadImageW(g_instance, MAKEINTRESOURCEW(icon),
                                            IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                            GetSystemMetrics(SM_CYSMICON), 0));
    wcsncpy_s(n.szTip, tip.c_str(), _TRUNCATE);
    Shell_NotifyIconW(action, &n);
    if (action == NIM_ADD) {
        n.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &n);
    }
    DestroyIcon(n.hIcon);
}

// ---- start with Windows ----------------------------------------------------------------

std::wstring exe_path()
{
    wchar_t buf[MAX_PATH];
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return buf;
}

bool autostart_on()
{
    wchar_t buf[MAX_PATH * 2];
    DWORD size = sizeof(buf);
    return RegGetValueW(HKEY_CURRENT_USER, kRunKey, kName, RRF_RT_REG_SZ, nullptr, buf, &size) ==
           ERROR_SUCCESS;
}

void set_autostart(bool on)
{
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS) {
        return;
    }
    if (on) {
        const std::wstring cmd = L"\"" + exe_path() + L"\"";
        RegSetValueExW(k, kName, 0, REG_SZ, reinterpret_cast<const BYTE *>(cmd.c_str()),
                       static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(k, kName);
    }
    RegCloseKey(k);
}

// ---- settings --------------------------------------------------------------------------

Receiver *g_receiver = nullptr;
Settings g_settings;                            // used on the window thread only
fs::path g_record_dir;

// ---- stick firmware --------------------------------------------------------------------

std::optional<FirmwarePackage> g_firmware;      // the package the program brings
std::thread g_flash_thread;
std::atomic<bool> g_quitting{false};
bool g_offered = false;                         // the update was offered (window thread)

std::string g_offer_port;                       // the stick the offer is about (window thread)
std::map<std::string, std::string> g_chips;     // chip names by USB serial; g_status_mu
std::string g_identifying;                      // port whose chip is read; g_status_mu

std::optional<std::array<uint8_t, 3>> bundled_version()
{
    if (!g_firmware) {
        return std::nullopt;
    }
    return g_firmware->version;
}

bool flashing()
{
    std::lock_guard lock(g_status_mu);
    return g_flash.phase == win::FlashStatus::Phase::Writing ||
           g_flash.phase == win::FlashStatus::Phase::Restarting;
}

void set_flash(win::FlashStatus f)
{
    std::lock_guard lock(g_status_mu);
    g_flash = f;
}

// Remember what chip the device with this serial number is.
void set_chip(const std::string &serial, const std::string &chip)
{
    if (!serial.empty() && !chip.empty()) {
        std::lock_guard lock(g_status_mu);
        g_chips[serial] = chip;
    }
}

// Write the bundled firmware onto the stick or Espressif device found (window thread).
// The receiver pauses meanwhile so the port is free; the update ends when the stick
// reports in with the new version.
void start_flash(const std::string &port)
{
    using Phase = win::FlashStatus::Phase;
    {
        std::lock_guard lock(g_status_mu);
        if (!g_identifying.empty()) {
            return;
        }
    }
    if (flashing()) {
        return;
    }
    if (port.empty() || !g_firmware || g_receiver->busy()) {
        log_line("firmware: not written (no device, no package, or a transfer is running)");
        return;
    }
    if (g_flash_thread.joinable()) {
        g_flash_thread.join();                  // the last one has ended
    }
    // The update ends when the stick reports in with the new version, which needs a
    // session: writing firmware resumes visibility.
    set_paused(false);
    set_flash({Phase::Writing, 0, port});
    set_status(win::tr(L"writing firmware"), true);
    g_flash_thread = std::thread([port] {
        log_line("firmware: writing " + version_text(g_firmware->version) + " to " + port);
        g_receiver->pause(true);
        Phase next = Phase::Restarting;
        const std::string serial = usb_serial_number(port);
        try {
            flash_firmware(port, *g_firmware, [port](uint64_t done, uint64_t total) {
                set_flash({Phase::Writing, static_cast<double>(done) / total, port});
            });
            log_line("firmware: written and verified");
        } catch (const WrongChip &e) {
            log_line(std::string("firmware: ") + e.what());
            set_chip(serial, e.chip);
            next = Phase::Idle;                 // the card names the chip
        } catch (const FlashError &e) {
            log_line(std::string("firmware: ") + e.what());
            next = Phase::Failed;
        }
        if (next != Phase::Idle) {
            g_receiver->recheck(port);          // its firmware changed or may be broken
        }
        set_flash(next == Phase::Idle ? win::FlashStatus{} : win::FlashStatus{next, 1, port});
        g_receiver->pause(g_paused);            // paused meanwhile from the tray: stays paused
        // The stick needs about 10 s to start; on_devices ends the restart.
        for (int i = 0; i < 300 && next == Phase::Restarting && !g_quitting; i++) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            std::lock_guard lock(g_status_mu);
            if (g_flash.phase != Phase::Restarting) {
                return;
            }
        }
        if (next == Phase::Restarting && !g_quitting) {
            log_line("firmware: the stick did not report in after writing");
            set_flash({Phase::Failed, 1, port});
        }
    });
}

// Read the chip of a device without our firmware (window thread). The receiver pauses
// meanwhile, as for writing.
void start_identify(const std::string &port, const std::string &serial)
{
    if (flashing()) {
        return;
    }
    {
        std::lock_guard lock(g_status_mu);
        if (!g_identifying.empty()) {
            return;
        }
        g_identifying = port;
    }
    if (g_flash_thread.joinable()) {
        g_flash_thread.join();
    }
    g_flash_thread = std::thread([port, serial] {
        g_receiver->pause(true);
        try {
            const std::string chip = identify_chip(port);
            log_line("identify: " + port + " is an " + chip);
            set_chip(serial, chip);
        } catch (const FlashError &e) {
            log_line("identify: " + port + ": " + e.what());
        }
        {
            std::lock_guard lock(g_status_mu);
            g_identifying.clear();
        }
        g_receiver->pause(g_paused);
    });
}

// Look for a newer firmware release a minute after the start, then twice a day, and hand a
// new package to the window thread (firmware_fetch.hpp).
void watch_firmware()
{
    for (auto delay = std::chrono::minutes(1);; delay = std::chrono::hours(12)) {
        std::this_thread::sleep_for(delay);
        std::array<uint8_t, 3> have{};
        {
            std::lock_guard lock(g_status_mu);
            if (g_firmware) {
                have = g_firmware->version;
            }
        }
        const auto path = win::fetch_newer_firmware(have, log_line);
        if (!path) {
            continue;
        }
        try {
            auto pkg = std::make_unique<FirmwarePackage>(load_firmware(*path));
            if (PostMessageW(g_window, WM_FIRMWARE, 0, reinterpret_cast<LPARAM>(pkg.get()))) {
                pkg.release();                  // the window thread owns it now
            }
        } catch (const std::exception &e) {
            log_line(std::string("firmware release: ") + e.what());
        }
    }
}

// Offer the update once per program start (window thread). The toast waits for an
// answer, so it runs on a thread of its own.
void offer_update()
{
    if (g_offered || !g_firmware) {
        return;
    }
    std::array<uint8_t, 3> have{};
    {
        std::lock_guard lock(g_status_mu);
        for (const Device &d : g_devices) {
            // only a newer firmware: a stick with a newer one got "updated" back to the older
            if (d.kind == Device::Kind::Stick && d.firmware < g_firmware->version) {
                g_offer_port = d.port;
                have = d.firmware;
                break;
            }
        }
    }
    if (g_offer_port.empty()) {
        return;
    }
    g_offered = true;
    const std::wstring port = wide(g_offer_port), old_v = wide(version_text(have)),
                       new_v = wide(version_text(g_firmware->version));
    const std::wstring detail =
        win::fmt(win::tr(L"The ESP32-C5 on {0} has {1}, this program brings {2}. Takes about 15 seconds; the settings stay."),
                 port, old_v, new_v);
    std::thread([detail] {
        if (win::toast_offer(win::tr(L"New firmware for the ESP32-C5"),
                             detail, win::tr(L"Update"), win::tr(L"Later"),
                             std::chrono::minutes(10))) {
            PostMessageW(g_window, WM_FLASH, 0, 0);
        }
    }).detach();
}

fs::path settings_file()
{
    return data_dir() / "settings.txt";
}

ReceiverOptions options_from(const Settings &s)
{
    ReceiverOptions o;
    o.name = shown_name(s);
    o.download_dir = s.download_dir.empty() ? downloads_dir() : s.download_dir;
    o.country = system_country();
    o.channel = channel_for_country(o.country);
    o.record_dir = g_record_dir;
    o.stick = s.stick;
    o.paused = s.paused;
    o.originals = s.originals;
    o.led = s.led;
    return o;
}

// Every change in the settings window is saved and applied at once.
void open_settings()
{
    // A port another program held may be free now; busy ports are not probed otherwise.
    {
        std::lock_guard lock(g_status_mu);
        for (const Device &d : g_devices) {
            if (d.kind == Device::Kind::Busy) {
                g_receiver->recheck(d.port);
            }
        }
    }
    open_send({}, true);
}

// Run fn on the window thread and wait for it. The settings page calls the program from
// the send window's thread, and what it reads and changes belongs to this one.
void on_main(const std::function<void()> &fn)
{
    SendMessageW(g_window, WM_CALL, 0, reinterpret_cast<LPARAM>(&fn));
}

// Save the settings from the settings page and apply them (window thread).
void apply_settings(Settings s)
{
    s.paused = g_paused;                        // paused from the tray while the page showed
    if (!save_settings(settings_file(), s)) {
        log_line("settings: cannot write " + path_utf8(settings_file()));
    }
    g_settings = s;
    g_auto_accept = s.auto_accept;
    const ReceiverOptions o = options_from(s);
    g_downloads = o.download_dir;
    g_receiver->reconfigure(o);
    log_line("settings: name '" + o.name + "', folder " + path_utf8(o.download_dir) + ", accept " +
             (s.auto_accept ? "automatically" : "on request") + ", originals " + (s.originals ? "on" : "off") + ", LED " +
             std::to_string(static_cast<int>(s.led)));
}

// A row's button on the settings page (window thread).
void stick_button(const win::StickRow &row)
{
    if (row.action == win::StickRow::Action::Flash) {
        start_flash(row.port);
    } else if (row.action == win::StickRow::Action::Identify) {
        start_identify(row.port, row.serial);
    } else if (row.action == win::StickRow::Action::Use) {
        g_settings.stick = row.serial;          // the chip's MAC: kept for the next start too
        save_settings(settings_file(), g_settings);
        g_receiver->reconfigure(options_from(g_settings));
        log_line("settings: use the stick " + row.serial + " on " + row.port);
    }
}

// The settings page's hooks; each runs on the window thread (on_main).
win::SettingsHooks settings_hooks()
{
    win::SettingsHooks h;
    h.get = [] {
        Settings s;
        on_main([&] { s = g_settings; });
        return s;
    };
    h.set = [](const Settings &s) { on_main([&] { apply_settings(s); }); };
    h.autostart = [] {
        bool on = false;
        on_main([&] { on = autostart_on(); });
        return on;
    };
    h.set_autostart = [](bool on) {
        on_main([&] {
            set_autostart(on);
            log_line(std::string("settings: start with Windows ") + (on ? "on" : "off"));
        });
    };
    h.stick = [] {
        win::StickView v;
        on_main([&] {
            std::lock_guard lock(g_status_mu);
            v = win::stick_view(g_devices, g_flash, bundled_version(), g_chips, g_identifying);
        });
        v.led_pin = g_receiver ? g_receiver->led_pin() : -1;
        return v;
    };
    h.stick_button = [](const win::StickRow &row) { on_main([&] { stick_button(row); }); };
    h.set_led_pin = [](uint8_t pin) {
        if (g_receiver) {
            g_receiver->set_led_pin(pin);
        }
        log_line("settings: LED pin " + std::to_string(pin));
    };
    return h;
}

// Pause or resume being visible to Apple devices (window thread). A pause ends the stick's
// session, and the stick sends nothing without one; it lasts until resumed, also across
// restarts. While firmware is written or a chip is read, that code applies g_paused when
// it gives the stick back.
void set_paused(bool on)
{
    if (g_paused == on) {
        return;
    }
    g_paused = on;
    g_settings.paused = on;
    save_settings(settings_file(), g_settings);
    log_line(on ? "visibility paused" : "visibility resumed");
    set_status(on ? paused_status() : searching_status(), false);
    bool busy;
    {
        std::lock_guard lock(g_status_mu);
        busy = !g_identifying.empty();
    }
    if (!busy && !flashing()) {
        g_receiver->pause(on);                  // returns once the stick's port is free
    }
}

void show_menu()
{
    HMENU m = CreatePopupMenu();
    std::wstring status;
    {
        std::lock_guard lock(g_status_mu);
        status = g_status;
    }
    AppendMenuW(m, MF_STRING | MF_GRAYED, 0, status.c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, kSendFiles, win::tr(L"Send files …"));
    AppendMenuW(m, MF_STRING, kOpenFolder, win::tr(L"Open received files"));
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, kPause,
                g_paused ? win::tr(L"Resume visibility")
                         : win::tr(L"Pause visibility"));
    AppendMenuW(m, MF_STRING, kSettings, win::tr(L"Settings …"));
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, kQuit, win::tr(L"Quit"));
    POINT p;
    GetCursorPos(&p);
    SetForegroundWindow(g_window);              // so the menu closes when clicking elsewhere
    // the setting is the program's, so every menu follows it, not only the send window's
    win::match_menus_to_theme(win::current_theme().dark);
    const UINT cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0, g_window,
                                    nullptr);
    DestroyMenu(m);
    switch (cmd) {
    case kSendFiles:
        open_send({});                          // the window lets the user choose the files
        break;
    case kOpenFolder:
        win::open_in_explorer(g_downloads, false);
        break;
    case kPause:
        set_paused(!g_paused);
        break;
    case kSettings:
        open_settings();
        break;
    case kQuit:
        DestroyWindow(g_window);
        break;
    default:
        break;
    }
}

LRESULT CALLBACK window_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    static UINT taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    if (msg == taskbar_created) {               // Explorer restarted: add the icon again
        update_icon(NIM_ADD);
        return 0;
    }
    switch (msg) {
    case WM_TRAY:
        // a click or Enter opens the send window, a right click the menu
        if (LOWORD(lp) == NIN_SELECT || LOWORD(lp) == NIN_KEYSELECT) {
            open_send({});
        } else if (LOWORD(lp) == WM_CONTEXTMENU) {
            show_menu();
        }
        return 0;
    case WM_STATUS:
        update_icon(NIM_MODIFY);
        return 0;
    case WM_PROGRESS: {
        ProgressNote p;
        {
            std::lock_guard lock(g_note_mu);
            p = g_progress;
            g_progress_posted = false;
        }
        win::toast_progress(p.title, p.file, p.fraction, p.status);
        return 0;
    }
    case WM_RESULT: {
        ResultNote r;
        {
            std::lock_guard lock(g_note_mu);
            r = g_result;
        }
        std::wstring title = win::tr(L"Transfer cancelled");
        if (r.complete) {
            // the folder as Explorer names it, e.g. "Desktop"; needs COM, so not on the
            // receiver's thread
            SHFILEINFOW info{};
            title = win::fmt(win::tr(L"Saved to {0}"),
                             SHGetFileInfoW(g_downloads.c_str(), 0, &info, sizeof(info), SHGFI_DISPLAYNAME)
                                 ? std::wstring(info.szDisplayName)
                                 : g_downloads.filename().wstring());
        }
        win::toast_done(title, r.detail, r.items);
        return 0;
    }
    case WM_OFFER:
        offer_update();
        return 0;
    case WM_FLASH:
        open_settings();
        start_flash(g_offer_port);
        return 0;
    case WM_FIRMWARE: {
        std::unique_ptr<FirmwarePackage> pkg(reinterpret_cast<FirmwarePackage *>(lp));
        if (flashing()) {
            return 0;                           // the next start takes it from the disk
        }
        {
            std::lock_guard lock(g_status_mu);
            g_firmware = std::move(*pkg);
        }
        g_offered = false;                      // offer the new version, too
        log_line("firmware package " + version_text(g_firmware->version) + " (downloaded)");
        return 0;
    }
    case WM_FILES: {
        std::unique_ptr<std::vector<fs::path>> files(reinterpret_cast<std::vector<fs::path> *>(lp));
        open_send(*files);
        return 0;
    }
    case WM_RESUME:
        set_paused(false);
        return 0;
    case WM_CALL:
        (*reinterpret_cast<const std::function<void()> *>(lp))();
        return 0;
    case WM_DESTROY:
        update_icon(NIM_DELETE);
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(w, msg, wp, lp);
    }
}

// ---- receiver --------------------------------------------------------------------------

// "3 Dateien", or "3 Elemente" with folders among them; n is more than one.
std::wstring items_text(size_t n, bool folders)
{
    return win::fmt(folders ? win::tr(L"{0} items") : win::tr(L"{0} files"),
                    std::to_wstring(n));
}

std::wstring ask_detail(const AskInfo &a)
{
    if (a.files.empty()) {
        return a.items.empty() ? L"" : wide(a.items.front());
    }
    // A Mac gives a folder the size 0, so the size shows only when it is known.
    const uint64_t size = a.total_size();
    const bool folders = std::any_of(a.files.begin(), a.files.end(),
                                     [](const AskInfo::File &f) { return f.directory; });
    std::wstring s;
    if (a.files.size() == 1) {
        s = wide(a.files.front().name);
        if (folders && !size) {
            return s + L" · " + win::tr(L"folder");
        }
    } else {
        s = items_text(a.files.size(), folders);
    }
    return size ? s + L" · " + size_text(size) : s;
}

// Name of the current sender; written by the /Ask thread, read by the /Upload thread.
class SenderName {
public:
    void set(std::wstring s)
    {
        std::lock_guard lock(mu_);
        name_ = std::move(s);
    }
    std::wstring get() const
    {
        std::lock_guard lock(mu_);
        return name_;
    }

private:
    mutable std::mutex mu_;
    std::wstring name_;
};

void run_receiver(Receiver &r, const std::atomic<bool> &stop)
{
    SenderName sender;
    r.log = log_line;
    r.on_devices = [](const std::vector<Device> &devices) {
        const Device *active = nullptr;
        for (const Device &d : devices) {
            if (d.active) {
                active = &d;
            }
        }
        std::string list;
        for (const Device &d : devices) {
            list += " " + d.port + (d.kind == Device::Kind::Stick ? "=stick " + version_text(d.firmware)
                                    : d.kind == Device::Kind::Busy ? "=busy" : "=other") +
                    (d.active ? "*" : "");
        }
        log_line("devices:" + (list.empty() ? std::string(" none") : list));
        bool offer = false;
        {
            std::lock_guard lock(g_status_mu);
            g_devices = devices;
            for (const Device &d : devices) {
                if (d.kind == Device::Kind::Stick && !d.serial.empty()) {
                    g_chips[d.serial] = "ESP32-C5";
                }
            }
            if (g_flash.phase == win::FlashStatus::Phase::Restarting &&
                std::any_of(devices.begin(), devices.end(), [](const Device &d) {
                    // the new version: an entry from before the restart may still be listed
                    return d.port == g_flash.port && d.kind == Device::Kind::Stick &&
                           d.firmware == g_firmware->version;
                })) {
                g_flash = {};                   // the update is done
            }

            offer = g_firmware && g_flash.phase == win::FlashStatus::Phase::Idle &&
                    std::any_of(devices.begin(), devices.end(), [](const Device &d) {
                        return d.kind == Device::Kind::Stick && d.firmware < g_firmware->version;
                    });
        }
        if (offer) {
            PostMessageW(g_window, WM_OFFER, 0, 0);
        }
        const std::wstring d = active ? win::detail_text(active->detail) : L"";
        if (!flashing() && !g_paused) {
            set_status(active ? win::fmt(win::tr(L"ready ({0})"), d)
                              : win::tr(L"no ESP32-C5 found"),
                       active != nullptr);
        }
    };
    r.on_ask = [&sender](const AskInfo &a) {
        fs::path preview;
        if (!a.icon.empty()) {
            preview = data_dir() / "preview.jpg";
            std::ofstream(preview, std::ios::binary)
                .write(reinterpret_cast<const char *>(a.icon.data()),
                       static_cast<std::streamsize>(a.icon.size()));
        }
        const std::wstring name = a.sender_name.empty()
                                      ? std::wstring(win::tr(L"An Apple device"))
                                      : wide(a.sender_name);
        sender.set(name);
        if (g_auto_accept) {
            log_line("accepted automatically");
            set_status(win::fmt(win::tr(L"receiving from {0}"), name), true);
            return true;                        // the progress notification follows
        }
        const bool ok = win::toast_ask(win::fmt(win::tr(L"{0} wants to send something"), name),
                                       ask_detail(a), preview, std::chrono::seconds(60));
        log_line(ok ? "accepted by the user" : "declined by the user");
        if (ok) {
            set_status(win::fmt(win::tr(L"receiving from {0}"), name), true);
        }
        return ok;
    };
    // Progress and result go to the window thread: updating a toast takes long enough to
    // slow the upload from 890 to 835 KB/s when done on the thread that reads it.
    r.on_progress = [&sender](const std::string &file, uint64_t done, uint64_t total, double kbs) {
        wchar_t speed[32];
        swprintf(speed, 32, L" · %.0f KB/s", kbs);
        const std::wstring status =
            win::fmt(win::tr(L"{0} of {1}"), size_text(done), size_text(total)) + speed;
        std::lock_guard lock(g_note_mu);
        g_progress = {win::fmt(win::tr(L"Receiving from {0}"), sender.get()), wide(file),
                      total ? static_cast<double>(done) / total : 0.0, status};
        if (!g_progress_posted) {
            g_progress_posted = true;
            PostMessageW(g_window, WM_PROGRESS, 0, 0);
        }
    };
    r.on_finished = [](const std::vector<fs::path> &files, bool complete) {
        // What arrived, as it sits in the receiving folder: a folder once, not each file in it.
        const fs::path dir = g_downloads;
        std::vector<fs::path> items;
        for (const fs::path &f : files) {
            const fs::path rel = f.lexically_relative(dir);
            const fs::path item = rel.empty() || *rel.begin() == ".." ? f : dir / *rel.begin();
            if (std::find(items.begin(), items.end(), item) == items.end()) {
                items.push_back(item);
            }
        }
        std::wstring detail;
        if (items.size() == 1) {
            detail = items.front().filename().wstring();
        } else {
            const bool folders = std::any_of(items.begin(), items.end(), [](const fs::path &p) {
                std::error_code ec;
                return fs::is_directory(p, ec);
            });
            detail = items_text(items.size(), folders);
        }
        {
            std::lock_guard lock(g_note_mu);
            g_result = {complete, detail, items};
        }
        PostMessageW(g_window, WM_RESULT, 0, 0);
        set_status(win::tr(L"ready"), true);
    };
    r.run(stop);
}

// ---- sending ---------------------------------------------------------------------------

// The files on the command line: "Send to" in Explorer starts the program with them.
std::vector<fs::path> command_line_files()
{
    std::vector<fs::path> files;
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; i++) {
        std::error_code ec;
        if (fs::is_regular_file(argv[i], ec) || fs::is_directory(argv[i], ec)) {
            files.emplace_back(argv[i]);
        }
    }
    LocalFree(argv);
    return files;
}

// A pipe only this user's processes can reach: its default security lets others read but
// not write, and only the running program reads.
std::wstring pipe_name()
{
    wchar_t user[256];
    DWORD n = 256;
    GetUserNameW(user, &n);
    return std::wstring(L"\\\\.\\pipe\\C5AirDrop-") + user;
}

// Give the files to the running instance, one UTF-8 path per line.
bool hand_over(const std::vector<fs::path> &files)
{
    const std::wstring name = pipe_name();
    if (!WaitNamedPipeW(name.c_str(), 2000)) {
        return false;
    }
    HANDLE p = CreateFileW(name.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (p == INVALID_HANDLE_VALUE) {
        return false;
    }
    std::string lines;
    for (const auto &f : files) {
        lines += path_utf8(f) + "\n";
    }
    DWORD written = 0;
    const bool ok = WriteFile(p, lines.data(), static_cast<DWORD>(lines.size()), &written, nullptr);
    CloseHandle(p);
    return ok;
}

// Takes files from later instances and hands them to the window thread.
void pipe_server()
{
    const std::wstring name = pipe_name();
    for (;;) {
        HANDLE p = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_INBOUND,
                                    PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 0,
                                    64 * 1024, 0, nullptr);
        if (p == INVALID_HANDLE_VALUE) {
            log_line("send: cannot create the pipe");
            return;
        }
        if (ConnectNamedPipe(p, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED) {
            std::string data;
            char buf[4096];
            DWORD n = 0;
            while (ReadFile(p, buf, sizeof(buf), &n, nullptr) && n > 0) {
                data.append(buf, n);
            }
            auto files = std::make_unique<std::vector<fs::path>>();
            size_t start = 0;
            for (size_t nl; (nl = data.find('\n', start)) != std::string::npos; start = nl + 1) {
                files->push_back(win::wide(data.substr(start, nl - start)));
            }
            if (!files->empty() && PostMessageW(g_window, WM_FILES, 0, reinterpret_cast<LPARAM>(files.get()))) {
                files.release();
            }
        }
        DisconnectNamedPipe(p);
        CloseHandle(p);
    }
}

// Open the program's window: on the send page with files, or on the settings page.
void open_send(const std::vector<fs::path> &files, bool settings)
{
    log_line(settings        ? std::string("window opened on the settings")
             : files.empty() ? std::string("send: window opened")
                             : "send: " + std::to_string(files.size()) + " file(s) to send");
    win::SendHooks h;
    const std::string name = shown_name(g_settings);
    h.discover = [name](const std::function<void(const std::string &)> &connected,
                        const std::function<void(const Peer &)> &found, const std::atomic<bool> &stop) {
        return g_receiver->with_link([&](Link &link) {
            connected(link.port());
            TlsContext tls(data_dir() / "keys", name, false);
            Sender(link, tls, name).discover(found, std::chrono::seconds(30), stop);
        });
    };
    h.send = [name](const Peer &peer, const std::vector<fs::path> &files,
                    const std::function<void(Sender::Phase, uint64_t, uint64_t)> &progress, Sender::Result &result,
                    std::string &error) {
        return g_receiver->with_link([&](Link &link) {
            TlsContext tls(data_dir() / "keys", name, false);
            result = Sender(link, tls, name).send(peer, files, progress, error);
        });
    };
    h.log = log_line;
    h.paused = [] { return g_paused.load(); };
    h.resume = [] { PostMessageW(g_window, WM_RESUME, 0, 0); };
    h.settings = settings_hooks();
    win::open_send_window(files, h, settings);
}

// The "Send to" entry in Explorer's context menu: a shortcut in the user's SendTo folder.
fs::path send_to_shortcut()
{
    PWSTR dir = nullptr;
    fs::path p;
    if (SHGetKnownFolderPath(FOLDERID_SendTo, 0, nullptr, &dir) == S_OK) {
        p = fs::path(dir) / L"C5 AirDrop.lnk";
    }
    CoTaskMemFree(dir);
    return p;
}

void ensure_send_to()
{
    const fs::path lnk = send_to_shortcut();
    std::error_code ec;
    if (lnk.empty() || fs::exists(lnk, ec)) {
        return;
    }
    IShellLinkW *link = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&link)))) {
        link->SetPath(exe_path().c_str());
        link->SetDescription(win::tr(L"Send to an Apple device with AirDrop"));
        IPersistFile *file = nullptr;
        if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&file)))) {
            file->Save(lnk.c_str(), TRUE);
            file->Release();
            log_line("created " + path_utf8(lnk));
        }
        link->Release();
    }
}

// Installer hooks; Velopack runs the program with special arguments for them, then exits.
void after_install(void *, const char *)
{
    set_autostart(true);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ensure_send_to();
}

void before_uninstall(void *, const char *)
{
    set_autostart(false);
    std::error_code ec;
    fs::remove(send_to_shortcut(), ec);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int)
{
    Velopack::VelopackApp::Build()
        .OnAfterInstall(after_install)
        .OnBeforeUninstall(before_uninstall)
        .Run();
    // Only one instance per user; a later one hands its files over and ends.
    const std::vector<fs::path> files = command_line_files();
    HANDLE single = CreateMutexW(nullptr, TRUE, L"Local\\C5AirDrop.Running");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (!files.empty()) {
            hand_over(files);
        }
        return 0;
    }
    winrt::init_apartment();                    // multi-threaded: toasts from any thread
    g_instance = instance;
    log_line(std::string("C5 AirDrop ") + program_version() + " started");
    g_settings = load_settings(settings_file());
    g_paused = g_settings.paused;               // the receiver starts paused too (options_from)
    g_auto_accept = g_settings.auto_accept;
    if (g_paused) {
        g_status = paused_status();
    }
    wchar_t record[MAX_PATH];
    if (GetEnvironmentVariableW(L"C5AIRDROP_RECORD", record, MAX_PATH) > 0) {
        g_record_dir = record;                  // test data from real senders
    }
    const ReceiverOptions opt = options_from(g_settings);
    g_downloads = opt.download_dir;

    WNDCLASSW wc = {};
    wc.lpfnWndProc = window_proc;
    wc.hInstance = instance;
    wc.lpszClassName = L"C5AirDropWindow";
    RegisterClassW(&wc);
    g_window = CreateWindowW(wc.lpszClassName, kName, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                             instance, nullptr);
    update_icon(NIM_ADD);
    win::toast_setup(kAppId, kName, exe_path(), log_line);

    try {
        g_firmware = load_firmware(bundled_firmware());
        log_line("firmware package " + version_text(g_firmware->version));
    } catch (const std::exception &e) {
        log_line(e.what());                     // no updates for the stick
    }
    try {
        // A package downloaded earlier counts when it is newer than the bundled one.
        if (fs::exists(win::downloaded_firmware())) {
            FirmwarePackage d = load_firmware(win::downloaded_firmware());
            if (!g_firmware || g_firmware->version < d.version) {
                g_firmware = std::move(d);
                log_line("firmware package " + version_text(g_firmware->version) + " (downloaded)");
            }
        }
    } catch (const std::exception &e) {
        log_line(e.what());
    }
    Receiver receiver(opt);
    g_receiver = &receiver;
    std::atomic<bool> stop{false};
    std::thread worker([&] { run_receiver(receiver, stop); });
    ensure_send_to();
    std::thread(pipe_server).detach();
    std::thread(watch_firmware).detach();
    std::thread(watch_taskbar_colour).detach();
    if (!files.empty()) {                       // started by "Send to"
        PostMessageW(g_window, WM_FILES, 0,
                     reinterpret_cast<LPARAM>(new std::vector<fs::path>(files)));
    }
    {
        win::Updater updater([&] { return !receiver.busy() && !flashing(); },
                             [] { PostMessageW(g_window, WM_CLOSE, 0, 0); }, log_line);
        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    g_quitting = true;
    if (g_flash_thread.joinable()) {
        g_flash_thread.join();                  // never leave the stick half written
    }
    stop = true;
    worker.join();
    log_line("stopped");
    CloseHandle(single);
    return 0;
}
