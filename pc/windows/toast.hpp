// Windows notifications (toasts) through C++/WinRT: the accept/decline question with a
// preview, a progress bar while receiving, and the result. The process must have joined
// the multi-threaded apartment (winrt::init_apartment) before any call.
#pragma once
#include <chrono>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace c5::pc::win {

// Give this process the app ID and make sure a Start menu shortcut to exe carries it, so
// Windows shows toasts of this program without a package.
void toast_setup(const std::wstring &app_id, const std::wstring &display_name,
                 const std::filesystem::path &exe,
                 std::function<void(const std::string &)> log);

// Ask the user; returns true for "accept". False after timeout or when dismissed.
bool toast_ask(const std::wstring &title, const std::wstring &detail,
               const std::filesystem::path &preview, std::chrono::seconds timeout);

// Offer something with two buttons; returns true for the first. False after timeout or
// when dismissed.
bool toast_offer(const std::wstring &title, const std::wstring &detail,
                 const std::wstring &accept_label, const std::wstring &decline_label,
                 std::chrono::seconds timeout);

// Show or update the progress toast of the running transfer.
void toast_progress(const std::wstring &title, const std::wstring &file, double fraction,
                    const std::wstring &status);

// Open path in a new Explorer window, or with select its folder with it selected. A new
// window, because asked to open a folder that is already open, Windows 11 brings that
// window to the front without switching to the folder's tab.
void open_in_explorer(const std::filesystem::path &path, bool select);

// Replace the progress toast with the result. Clicking it opens the folder holding items
// (all in one folder) with the first one selected.
void toast_done(const std::wstring &title, const std::wstring &detail,
                const std::vector<std::filesystem::path> &items);

}  // namespace c5::pc::win
