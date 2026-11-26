#include "firmware.hpp"

#include <zlib.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>

#ifdef _WIN32
#include <windows.h>
#endif

namespace c5::pc {

namespace {

[[noreturn]] void fail(const std::string &what)
{
    throw std::runtime_error("firmware package: " + what);
}

std::vector<uint8_t> gunzip(const std::vector<uint8_t> &in)
{
    z_stream z = {};
    if (inflateInit2(&z, 16 + MAX_WBITS) != Z_OK) {   // 16: expect a gzip header
        fail("zlib init");
    }
    std::vector<uint8_t> out;
    uint8_t buf[64 * 1024];
    z.next_in = const_cast<uint8_t *>(in.data());
    z.avail_in = static_cast<uInt>(in.size());
    int r = Z_OK;
    while (r != Z_STREAM_END) {
        z.next_out = buf;
        z.avail_out = sizeof(buf);
        r = inflate(&z, Z_NO_FLUSH);
        if (r != Z_OK && r != Z_STREAM_END) {
            inflateEnd(&z);
            fail("not a gzip file");
        }
        out.insert(out.end(), buf, buf + (sizeof(buf) - z.avail_out));
    }
    inflateEnd(&z);
    return out;
}

// Regular files of a tar archive by name, without a leading "./".
std::map<std::string, std::vector<uint8_t>> untar(const std::vector<uint8_t> &tar)
{
    std::map<std::string, std::vector<uint8_t>> files;
    size_t pos = 0;
    while (pos + 512 <= tar.size() && tar[pos] != 0) {
        const char *h = reinterpret_cast<const char *>(&tar[pos]);
        std::string name(h, strnlen(h, 100));
        const std::string prefix(h + 345, strnlen(h + 345, 155));   // ustar long names
        if (!prefix.empty()) {
            name = prefix + "/" + name;
        }
        if (name.rfind("./", 0) == 0) {
            name.erase(0, 2);
        }
        const size_t size = std::strtoull(std::string(h + 124, 12).c_str(), nullptr, 8);
        const char type = h[156];
        pos += 512;
        if (pos + size > tar.size()) {
            fail("tar entry " + name + " cut off");
        }
        if (type == '0' || type == '\0') {
            files[name].assign(tar.begin() + pos, tar.begin() + pos + size);
        }
        pos += (size + 511) / 512 * 512;
    }
    return files;
}

// The text between the quotes after key's colon, starting at from.
std::string json_string(const std::string &json, const std::string &key, size_t from = 0)
{
    size_t k = json.find("\"" + key + "\"", from);
    if (k == std::string::npos) {
        fail("flasher_args.json has no " + key);
    }
    const size_t a = json.find('"', json.find(':', k) + 1);
    const size_t b = json.find('"', a + 1);
    return json.substr(a + 1, b - a - 1);
}

}  // namespace

FirmwarePackage load_firmware(const std::filesystem::path &tgz)
{
    std::ifstream f(tgz, std::ios::binary);
    if (!f) {
        fail("cannot open " + tgz.string());
    }
    const std::vector<uint8_t> raw((std::istreambuf_iterator<char>(f)),
                                   std::istreambuf_iterator<char>());
    auto files = untar(gunzip(raw));
    const auto text = [&](const std::string &name) {
        auto it = files.find(name);
        if (it == files.end()) {
            fail("no " + name);
        }
        return std::string(it->second.begin(), it->second.end());
    };

    FirmwarePackage pkg;
    const std::string version = text("VERSION");
    const char *v = version.c_str();
    for (int i = 0; i < 3; i++) {
        char *end = nullptr;
        pkg.version[i] = static_cast<uint8_t>(std::strtoul(v, &end, 10));
        if (end == v || (i < 2 && *end != '.')) {
            fail("bad VERSION");
        }
        v = end + 1;
    }

    // flasher_args.json: "flash_size": "4MB" and "flash_files" : { "0x2000" : "name", ... }
    const std::string args = text("flasher_args.json");
    pkg.flash_size = static_cast<uint32_t>(std::atoi(json_string(args, "flash_size").c_str())) *
                     1024 * 1024;
    const size_t open = args.find('{', args.find("\"flash_files\""));
    const size_t close = args.find('}', open);
    if (open == std::string::npos || close == std::string::npos || pkg.flash_size == 0) {
        fail("flasher_args.json not understood");
    }
    for (size_t p = args.find('"', open); p < close; ) {
        const size_t key_end = args.find('"', p + 1);
        const std::string offset = args.substr(p + 1, key_end - p - 1);
        const size_t a = args.find('"', key_end + 1);
        const size_t b = args.find('"', a + 1);
        const std::string name = args.substr(a + 1, b - a - 1);
        auto it = files.find(name);
        if (it == files.end()) {
            fail("no " + name);
        }
        pkg.parts.push_back({static_cast<uint32_t>(std::strtoul(offset.c_str(), nullptr, 16)),
                             name, std::move(it->second)});
        p = args.find('"', b + 1);
    }
    if (pkg.parts.empty()) {
        fail("flasher_args.json lists no files");
    }
    std::sort(pkg.parts.begin(), pkg.parts.end(),
              [](const auto &x, const auto &y) { return x.offset < y.offset; });
    return pkg;
}

std::filesystem::path bundled_firmware()
{
#ifdef _WIN32
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const std::filesystem::path dir = std::filesystem::path(exe).parent_path();
#else
    const std::filesystem::path dir = std::filesystem::read_symlink("/proc/self/exe").parent_path();
#endif
    const auto shipped = dir / "firmware" / "firmware.tgz";
    if (std::filesystem::exists(shipped)) {
        return shipped;
    }
    return C5PC_DEV_FIRMWARE;
}

std::string version_text(const std::array<uint8_t, 3> &v)
{
    return std::to_string(v[0]) + "." + std::to_string(v[1]) + "." + std::to_string(v[2]);
}

}  // namespace c5::pc
