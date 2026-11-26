#include "settings.hpp"

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "paths.hpp"

namespace c5::pc {

std::string computer_name()
{
#ifdef _WIN32
    wchar_t buf[256];
    DWORD n = 256;
    if (!GetComputerNameExW(ComputerNamePhysicalDnsHostname, buf, &n) || n == 0) {
        return "C5 AirDrop";
    }
    const int len = WideCharToMultiByte(CP_UTF8, 0, buf, static_cast<int>(n), nullptr, 0,
                                        nullptr, nullptr);
    std::string s(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, buf, static_cast<int>(n), s.data(), len, nullptr, nullptr);
    return s;
#else
    char buf[256] = {};
    if (gethostname(buf, sizeof(buf) - 1) != 0 || !buf[0]) {
        return "C5 AirDrop";
    }
    return buf;
#endif
}

std::string shown_name(const Settings &s)
{
    return s.name.empty() ? computer_name() : s.name;
}

std::string system_country()
{
    std::string code;
#ifdef _WIN32
    wchar_t buf[16];
    if (GetUserDefaultGeoName(buf, 16) > 0) {
        for (const wchar_t *p = buf; *p; p++) {
            code += static_cast<char>(*p);
        }
    }
#else
    // "de_DE.UTF-8" -> "DE"
    for (const char *var : {"LC_ALL", "LC_CTYPE", "LANG"}) {
        const char *v = std::getenv(var);
        const char *us = v ? std::strchr(v, '_') : nullptr;
        if (us && std::isupper(static_cast<unsigned char>(us[1])) &&
            std::isupper(static_cast<unsigned char>(us[2]))) {
            code.assign(us + 1, 2);
            break;
        }
    }
#endif
    if (code.size() != 2 || !std::isupper(static_cast<unsigned char>(code[0])) ||
        !std::isupper(static_cast<unsigned char>(code[1]))) {
        return "DE";                            // numeric regions ("419") or none
    }
    return code;
}


Settings load_settings(const std::filesystem::path &file)
{
    Settings s;
    std::ifstream f(file);
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
        if (key == "name") {
            s.name = value;
        } else if (key == "download_dir") {
            s.download_dir = utf8_path(value);
        } else if (key == "stick") {
            s.stick = value;
        } else if (key == "paused") {
            s.paused = value == "1";
        } else if (key == "auto_accept") {
            s.auto_accept = value == "1";
        } else if (key == "originals") {
            s.originals = value == "1";
        } else if (key == "led" && (value == "0" || value == "1" || value == "2")) {
            s.led = static_cast<link::LedMode>(value[0] - '0');
        }
    }
    return s;
}

bool save_settings(const std::filesystem::path &file, const Settings &s)
{
    std::ofstream f(file, std::ios::binary | std::ios::trunc);
    f << "name=" << s.name << "\n"
      << "download_dir=" << path_utf8(s.download_dir) << "\n"
      << "stick=" << s.stick << "\n"
      << "paused=" << (s.paused ? "1" : "0") << "\n"
      << "auto_accept=" << (s.auto_accept ? "1" : "0") << "\n"
      << "originals=" << (s.originals ? "1" : "0") << "\n"
      << "led=" << static_cast<int>(s.led) << "\n";
    return static_cast<bool>(f);
}

uint8_t channel_for_country(std::string_view code)
{
    // Measured only for Germany (44). Channel 149 for the US and Canada is an assumption
    // until it is measured there (docs/plan.md, open facts).
    if (code == "US" || code == "CA") {
        return 149;
    }
    return 44;
}

}  // namespace c5::pc
