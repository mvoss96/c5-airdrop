#include "sender.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <thread>

#include "http.hpp"
#include "paths.hpp"
#include "plist.hpp"
#include "upload.hpp"

namespace c5::pc {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {

constexpr uint16_t kAirDropPort = 8770;

std::string hex(const link::Mac &mac, const char *sep)
{
    std::string s;
    char b[4];
    for (size_t i = 0; i < mac.size(); i++) {
        std::snprintf(b, sizeof(b), "%02x", mac[i]);
        s += (i ? sep : "") + std::string(b);
    }
    return s;
}

// "[fe80::...]" for the Host header.
std::string host_header(const link::Ipv6 &a)
{
    char buf[64];
    std::snprintf(buf, sizeof(buf), "[fe80::%x:%x:%x:%x]:%u", a[8] << 8 | a[9], a[10] << 8 | a[11],
                  a[12] << 8 | a[13], a[14] << 8 | a[15], kAirDropPort);
    return buf;
}

std::string new_transfer_id()
{
    std::random_device rd;
    char buf[40];
    std::snprintf(buf, sizeof(buf), "%08X-%04X-4%03X-%04X-%04X%08X", rd(), rd() & 0xffff,
                  rd() & 0xfff, (rd() & 0x3fff) | 0x8000, rd() & 0xffff, rd());
    return buf;
}

// One HTTPS connection to a device through the stick.
struct Connection {
    std::shared_ptr<Conn> conn;
    std::unique_ptr<TlsStream> tls;
    Millis timeout{10s};
    std::unique_ptr<HttpReader> reader;

    Connection(Link &link, const TlsContext &ctx, const link::Ipv6 &addr)
    {
        conn = link.connect(addr, kAirDropPort, 5s);
        tls = std::make_unique<TlsStream>(ctx, *conn, false);
        tls->handshake(10s);
        reader = std::make_unique<HttpReader>(
            [this](uint8_t *b, size_t cap) { return tls->read(b, cap, timeout); });
    }
    ~Connection()
    {
        tls->close();
    }

    void write(const std::string &s)
    {
        tls->write({reinterpret_cast<const uint8_t *>(s.data()), s.size()});
    }

    // The request head; a body of known length follows, or chunks if length < 0.
    void head(const std::string &path, const std::string &host, long long length,
              const std::string &extra = {})
    {
        write("POST " + path + " HTTP/1.1\r\nHost: " + host +
              "\r\nUser-Agent: AirDrop/1.0\r\nAccept-Encoding: identity\r\n"
              "Connection: keep-alive\r\n" + extra +
              (length >= 0 ? "Content-Length: " + std::to_string(length) + "\r\n"
                           : std::string("Transfer-Encoding: chunked\r\n")) +
              "\r\n");
    }

