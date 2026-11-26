// Open the program's window with made-up devices and transfers, to look at its states
// without a stick or an Apple device.
// Usage: sendcheck [STATE]
// STATE: devices (default: three devices, one per outcome), many (twelve devices), none
// (searching, nobody answers), nostick, paused, nofiles (devices but no files), files
// (forty files), settings (opens on the settings page).
// The files are this program's folder's own. Clicking a device pretends a transfer by its
// name: "(lehnt ab)" declines after 2 s, "(Fehler)" fails halfway through the upload,
// any other accepts after 2 s and uploads for 4 s.
#include <windows.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "send_window.hpp"

using namespace c5::pc;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

std::wstring g_state = L"devices";
std::atomic<bool> g_paused{false};
Settings g_settings;
bool g_autostart = false;

Peer peer(const std::string &name, const std::string &model, uint8_t id)
{
    Peer p;
    p.name = name;
    p.model = model;
    p.mac = {0x02, 0, 0, 0, 0, id};
    return p;
}

std::vector<Peer> peers()
{
    if (g_state == L"none") {
        return {};
    }
    if (g_state == L"many") {
        std::vector<Peer> all;
        const char *names[] = {"Marcus iPhone 16", "iPad von Anna", "MacBook Air", "Jonas iPhone",
                               "iPad Pro (lehnt ab)", "Lenas MacBook Pro", "iPhone 15", "Büro-iMac",
                               "Peters iPhone (Fehler)", "iPad mini", "Mac Studio",
                               "Ein sehr langer Gerätename, der nicht in die Zeile passt"};
        uint8_t id = 1;
        for (const char *n : names) {
            const std::string s = n;
            all.push_back(peer(s, s.find("iPhone") != std::string::npos ? "iPhone" : "", id++));
        }
        return all;
    }
    return {peer("Marcus iPhone 16", "iPhone", 1), peer("iPad (lehnt ab)", "iPad", 2),
            peer("MacBook Pro (Fehler)", "MacBook Pro", 3)};
}

// The devices answer one after another, a few tenths of a second apart.
bool discover(const std::function<void(const std::string &)> &connected,
              const std::function<void(const Peer &)> &found, const std::atomic<bool> &stop)
{
    if (g_state == L"nostick" || g_paused) {
        return false;
    }
    connected("COM4");
    for (const Peer &p : peers()) {
        for (int i = 0; i < 3 && !stop; i++) {
            std::this_thread::sleep_for(100ms);
        }
        if (stop) {
            break;
        }
        found(p);
    }
    while (!stop) {
        std::this_thread::sleep_for(100ms);
    }
    return true;
}

bool send(const Peer &peer, const std::vector<fs::path> &files,
          const std::function<void(Sender::Phase, uint64_t, uint64_t)> &progress, Sender::Result &result,
          std::string &error)
{
    uint64_t total = 0;
    for (const fs::path &f : files) {
        total += send_size(f);
    }
    total = std::max<uint64_t>(total, 1);
    progress(Sender::Phase::Asking, 0, total);
    std::this_thread::sleep_for(2s);
    if (peer.name.find("(lehnt ab)") != std::string::npos) {
        result = Sender::Result::Declined;
        return true;
    }
    for (int i = 1; i <= 40; i++) {
        std::this_thread::sleep_for(100ms);
        if (peer.name.find("(Fehler)") != std::string::npos && i == 20) {
            result = Sender::Result::Failed;
            error = "Verbindung abgebrochen";
            return true;
        }
        progress(Sender::Phase::Uploading, total * static_cast<uint64_t>(i) / 40, total);
    }
    result = Sender::Result::Sent;
    return true;
}

// Up to count files of the folder this program is in.
std::vector<fs::path> own_files(size_t count)
{
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::vector<fs::path> files;
    for (const auto &e : fs::directory_iterator(fs::path(exe).parent_path())) {
        if (files.size() == count) {
            break;
        }
        if (e.is_regular_file()) {
            files.push_back(e.path());
        }
    }
    return files;
}

}  // namespace

int wmain(int argc, wchar_t **argv)
{
    if (argc > 1) {
        g_state = argv[1];
    }
    g_paused = g_state == L"paused";
    win::SendHooks h;
    h.discover = discover;
    h.send = send;
    h.log = [](const std::string &) {};
    h.paused = [] { return g_paused.load(); };
    h.resume = [] { g_paused = false; };
    h.settings.get = [] { return g_settings; };
    h.settings.set = [](const Settings &s) { g_settings = s; };
    h.settings.autostart = [] { return g_autostart; };
    h.settings.set_autostart = [](bool on) { g_autostart = on; };
    h.settings.stick = [] {
        win::StickRow r;
        r.dot = win::StickRow::Dot::Ok;
        r.title = L"ESP32-C5 verbunden";
        r.line = L"COM4 · Firmware 0.8.0 · Land DE · Kanal 44";
        return win::StickView{{r}};
    };
    h.settings.stick_button = [](const win::StickRow &) {};

    const size_t count = g_state == L"nofiles" ? 0 : g_state == L"files" ? 40 : 2;
    win::open_send_window(own_files(count), h, g_state == L"settings");
    // The window runs on a thread of its own; end with it.
    while (FindWindowW(L"C5AirDropSend", nullptr)) {
        std::this_thread::sleep_for(200ms);
    }
    return 0;
}
