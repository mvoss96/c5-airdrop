#include "paths.hpp"

#include <cstdlib>

#ifdef _WIN32
#include <windows.h>
#include <shlobj.h>
#endif

namespace c5::pc {

namespace fs = std::filesystem;

fs::path utf8_path(const std::string &s)
{
    return fs::path(std::u8string(s.begin(), s.end()));
}

std::string path_utf8(const fs::path &p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

#ifdef _WIN32

namespace {

fs::path known_folder(const KNOWNFOLDERID &id)
{
    PWSTR p = nullptr;
    fs::path out;
    if (SHGetKnownFolderPath(id, KF_FLAG_CREATE, nullptr, &p) == S_OK) {
        out = p;
    }
    CoTaskMemFree(p);
    return out;
}

}  // namespace

fs::path downloads_dir()
{
    return known_folder(FOLDERID_Downloads);
}

fs::path data_dir()
{
    const fs::path d = known_folder(FOLDERID_LocalAppData) / "C5 AirDrop";
    fs::create_directories(d);
    return d;
}

#else

namespace {

fs::path home()
{
    const char *h = std::getenv("HOME");
    return h ? fs::path(h) : fs::path("/tmp");
}

}  // namespace

fs::path downloads_dir()
{
    if (const char *x = std::getenv("XDG_DOWNLOAD_DIR")) {
        return x;
    }
    return home() / "Downloads";
}

fs::path data_dir()
{
    const char *x = std::getenv("XDG_DATA_HOME");
    const fs::path d = (x ? fs::path(x) : home() / ".local" / "share") / "c5-airdrop";
    fs::create_directories(d);
    return d;
}

#endif

}  // namespace c5::pc
