#include "firmware_fetch.hpp"

#include <windows.h>

#include <bcrypt.h>
#include <winhttp.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

#include "firmware.hpp"
#include "link_types.hpp"
#include "paths.hpp"
#include "version.hpp"

namespace c5::pc::win {

namespace fs = std::filesystem;

namespace {

const wchar_t *kHost = L"github.com";
// The release the firmware comes from: "firmware", or "firmware-dev" for a dev build.
std::wstring release_dir()
{
    return dev_build() ? L"/mvoss96/c5-airdrop/releases/download/firmware-dev/"
                       : L"/mvoss96/c5-airdrop/releases/download/firmware/";
}
constexpr size_t kMaxText = 4096;
constexpr size_t kMaxPackage = 16u << 20;

// The body of an HTTPS GET on kHost (redirects followed); nullopt unless status 200 and
// at most max bytes.
std::optional<std::string> https_get(const std::wstring &path, size_t max)
{
    std::optional<std::string> body;
    HINTERNET session = WinHttpOpen(L"C5 AirDrop", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET connect = session ? WinHttpConnect(session, kHost, INTERNET_DEFAULT_HTTPS_PORT, 0)
                                : nullptr;
    HINTERNET request = connect ? WinHttpOpenRequest(connect, L"GET", path.c_str(), nullptr,
                                                     WINHTTP_NO_REFERER,
                                                     WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                     WINHTTP_FLAG_SECURE)
                                : nullptr;
    DWORD status = 0, size = sizeof(status);
    if (request &&
        WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA,
                           0, 0, 0) &&
        WinHttpReceiveResponse(request, nullptr) &&
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &size,
                            WINHTTP_NO_HEADER_INDEX) &&
        status == 200) {
        std::string data;
        for (;;) {
            char buf[16384];
            DWORD got = 0;
            if (!WinHttpReadData(request, buf, sizeof(buf), &got)) {
                break;
            }
            if (got == 0) {
                body = std::move(data);
                break;
            }
            data.append(buf, got);
            if (data.size() > max) {
                break;
            }
        }
    }
    for (HINTERNET h : {request, connect, session}) {
        if (h) {
            WinHttpCloseHandle(h);
        }
    }
    return body;
}

std::optional<std::array<uint8_t, 3>> parse_version(const std::string &s)
{
    unsigned a, b, c;
    char end;
    if (std::sscanf(s.c_str(), "%u.%u.%u%c", &a, &b, &c, &end) != 3 || a > 255 || b > 255 ||
        c > 255) {
        return std::nullopt;
    }
    return std::array<uint8_t, 3>{static_cast<uint8_t>(a), static_cast<uint8_t>(b),
                                  static_cast<uint8_t>(c)};
}

std::string sha256_hex(const std::string &data)
{
    uint8_t md[32];
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
                   reinterpret_cast<PUCHAR>(const_cast<char *>(data.data())),
                   static_cast<ULONG>(data.size()), md, sizeof(md)) != 0) {
        return {};
    }
    std::string hex;
    for (uint8_t b : md) {
        char h[3];
        std::snprintf(h, sizeof(h), "%02x", b);
        hex += h;
    }
    return hex;
}

}  // namespace

fs::path downloaded_firmware()
{
    return data_dir() / "firmware.tgz";
}

std::optional<fs::path> fetch_newer_firmware(const std::array<uint8_t, 3> &have,
                                             const std::function<void(const std::string &)> &log)
{
    const auto text = https_get(release_dir() + L"firmware.txt", kMaxText);
    if (!text) {
        log("firmware release: firmware.txt not reachable");
        return std::nullopt;
    }
    std::istringstream in(*text);
    std::string key, value, announced, protocol, sum;
    while (in >> key >> value) {
        if (key == "version") {
            announced = value;
        } else if (key == "protocol") {
            protocol = value;
        } else if (key == "sha256") {
            sum = value;
        }
    }
    const auto version = parse_version(announced);
    if (!version || sum.size() != 64) {
        log("firmware release: firmware.txt not understood");
        return std::nullopt;
    }
    const std::string ours =
        std::to_string(link::kProtocolMajor) + "." + std::to_string(link::kProtocolMinor);
    if (protocol != ours || !(have < *version)) {
        return std::nullopt;                    // nothing newer that this program can talk to
    }
    log("firmware release: downloading " + announced);
    const auto package = https_get(release_dir() + L"firmware.tgz", kMaxPackage);
    if (!package || sha256_hex(*package) != sum) {
        log("firmware release: package missing or checksum wrong");
        return std::nullopt;
    }
    const fs::path part = downloaded_firmware().string() + ".part";
    {
        std::ofstream out(part, std::ios::binary);
        out.write(package->data(), static_cast<std::streamsize>(package->size()));
        if (!out) {
            log("firmware release: cannot write " + part.string());
            return std::nullopt;
        }
    }
    try {
        if (load_firmware(part).version != *version) {
            log("firmware release: package version differs from firmware.txt");
            fs::remove(part);
            return std::nullopt;
        }
        fs::rename(part, downloaded_firmware());
    } catch (const std::exception &e) {
        log(std::string("firmware release: ") + e.what());
        std::error_code ec;
        fs::remove(part, ec);
        return std::nullopt;
    }
    return downloaded_firmware();
}

}  // namespace c5::pc::win
