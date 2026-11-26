// The program's window. Its first page sends files and folders: a list at the top, each
// entry with a × to remove it, links to add files or folders and to empty the list, and
// dropping on the window adds too; then the devices nearby as cards as they answer.
// Clicking one asks it and uploads, with the state in its card. The gear beside the title
// slides in the settings page (settings_window.hpp).
#pragma once
#include <windows.h>

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include <atomic>

#include "sender.hpp"
#include "settings_window.hpp"

namespace c5::pc::win {

// What the window does through the program, all on threads of the window's own: the
// program finds and sends through the stick, sendcheck plays it through without one.
struct SendHooks {
    // Look for devices until stop is set: connected(port) once the stick is there, found()
    // for each device that accepts files. False at once without a stick.
    std::function<bool(const std::function<void(const std::string &port)> &connected,
                       const std::function<void(const Peer &)> &found,
                       const std::atomic<bool> &stop)>
        discover;
    // Ask peer to accept files and upload them, progress(phase, done, total) in file bytes;
    // on Failed, error says why. False without a stick.
    std::function<bool(const Peer &peer, const std::vector<std::filesystem::path> &files,
                       const std::function<void(Sender::Phase, uint64_t, uint64_t)> &progress,
                       Sender::Result &result, std::string &error)>
        send;
    std::function<void(const std::string &)> log;
    std::function<bool()> paused;               // visibility paused: no stick session to send with
    std::function<void()> resume;               // ask the program to end the pause
    SettingsHooks settings;                     // for the settings page, called on the window's thread
};

// Open the window with files (or none, for the user to add), or bring it forward and add
// the files to its list unless it is sending; on the settings page if settings is set,
// else on the send page.
void open_send_window(const std::vector<std::filesystem::path> &files, const SendHooks &hooks,
                      bool settings = false);

}  // namespace c5::pc::win
