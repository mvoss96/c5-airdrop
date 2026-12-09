#include "update.hpp"

#include <windows.h>

#include <Velopack.hpp>

#include <chrono>
#include <memory>

#include "version.hpp"

namespace c5::pc::win {

using namespace std::chrono_literals;

namespace {

const char *kRepo = "https://github.com/mvoss96/c5-airdrop";

// Releases come from GitHub; C5AIRDROP_UPDATE_SOURCE (a folder or URL) replaces it for
// tests. GitHub works only while the repository is public: no token is shipped. A dev
// build also reads pre-releases, where the dev channel's releases are; Velopack takes
// only releases of the channel the program was installed from.
std::unique_ptr<Velopack::UpdateManager> manager()
{
    char source[1024];
    if (GetEnvironmentVariableA("C5AIRDROP_UPDATE_SOURCE", source, sizeof(source)) > 0) {
        return std::make_unique<Velopack::UpdateManager>(source);
    }
    return std::make_unique<Velopack::UpdateManager>(
        std::make_unique<Velopack::GithubSource>(kRepo, "", dev_build()));
}

}  // namespace

Updater::Updater(std::function<bool()> is_idle, std::function<void()> quit,
                 std::function<void(const std::string &)> log)
    : is_idle_(std::move(is_idle)), quit_(std::move(quit)), log_(std::move(log))
{
    thread_ = std::thread([this] { loop(); });
}

Updater::~Updater()
{
    stop_ = true;
    thread_.join();
}

bool Updater::wait(std::chrono::seconds s)
{
    for (auto end = std::chrono::steady_clock::now() + s; std::chrono::steady_clock::now() < end;) {
        if (stop_) {
            return false;
        }
        std::this_thread::sleep_for(500ms);
    }
    return !stop_;
}

void Updater::loop()
{
    // Let the program settle first; then check twice a day.
    for (auto delay = 30s; wait(delay); delay = 12h) {
        try {
            auto um = manager();
            const auto info = um->CheckForUpdates();
            if (!info) {
                continue;
            }
            const std::string version = info->TargetFullRelease.Version;
            log_("update: downloading " + version);
            um->DownloadUpdates(*info);
            while (!is_idle_()) {                 // never in the middle of a transfer
                if (!wait(5s)) {
                    return;
                }
            }
            log_("update: installing " + version + " and restarting");
            um->WaitExitThenApplyUpdates(*info, true, true);
            quit_();
            return;
        } catch (const std::exception &e) {
            // Also thrown for a build that was not installed by Velopack.
            log_(std::string("update: ") + e.what());
            if (std::string(e.what()).find("not installed") != std::string::npos) {
                return;
            }
        }
    }
}

}  // namespace c5::pc::win
