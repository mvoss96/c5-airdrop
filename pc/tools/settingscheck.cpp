// Open the settings window with sample values, to look at it without the receiver.
// Usage: settingscheck [STATE]
// STATE: one (default), update, foreign, busy, nostick, writing, restarting, failed,
// two (stick and an unknown device), c3 (stick and a known ESP32-C3), c5 (stick and an
// ESP32-C5 without our firmware), sticks (two sticks), s3 (a C5 and an S3 stick),
// many (four devices).
// The buttons pretend: an update (9 s writing, 5 s restarting), identifying (2 s, finds an
// ESP32-C3), or switching the stick in use.
#include <windows.h>

#include <winrt/base.h>

#include <map>
#include <string>

#include "firmware.hpp"
#include "settings_window.hpp"

using namespace c5::pc;
using Phase = win::FlashStatus::Phase;

namespace {

Device stick(const std::string &port, std::array<uint8_t, 3> fw, bool active,
             const std::string &serial)
{
    Device d;
    d.kind = Device::Kind::Stick;
    d.port = port;
    d.firmware = fw;
    d.serial = serial;
    d.active = active;
    d.detail = port + ", firmware " + version_text(fw) + ", country DE, channel 44";
    return d;
}

Device other(const std::string &port, Device::Kind kind)
{
    Device d;
    d.kind = kind;
    d.port = port;
    d.serial = "serial-" + port;
    return d;
}

}  // namespace

int wmain(int argc, wchar_t **argv)
{
    winrt::init_apartment();
    const std::wstring state = argc > 1 ? argv[1] : L"one";
    static Settings s;
    static bool autostart = true;
    static const std::array<uint8_t, 3> bundled = {0, 5, 0};
    static std::vector<Device> devices = {stick("COM4", bundled, true, "aa:01")};
    static win::FlashStatus flash;
    static ULONGLONG clicked = 0;
    static std::map<std::string, std::string> chips;
    static std::string identifying;
    static ULONGLONG identify_clicked = 0;
    if (state == L"update") {
        devices = {stick("COM4", {0, 4, 1}, true, "aa:01")};
    } else if (state == L"foreign") {
        devices = {other("COM4", Device::Kind::Foreign)};
    } else if (state == L"busy") {
        devices = {other("COM4", Device::Kind::Busy)};
    } else if (state == L"nostick") {
        devices.clear();
    } else if (state == L"writing") {
        flash = {Phase::Writing, 0.45, "COM4"};
    } else if (state == L"restarting") {
        flash = {Phase::Restarting, 1, "COM4"};
        devices.clear();
    } else if (state == L"failed") {
        flash = {Phase::Failed, 1, "COM4"};
        devices = {other("COM4", Device::Kind::Foreign)};
    } else if (state == L"two") {
        devices.push_back(other("COM8", Device::Kind::Foreign));
    } else if (state == L"c3") {
        devices.push_back(other("COM8", Device::Kind::Foreign));
        chips["serial-COM8"] = "ESP32-C3";
    } else if (state == L"c5") {
        devices.push_back(other("COM8", Device::Kind::Foreign));
        chips["serial-COM8"] = "ESP32-C5";
    } else if (state == L"sticks") {
        devices.push_back(stick("COM6", bundled, false, "aa:02"));
    } else if (state == L"old") {
        devices.push_back(stick("COM9", {0, 6, 0}, false, "aa:03"));
        devices.back().matches = false;
    } else if (state == L"many") {
        devices.push_back(other("COM5", Device::Kind::Busy));
        devices.push_back(stick("COM6", {0, 4, 1}, false, "aa:02"));
        devices.push_back(other("COM7", Device::Kind::Foreign));
    }
    win::SettingsHooks h;
    h.get = [] { return s; };
    h.set = [](const Settings &n) { s = n; };
    h.autostart = [] { return autostart; };
    h.set_autostart = [](bool on) { autostart = on; };
    h.stick = [] {
        if (clicked) {
            const double t = (GetTickCount64() - clicked) / 1000.0;
            if (t < 9) {
                flash.phase = Phase::Writing;
                flash.fraction = t / 9;
            } else if (t < 14) {
                flash.phase = Phase::Restarting;
            } else {
                for (Device &d : devices) {
                    if (d.port == flash.port) {
                        d = stick(d.port, bundled, d.active, d.serial);
                    }
                }
                flash = {};
                clicked = 0;
            }
        }
        if (identify_clicked && GetTickCount64() - identify_clicked > 2000) {
            chips["serial-" + identifying] = "ESP32-C3";
            identifying.clear();
            identify_clicked = 0;
        }
        return win::stick_view(devices, flash, bundled, chips, identifying);
    };
    h.stick_button = [](const win::StickRow &row) {
        if (row.action == win::StickRow::Action::Flash) {
            flash = {Phase::Writing, 0, row.port};
            clicked = GetTickCount64();
        } else if (row.action == win::StickRow::Action::Identify) {
            identifying = row.port;
            identify_clicked = GetTickCount64();
        } else {
            for (Device &d : devices) {
                d.active = d.port == row.port;
                if (d.kind == Device::Kind::Stick) {
                    d = stick(d.port, d.firmware, d.active, d.serial);
                }
            }
        }
    };
    win::open_settings_window(h);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
        if (!FindWindowW(L"C5AirDropSettings", nullptr)) {
            break;
        }
    }
    return 0;
}