    // The response's status and body, waiting up to wait for it.
    std::pair<int, std::vector<uint8_t>> response(Millis wait)
    {
        timeout = wait;
        auto h = reader->read_head();
        if (!h) {
            throw HttpError("connection closed before the answer");
        }
        reader->begin_body(*h);
        return {h->status(), reader->read_all_body()};
    }
};

}  // namespace

link::Ipv6 link_local(const link::Mac &mac)
{
    return {0xfe, 0x80, 0, 0, 0, 0, 0, 0, static_cast<uint8_t>(mac[0] ^ 0x02), mac[1], mac[2],
            0xff, 0xfe, mac[3], mac[4], mac[5]};
}

std::string uniform_type(const fs::path &file)
{
    static const std::map<std::string, std::string> types = {
        {".jpg", "public.jpeg"},  {".jpeg", "public.jpeg"},
        {".png", "public.png"},   {".heic", "public.heic"},
        {".gif", "com.compuserve.gif"},
        {".mov", "com.apple.quicktime-movie"}, {".mp4", "public.mpeg-4"},
        {".pdf", "com.adobe.pdf"}, {".txt", "public.plain-text"},
        {".zip", "public.zip-archive"},
    };
    std::string ext = path_utf8(file.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    auto it = types.find(ext);
    return it == types.end() ? "public.data" : it->second;
}

namespace {

// Visit what a folder holds, recursively: folders and regular files, with their paths
// relative to it, '/'-separated. Windows' Thumbs.db and desktop.ini are left out.
void walk(const fs::path &dir,
          const std::function<void(const fs::path &, const std::string &, bool directory)> &visit)
{
    for (const auto &e : fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied)) {
        const std::string name = path_utf8(e.path().filename());
        if (name == "Thumbs.db" || name == "desktop.ini") {
            continue;
        }
        std::string rel = path_utf8(e.path().lexically_relative(dir));
        std::replace(rel.begin(), rel.end(), '\\', '/');
        if (e.is_directory()) {
            visit(e.path(), rel, true);
        } else if (e.is_regular_file()) {
            visit(e.path(), rel, false);
        }
    }
}

// When a file or folder was last changed, in seconds since 1970; 0 if unknown. The
// receiver gives the received copy this time.
uint64_t unix_mtime(const fs::path &path)
{
    std::error_code ec;
    const auto t = fs::last_write_time(path, ec);
    if (ec) {
        return 0;
    }
    // file_clock::to_sys is missing in MSVC's library; going through "now" is accurate to
    // well under a second
    const auto sys = std::chrono::system_clock::now() +
                     std::chrono::duration_cast<std::chrono::system_clock::duration>(
                         t - fs::file_time_type::clock::now());
    const auto s = std::chrono::duration_cast<std::chrono::seconds>(sys.time_since_epoch()).count();
    return s > 0 ? static_cast<uint64_t>(s) : 0;
}

}  // namespace

uint64_t send_size(const fs::path &path)
{
    std::error_code ec;
    if (!fs::is_directory(path, ec)) {
        const uint64_t size = fs::file_size(path, ec);
        return ec ? 0 : size;
    }
    uint64_t total = 0;
    try {
        walk(path, [&](const fs::path &p, const std::string &, bool directory) {
            if (!directory) {
                std::error_code e;
                const uint64_t size = fs::file_size(p, e);
                total += e ? 0 : size;
            }
        });
    } catch (const fs::filesystem_error &) {
        // an unreadable part counts as empty
    }
    return total;
}

Sender::Sender(Link &link, const TlsContext &tls, std::string name)
    : link_(link), tls_(tls), name_(std::move(name)), sender_id_(hex(link.reply().awdl_mac, ""))
{
}

void Sender::discover(const std::function<void(const Peer &)> &found, Millis duration,
                      const std::atomic<bool> &stop)
{
    // Every device gets its own thread and connection, so one that does not answer delays
    // nobody (lessons.md). Devices announce themselves for about 25 s after a wake.
    // A lost session (stick unplugged) ends the search; the exception must not leave this
    // function while workers still run.
    auto wake = [this] {
        try {
            link_.wake();
            return true;
        } catch (const LinkError &) {
            return false;
        }
    };
    if (!wake()) {
        return;
    }
    const auto end = Clock::now() + duration;
    auto next_wake = Clock::now() + 20s;
    std::set<link::Mac> asked;
    std::vector<std::thread> workers;
    std::vector<std::pair<link::Ipv6, std::shared_ptr<std::atomic<bool>>>> attempts;
    while (Clock::now() < end && !stop && link_.active()) {
        if (Clock::now() > next_wake) {
            if (!wake()) {
                break;
            }
            next_wake = Clock::now() + 20s;
        }
        for (const auto &r : link_.receivers()) {
            if (!asked.insert(r.mac).second) {
                continue;
            }
            const link::Ipv6 addr = link_local(r.mac);
            auto finished = std::make_shared<std::atomic<bool>>(false);
            attempts.emplace_back(addr, finished);
            workers.emplace_back([this, mac = r.mac, addr, finished, &found] {
                try {
                    Connection c(link_, tls_, addr);
                    const auto body = plist_write(PlistDict{});
                    c.head("/Discover", host_header(addr), static_cast<long long>(body.size()),
                           "Content-Type: application/octet-stream\r\n");
                    c.tls->write(body);
                    const auto [status, answer] = c.response(10s);
                    const auto p = status == 200 ? plist_read(answer) : std::nullopt;
                    const Plist *name = p ? p->get("ReceiverComputerName") : nullptr;
                    if (name && name->str()) {
                        Peer peer{mac, *name->str(), ""};
                        if (const Plist *m = p->get("ReceiverModelName"); m && m->str()) {
                            peer.model = *m->str();
                        }
                        found(peer);
                    }
                } catch (const std::exception &) {
                    // not reachable or not accepting files from us
                }
                *finished = true;
            });
        }
        std::this_thread::sleep_for(100ms);
    }
    // The search is over: end the attempts still waiting for a device that does not
    // answer, instead of waiting for their time limits (connect 5 s, TLS 10 s). Repeated,
    // since an attempt may only now open its connection.
    for (bool waiting = true; waiting;) {
        waiting = false;
        for (const auto &[addr, finished] : attempts) {
            if (!*finished) {
                link_.abort_to(addr);
                waiting = true;
            }
        }
        if (waiting) {
            std::this_thread::sleep_for(50ms);
        }
    }
    for (auto &t : workers) {
        t.join();
    }
}

Sender::Result Sender::send(const Peer &peer, const std::vector<fs::path> &files,
                            const std::function<void(Phase, uint64_t, uint64_t)> &progress,
                            std::string &error)
{
    try {
        const link::Ipv6 addr = link_local(peer.mac);
        const std::string transfer_id = new_transfer_id();
        uint64_t total = 0;
        PlistArray entries;
        for (const fs::path &f : files) {
            const bool directory = fs::is_directory(f);
            const uint64_t size = send_size(f);
            total += size;
            const std::string name = path_utf8(f.filename());
            entries.push_back(PlistDict{
                {"FileName", name},
                {"FileType", directory ? std::string("public.folder") : uniform_type(f)},
                {"FileSize", static_cast<int64_t>(size)},
                {"FileBomPath", "./" + name},
                {"FileIsDirectory", directory},
                {"ShouldConvertMediaFormats", false},
            });
        }
        // iOS ignores an /Ask without SenderRecordData but does not check its content; a
        // real value is Apple-signed identity data of a person (lessons.md).
        const auto ask = plist_write(PlistDict{
            {"TransferID", PlistDict{{"id", transfer_id}}},
            {"TransferType", PlistDict{{"files", PlistDict{}}}},
            {"SenderID", sender_id_},
            {"BundleID", "com.apple.finder"},
            {"SenderComputerName", name_},
            {"SenderModelName", "C5"},
            {"Items", PlistArray{}},
            {"Files", std::move(entries)},
            {"ConvertMediaFormats", false},
            {"SenderRecordData", PlistData{}},
        });
        progress(Phase::Asking, 0, total);
        Connection c(link_, tls_, addr);
        c.head("/Ask", host_header(addr), static_cast<long long>(ask.size()),
               "Content-Type: application/octet-stream\r\n");
        c.tls->write(ask);
        // answered only when someone taps Accept or Decline
        const auto [status, answer] = c.response(120s);
        if (status == 401 || status == 403) {
            return Result::Declined;
        }
        if (status != 200) {
            error = "/Ask answered " + std::to_string(status);
            return Result::Failed;
        }

        // /Upload on the same connection (lessons.md), chunked
        c.head("/Upload", host_header(addr), -1,
               "Content-Type: application/x-dvzip\r\nTotalBytes: " + std::to_string(total) +
                   "\r\nTransferID: " + transfer_id + "\r\n");
        // Each record as one HTTP chunk, written at once: three writes made three TLS records
        // and USB frames, and sending was about 10 % slower than the Python sender.
        std::vector<uint8_t> chunk;
        DvZipWriter dv([&](std::span<const uint8_t> rec) {
            char size[16];
            const int n = std::snprintf(size, sizeof(size), "%zx\r\n", rec.size());
            chunk.assign(size, size + n);
            chunk.insert(chunk.end(), rec.begin(), rec.end());
            chunk.push_back('\r');
            chunk.push_back('\n');
            c.tls->write(chunk);
        });
        uint64_t done = 0;
        uint32_t ino = 1;
        std::vector<uint8_t> buf(64 * 1024);
        const auto add_file = [&](const fs::path &f, const std::string &name) {
            dv.write(cpio_odc_header(name, 0100644, fs::file_size(f), ino++, unix_mtime(f)));
            std::ifstream in(f, std::ios::binary);
            while (in) {
                in.read(reinterpret_cast<char *>(buf.data()), static_cast<std::streamsize>(buf.size()));
                const size_t n = static_cast<size_t>(in.gcount());
                if (!n) {
                    break;
                }
                dv.write({buf.data(), n});
                done += n;
                progress(Phase::Uploading, done, total);
            }
        };
        // A folder goes as its own entry, then everything in it under its name, as an
        // iPhone sends a Live Photo's .pvt folder.
        for (const fs::path &f : files) {
            const std::string name = "./" + path_utf8(f.filename());
            if (!fs::is_directory(f)) {
                add_file(f, name);
                continue;
            }
            dv.write(cpio_odc_header(name, 040755, 0, ino++, unix_mtime(f)));
            walk(f, [&](const fs::path &p, const std::string &rel, bool directory) {
                if (directory) {
                    dv.write(cpio_odc_header(name + "/" + rel, 040755, 0, ino++, unix_mtime(p)));
                } else {
                    add_file(p, name + "/" + rel);
                }
            });
        }
        dv.write(cpio_odc_header("TRAILER!!!", 0, 0, 0));
        dv.finish();
        c.write("0\r\n\r\n");
        const auto [upload_status, upload_answer] = c.response(60s);
        if (upload_status != 200) {
            error = "/Upload answered " + std::to_string(upload_status);
            return Result::Failed;
        }
        return Result::Sent;
    } catch (const std::exception &e) {
        error = e.what();
        return Result::Failed;
    }
}

}  // namespace c5::pc
