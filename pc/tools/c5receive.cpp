// Receive AirDrop files through the stick on the command line (milestone P2).
// Usage: c5receive [--name NAME] [--dir FOLDER] [--record FOLDER] [--port PORT] [--channel N]
//                  [--log]
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>

#include "paths.hpp"
#include "receiver.hpp"
#include "serial.hpp"
#include "version.hpp"

using namespace c5::pc;

namespace {

void print(const std::string &text)
{
    const std::time_t t = std::time(nullptr);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &t);
#else
    localtime_r(&t, &local);
#endif
    char stamp[16];
    std::strftime(stamp, sizeof(stamp), "%H:%M:%S", &local);
    std::printf("[%s] %s\n", stamp, text.c_str());
}

}  // namespace

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    ReceiverOptions opt;
    bool stick_log = false;                     // --log: with the stick's status lines
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--log") {
            stick_log = true;
        } else if (a == "--name" && i + 1 < argc) {
            opt.name = argv[++i];
        } else if (a == "--dir" && i + 1 < argc) {
            opt.download_dir = utf8_path(argv[++i]);
        } else if (a == "--record" && i + 1 < argc) {
            opt.record_dir = utf8_path(argv[++i]);
        } else if (a == "--port" && i + 1 < argc) {
            opt.stick = usb_serial_number(argv[++i]);     // serve this stick
        } else if (a == "--channel" && i + 1 < argc) {
            opt.channel = static_cast<uint8_t>(std::atoi(argv[++i]));
        }
    }
    Receiver r(opt);
    if (stick_log) {
        r.stick_log = c5::link::LogLevel::Info;
    }
    print(std::string("C5 AirDrop ") + program_version() + ", receiving as '" + opt.name + "'");
    r.log = print;
    r.on_devices = [](const std::vector<Device> &devices) {
        for (const Device &d : devices) {
            if (d.active) {
                print("ready: " + d.detail);
                return;
            }
        }
        print("waiting for the stick (" + std::to_string(devices.size()) + " other device(s))");
    };
    r.on_progress = [](const std::string &file, uint64_t done, uint64_t total, double kbs) {
        char line[256];
        std::snprintf(line, sizeof(line), "%s: %.0f %% (%.2f / %.2f MB), %.0f KB/s", file.c_str(),
                      total ? 100.0 * done / total : 0.0, done / 1e6, total / 1e6, kbs);
        print(line);
    };
    std::atomic<bool> stop{false};
    r.run(stop);
    return 0;
}
