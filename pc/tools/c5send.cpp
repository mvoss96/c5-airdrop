// Send files to a nearby Apple device through the stick, on the command line (P6).
// Usage: c5send [--to NAME] [--name NAME] [--port PORT] [--channel N] [--log] FILE...
// Without --to, the first device that accepts files from us gets them.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <vector>

#include "link.hpp"
#include "paths.hpp"
#include "sender.hpp"
#include "settings.hpp"
#include "version.hpp"

using namespace c5::pc;
using Clock = std::chrono::steady_clock;

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    std::string to, name = computer_name(), port;
    int channel = 0;                            // 0: as for the country
    bool stick_log = false;
    std::vector<std::filesystem::path> files;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--to" && i + 1 < argc) {
            to = argv[++i];
        } else if (a == "--name" && i + 1 < argc) {
            name = argv[++i];
        } else if (a == "--port" && i + 1 < argc) {
            port = argv[++i];
        } else if (a == "--channel" && i + 1 < argc) {
            channel = std::atoi(argv[++i]);
        } else if (a == "--log") {
            stick_log = true;
        } else {
            files.push_back(utf8_path(a));
        }
    }
    if (files.empty()) {
        std::printf("usage: c5send [--to NAME] [--name NAME] [--port PORT] [--channel N] FILE...\n");
        return 1;
    }
    for (const auto &f : find_sticks()) {
        if (port.empty() && f.status == FoundPort::Status::Stick) {
            port = f.port;
            break;
        }
    }
    if (port.empty()) {
        std::printf("no stick found\n");
        return 1;
    }
    Link link(port, std::string("C5 AirDrop ") + program_version());
    if (stick_log) {                            // the stick's own log, with its status lines
        link.log_sink = [](c5::link::LogLevel, std::string_view text) {
            std::printf("stick: %.*s\n", static_cast<int>(text.size()), text.data());
        };
    }
    try {
        link.open();
        if (stick_log) {
            link.set_log_level(c5::link::LogLevel::Info);
        }
        const std::string country = system_country();
        link.set_country(country);
        link.set_channel(channel ? static_cast<uint8_t>(channel) : channel_for_country(country));
    } catch (const LinkError &e) {
        std::printf("stick: %s\n", e.what());
        return 1;
    }
    TlsContext tls(data_dir() / "keys", name, false);
    Sender sender(link, tls, name);
    const auto t0 = Clock::now();
    auto secs = [&] { return std::chrono::duration<double>(Clock::now() - t0).count(); };

    std::printf("[%5.1f s] waking devices, looking for receivers\n", secs());
    std::mutex mu;
    Peer target;
    bool have = false;
    std::atomic<bool> stop{false};
    sender.discover(
        [&](const Peer &p) {
            std::lock_guard lock(mu);
            std::printf("[%5.1f s] %s (%s)\n", secs(), p.name.c_str(), p.model.c_str());
            if (!have && (to.empty() || p.name.find(to) != std::string::npos)) {
                target = p;
                have = true;
                stop = true;
            }
        },
        10s, stop);
    if (!have) {
        std::printf("no matching receiver found\n");
        return 1;
    }
    std::printf("[%5.1f s] asking %s\n", secs(), target.name.c_str());
    auto up_start = Clock::now();
    auto last = Clock::now();
    bool uploading = false;
    std::string error;
    const auto result = sender.send(
        target, files,
        [&](Sender::Phase phase, uint64_t done, uint64_t total) {
            if (phase == Sender::Phase::Uploading && !uploading) {
                uploading = true;               // the rate counts from the acceptance
                up_start = last = Clock::now();
                std::printf("[%5.1f s] accepted, uploading\n", secs());
            }
            if (phase == Sender::Phase::Uploading && Clock::now() - last > 2s) {
                last = Clock::now();
                const double s = std::chrono::duration<double>(last - up_start).count();
                std::printf("[%5.1f s] %.0f %% (%.1f MB, %.0f KB/s)\n", secs(), 100.0 * done / total,
                            done / 1e6, done / 1024.0 / s);
            }
        },
        error);
    const double s = std::chrono::duration<double>(Clock::now() - up_start).count();
    uint64_t total = 0;
    for (const auto &f : files) {
        total += std::filesystem::file_size(f);
    }
    switch (result) {
    case Sender::Result::Sent:
        std::printf("[%5.1f s] sent %.2f MB in %.1f s = %.0f KB/s\n", secs(), total / 1e6, s,
                    total / 1024.0 / s);
        return 0;
    case Sender::Result::Declined:
        std::printf("[%5.1f s] declined\n", secs());
        return 2;
    default:
        std::printf("[%5.1f s] failed: %s\n", secs(), error.c_str());
        return 1;
    }
}
