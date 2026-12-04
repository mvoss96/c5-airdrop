// Receiving AirDrop through the stick: finds the stick, keeps a session, and answers
// /Discover, /Ask and /Upload on each connection an Apple device opens (lessons.md,
// "AirDrop protocol: receiving"). One transfer at a time; further senders wait.
#pragma once
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <vector>

#include "link.hpp"
#include "plist.hpp"
#include "tls.hpp"

namespace c5::pc {

using Clock = std::chrono::steady_clock;

// What a sender asks to send.
struct AskInfo {
    std::string sender_name;                    // e.g. "Marcus iPhone 16"
    std::string sender_model;                   // e.g. "iPhone"
    struct File {
        std::string name;
        std::string type;                       // uniform type, e.g. "public.jpeg"
        uint64_t size = 0;
        bool directory = false;
    };
    std::vector<File> files;
    std::vector<std::string> items;             // links instead of files
    PlistData icon;                             // preview image (JPEG), may be empty
    uint64_t total_size() const;
};

struct ReceiverOptions {
    std::string name = "C5 AirDrop";            // shown on the Apple device
    std::filesystem::path download_dir;
    std::string country = "DE";
    uint8_t channel = 44;
    link::LedMode led = link::LedMode::Traffic;
    // USB serial number (the chip's MAC) of the stick to use; empty: the first found
    std::string stick;
    bool paused = false;                        // start paused, see Receiver::pause
    // Tell senders that HEVC and HEIF play here, so an iPhone sends videos and photos
    // unconverted; without it, it converts them to H.264 and JPEG.
    bool originals = false;
    // If set, each /Ask body and the first 256 KB of each /Upload body are saved here, as
    // test data (ask-N.bin, upload-N.bin).
    std::filesystem::path record_dir;
};

// One Espressif USB device on this PC.
struct Device {
    // Stick: answers as our firmware. Foreign: does not (other firmware, none, or still
    // starting). Busy: another program has the port open.
    enum class Kind { Stick, Foreign, Busy } kind = Kind::Foreign;
    std::string port;
    std::string serial;                         // USB serial number: the chip's MAC
    std::array<uint8_t, 3> firmware{};          // Stick only
    bool matches = true;                        // Stick: speaks our protocol version; else
                                                // only the firmware update is offered
    bool active = false;                        // the stick AirDrop runs on
    std::string detail;                         // active: "COM4, firmware 0.5.0, country DE, channel 44"
    bool operator==(const Device &) const = default;
};


class Receiver {
public:
    explicit Receiver(ReceiverOptions options);
    ~Receiver();

    // Set before run(). All are called from worker threads.
    std::function<void(const std::string &)> log;
    // The stick's own log lines up to this level go to log; Info adds its status lines.
    link::LogLevel stick_log = link::LogLevel::Warning;
    // A sender asks; return true to accept. May block while the user decides.
    std::function<bool(const AskInfo &)> on_ask;
    std::function<void(const std::string &file, uint64_t done, uint64_t total, double kbs)>
        on_progress;
    std::function<void(const std::vector<std::filesystem::path> &files, bool complete)>
        on_finished;
    // The Espressif devices changed: one was plugged in or out, answered differently, or
    // became the one in use.
    std::function<void(const std::vector<Device> &)> on_devices;

    // Find the stick and serve until stop is set; reconnects after unplugging.
    void run(const std::atomic<bool> &stop);
    // Pause: end the session and stop probing ports, e.g. so the firmware can be written;
    // returns once the ports are free. Resume with false; every port is probed again.
    void pause(bool on);
    std::vector<Device> devices() const;
    // Probe the device on port again, e.g. after its firmware was written or when a busy
    // port may have been released.
    void recheck(const std::string &port);
    // A sender is being asked, was accepted, or is uploading.
    bool busy();

    // Run fn with the stick's session, e.g. to send; false if no stick is connected. The
    // session is not replaced while fn runs; if the stick is lost, fn's calls fail.
    bool with_link(const std::function<void(Link &)> &fn);

    // The connected stick's LED setting, GPIO and polarity (link::kNoLedPin: none); -1 while
    // no stick is connected.
    int led_pin() const { return led_pin_; }
    // Store a new LED GPIO on the connected stick; sent from the receiver's thread.
    void set_led_pin(uint8_t pin)
    {
        if (led_pin_ >= 0) {
            led_pin_request_ = pin;
            led_pin_ = pin;
        }
    }

    // New settings: the name and folder apply from the next request; the LED mode at once;
    // country and channel when the stick is next connected.
    void reconfigure(ReceiverOptions options);
    ReceiverOptions options() const;

private:
    struct Probed {
        Device device;
        Clock::time_point at;                   // last probe
        int tries = 0;
        bool stale = false;                     // probe again (recheck())
    };
    void scan_loop(const std::atomic<bool> &stop);
    void scan();
    std::string wanted_port() const;
    void set_device(const Device &d);
    void notify();
    void park(bool &parked, const std::atomic<bool> &stop);
    void serve(Link &link, const std::atomic<bool> &stop);
    void apply_radio(Link &link);
    void handle(std::shared_ptr<Conn> conn, uint64_t number);
    void say(const std::string &text);

    std::shared_mutex link_mu_;                 // guards link_
    Link *link_ = nullptr;                      // the current session, while serving
    mutable std::mutex opt_mu_;                 // guards opt_
    ReceiverOptions opt_;
    std::unique_ptr<TlsContext> tls_;
    std::atomic<uint64_t> conn_count_{0};

    std::mutex mu_;
    std::condition_variable cv_;
    int workers_ = 0;                           // connection threads still running
    std::atomic<bool> paused_{false};
    std::atomic<int> led_pin_{-1};
    std::atomic<int> led_pin_request_{-1};      // -1: none waiting
    bool run_parked_ = false;                   // run() holds no port while paused
    bool scan_parked_ = false;                  // the scanner probes none while paused

    mutable std::mutex dev_mu_;                 // guards devices_ and active_port_
    std::vector<Probed> devices_;               // ordered by port
    std::map<std::string, Clock::time_point> seen_; // new ports, when they appeared
    bool scanned_ = false;                      // the first scan has run
    std::string active_port_;
    // One transfer at a time: a sender is being asked, was accepted (and has 30 s to
    // start its upload), or is uploading.
    enum class Turn { Free, Asking, Accepted, Uploading } turn_ = Turn::Free;
    std::chrono::steady_clock::time_point accepted_at_;
};

}  // namespace c5::pc
