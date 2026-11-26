// Write the firmware package onto a C5 through its ROM loader, on the command line (P7).
// Usage: c5flash [PORT] [--package FILE]
// Without PORT, the first stick or other Espressif device found. Prints the stick's country
// before and after, to show that the settings stay.
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

#include "flasher.hpp"
#include "link.hpp"
#include "paths.hpp"
#include "version.hpp"

using namespace c5::pc;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

namespace {

// Firmware version and country of our firmware on port, or empty if it does not answer.
std::string ask_stick(const std::string &port)
{
    Link stick(port, std::string("c5flash ") + program_version());
    try {
        const auto r = stick.open();
        const std::string country = value_text(stick.get(c5::link::SettingKey::Country));
        stick.close();
        return "firmware " + version_text(r.firmware) + ", country " + country;
    } catch (const LinkError &) {
        return {};
    }
}

}  // namespace

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    std::string port;
    std::filesystem::path package = bundled_firmware();
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--package" && i + 1 < argc) {
            package = utf8_path(argv[++i]);
        } else if (!a.empty() && a[0] != '-') {
            port = a;
        } else {
            std::printf("usage: c5flash [PORT] [--package FILE]\n");
            return 1;
        }
    }
    FirmwarePackage pkg;
    try {
        pkg = load_firmware(package);
    } catch (const std::exception &e) {
        std::printf("%s\n", e.what());
        return 1;
    }
    std::printf("package %s: firmware %s\n", path_utf8(package).c_str(),
                version_text(pkg.version).c_str());

    std::string before;
    for (const auto &f : find_sticks()) {
        if (!port.empty() && f.port != port) {
            continue;
        }
        if (f.status == FoundPort::Status::Busy) {
            std::printf("%s: in use by another program\n", f.port.c_str());
            return 1;
        }
        port = f.port;
        if (f.status == FoundPort::Status::Stick) {
            std::this_thread::sleep_for(3500ms);   // let find_sticks' probe session time out
            before = ask_stick(port);
        }
        break;
    }
    if (port.empty()) {
        std::printf("no C5 found\n");
        return 1;
    }
    std::printf("%s: before: %s\n", port.c_str(),
                before.empty() ? "no answer from our firmware" : before.c_str());

    const auto t0 = Clock::now();
    int shown = -1;
    try {
        flash_firmware(port, pkg, [&](uint64_t done, uint64_t total) {
            const int pct = static_cast<int>(100 * done / total);
            if (pct / 10 != shown / 10) {
                std::printf("  %d %%\n", pct);
                shown = pct;
            }
        });
    } catch (const FlashError &e) {
        std::printf("%s: %s\n", port.c_str(), e.what());
        return 1;
    }
    const double s = std::chrono::duration<double>(Clock::now() - t0).count();
    std::printf("%s: written and verified in %.1f s\n", port.c_str(), s);

    // The stick answers within seconds; usbipd on WSL takes more than 20 s to attach it
    // again after the restart (lessons.md).
    const auto deadline = Clock::now() + 40s;
    while (Clock::now() < deadline) {
        for (const auto &f : find_sticks()) {
            if (f.port == port && f.status == FoundPort::Status::Stick) {
                std::this_thread::sleep_for(3500ms);
                const std::string after = ask_stick(port);
                std::printf("%s: after: %s (%.1f s after the start)\n", port.c_str(),
                            after.c_str(), std::chrono::duration<double>(Clock::now() - t0).count());
                return after.empty() ? 1 : 0;
            }
        }
        std::this_thread::sleep_for(1s);
    }
    std::printf("%s: no answer within 40 s after writing\n", port.c_str());
    return 1;
}
