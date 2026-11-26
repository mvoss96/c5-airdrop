// Settings file: defaults, round trip with UTF-8, and malformed lines; the computer's name
// and region as defaults.
#include <filesystem>
#include <fstream>

#include "check.h"
#include "paths.hpp"
#include "settings.hpp"

using namespace c5::pc;
namespace fs = std::filesystem;

int main()
{
    const fs::path dir = fs::temp_directory_path() / "c5pc-tests" / "settings";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const fs::path file = dir / "settings.txt";

    const Settings missing = load_settings(file);        // no file: defaults
    CHECK(missing.name.empty());
    CHECK(missing.download_dir.empty());
    CHECK(missing.stick.empty());
    CHECK(!missing.paused);
    CHECK(!missing.auto_accept);
    CHECK(!missing.originals);
    CHECK(missing.led == c5::link::LedMode::Traffic);
    CHECK(shown_name(missing) == computer_name());        // the computer's name
    CHECK(!computer_name().empty());

    Settings s;
    s.name = "B\xc3\xbcro-PC";
    s.download_dir = utf8_path("C:/Users/x/Gr\xc3\xbc\xc3\x9f" "e");
    s.stick = "aa:bb:cc:00:11:22";
    s.paused = true;
    s.auto_accept = true;
    s.originals = true;
    s.led = c5::link::LedMode::Off;
    CHECK(save_settings(file, s));
    const Settings back = load_settings(file);
    CHECK(back.name == s.name);
    CHECK(shown_name(back) == s.name);
    CHECK(back.download_dir == s.download_dir);
    CHECK(back.stick == s.stick);
    CHECK(back.paused);
    CHECK(back.auto_accept);
    CHECK(back.originals);
    CHECK(back.led == c5::link::LedMode::Off);

    std::ofstream(file) << "garbage\nname=\ncountry=DE\nunknown=1\n";
    const Settings bad = load_settings(file);
    CHECK(bad.name.empty());                              // empty: the computer's name

    CHECK(system_country().size() == 2);
    CHECK_EQ(channel_for_country("DE"), 44);
    CHECK_EQ(channel_for_country("US"), 149);
    return check_summary("settings");
}
