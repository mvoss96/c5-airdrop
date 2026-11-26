// Show the receiver's notifications without an Apple device, to check that Windows
// displays them. Usage: toastcheck [ask|progress|done|readme]   (default: ask)
// readme: the ask notification without the last preview picture, removed after 6 s, for
// the README's picture.
#include <windows.h>

#include <winrt/base.h>

#include <cstdio>
#include <string>
#include <thread>

#include "lang.hpp"
#include "paths.hpp"
#include "toast.hpp"

using namespace c5::pc;

int main(int argc, char **argv)
{
    winrt::init_apartment();
    const std::string what = argc > 1 ? argv[1] : "ask";
    // The shortcut points to the program next to this one, as the program sets it up.
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    win::toast_setup(L"velopack.C5AirDrop", L"C5 AirDrop",
                     std::filesystem::path(self).parent_path() / "c5airdrop.exe",
                     [](const std::string &s) { std::printf("%s\n", s.c_str()); });
    if (what == "ask" || what == "readme") {
        const auto preview = data_dir() / "preview.jpg";
        const bool readme = what == "readme";
        const bool ok = win::toast_ask(
            win::fmt(win::tr(L"{0} wants to send something"), L"Anna's iPhone"),
            L"IMG_0413.MOV · 48 MB",
            !readme && std::filesystem::exists(preview) ? preview : std::filesystem::path(),
            std::chrono::seconds(readme ? 6 : 60));
        std::printf("answer: %s\n", ok ? "accept" : "decline or no answer");
    } else if (what == "progress") {
        for (int i = 0; i <= 10; i++) {
            win::toast_progress(win::fmt(win::tr(L"Receiving from {0}"), L"Anna's iPhone"),
                                L"IMG_0413.MOV", i / 10.0, std::to_wstring(i * 10) + L" %");
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
    } else {
        win::toast_done(win::fmt(win::tr(L"Saved to {0}"), L"Downloads"), L"IMG_0413.MOV",
                        {downloads_dir() / "IMG_0413.MOV"});
        std::this_thread::sleep_for(std::chrono::seconds(10));
    }
    return 0;
}
