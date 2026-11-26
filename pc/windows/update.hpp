// Self-update through Velopack: look for a new release, download it, and once nothing is
// being received, apply it and restart.
#pragma once
#include <atomic>
#include <chrono>
#include <functional>
#include <string>
#include <thread>

namespace c5::pc::win {

class Updater {
public:
    // is_idle: no transfer running; quit: end the program (the updater restarts it).
    Updater(std::function<bool()> is_idle, std::function<void()> quit,
            std::function<void(const std::string &)> log);
    ~Updater();                                 // stops checking

private:
    void loop();
    bool wait(std::chrono::seconds s);          // false once stopping

    std::function<bool()> is_idle_;
    std::function<void()> quit_;
    std::function<void(const std::string &)> log_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

}  // namespace c5::pc::win
