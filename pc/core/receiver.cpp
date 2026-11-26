#include "receiver.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <optional>
#include <thread>

#include "flasher.hpp"
#include "http.hpp"
#include "paths.hpp"
#include "upload.hpp"
#include "version.hpp"

namespace c5::pc {

uint64_t AskInfo::total_size() const
{
    uint64_t n = 0;
    for (const auto &f : files) {
        n += f.size;
    }
    return n;
}

namespace {

AskInfo parse_ask(const Plist &p)
{
    AskInfo a;
    if (const Plist *v = p.get("SenderComputerName"); v && v->str()) {
        a.sender_name = *v->str();
    }
    if (const Plist *v = p.get("SenderModelName"); v && v->str()) {
        a.sender_model = *v->str();
    }
    if (const Plist *v = p.get("FileIcon"); v && v->data()) {
        a.icon = *v->data();
    }
    if (const Plist *files = p.get("Files"); files && files->array()) {
        for (const Plist &f : *files->array()) {
            AskInfo::File file;
            if (const Plist *v = f.get("FileName"); v && v->str()) {
                file.name = *v->str();
            }
            if (const Plist *v = f.get("FileType"); v && v->str()) {
                file.type = *v->str();
            }
            if (const Plist *v = f.get("FileSize")) {
                file.size = static_cast<uint64_t>(v->integer().value_or(0));
            }
            if (const Plist *v = f.get("FileIsDirectory")) {
                file.directory = v->boolean().value_or(false);
            }
            a.files.push_back(std::move(file));
        }
    }
    if (const Plist *items = p.get("Items"); items && items->array()) {
        for (const Plist &i : *items->array()) {
            if (i.str()) {
                a.items.push_back(*i.str());
            }
        }
    }
    return a;
}

std::string mb(uint64_t n)
{
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.2f MB", n / 1e6);
    return buf;
}

}  // namespace

Receiver::Receiver(ReceiverOptions options) : opt_(std::move(options))
{
    if (opt_.download_dir.empty()) {
        opt_.download_dir = downloads_dir();
    }
    tls_ = std::make_unique<TlsContext>(data_dir() / "keys", opt_.name, true);
    paused_ = opt_.paused;
}

Receiver::~Receiver() = default;

bool Receiver::with_link(const std::function<void(Link &)> &fn)
{
    std::shared_lock lock(link_mu_);
    if (!link_ || !link_->active()) {
        return false;
    }
    fn(*link_);
    return true;
}

bool Receiver::busy()
{
    std::lock_guard lock(mu_);
    return turn_ != Turn::Free && !(turn_ == Turn::Accepted && Clock::now() - accepted_at_ > 30s);
}

void Receiver::say(const std::string &text)
{
    if (log) {
        log(text);
    }
}

// Wait while paused, telling pause() that this thread holds no port.
void Receiver::park(bool &parked, const std::atomic<bool> &stop)
{
    std::unique_lock lock(mu_);
    parked = true;
    cv_.notify_all();
    while (paused_ && !stop) {
        cv_.wait_for(lock, 200ms);
    }
    parked = false;
}

void Receiver::run(const std::atomic<bool> &stop)
{
    std::thread scanner([&] { scan_loop(stop); });
    while (!stop) {
        if (paused_) {
            park(run_parked_, stop);
            continue;
        }
        const std::string port = wanted_port();
        if (port.empty()) {
            std::this_thread::sleep_for(200ms);
            continue;
        }
        Link link(port, std::string("C5 AirDrop ") + program_version());
        link.log_sink = [this](link::LogLevel level, std::string_view text) {
            if (level <= stick_log) {
                say("stick: " + std::string(text));
            }
        };
        try {
            link.open();
            if (stick_log > link::LogLevel::Warning) {
                link.set_log_level(stick_log);
            }
            apply_radio(link);
            led_pin_request_ = -1;              // made for another stick, or none
            led_pin_ = link.led_pin();
            {
                std::unique_lock lock(link_mu_);
                link_ = &link;
            }
            serve(link, stop);
        } catch (const LinkError &e) {
            say(std::string("stick: ") + e.what());
        }
        link.close();                           // ends what with_link() still runs
        {
            std::unique_lock lock(link_mu_);
            link_ = nullptr;
        }
        led_pin_ = -1;
        {
            std::unique_lock lock(mu_);
            cv_.wait(lock, [&] { return workers_ == 0; });
        }
        say("stick on " + port + " closed" + (link.lost().empty() ? "" : ": " + link.lost()));
        {
            // Probed again by the scanner, as it may have been unplugged or changed.
            std::lock_guard lock(dev_mu_);
            active_port_.clear();
            for (Probed &p : devices_) {
                if (p.device.port == port) {
                    p.device.active = false;
                    p.device.detail.clear();
                    p.stale = true;
                    p.tries = 0;
                }
            }
        }
        if (!paused_) {
            notify();
        }
        std::this_thread::sleep_for(300ms);
    }
    scanner.join();
}

// Look for Espressif devices about once a second, apart from the session's.
void Receiver::scan_loop(const std::atomic<bool> &stop)
{
    while (!stop) {
        if (paused_) {
            park(scan_parked_, stop);
            continue;
        }
        scan();
        std::this_thread::sleep_for(1s);
    }
}

// Probing writes a handshake to the port, so it happens as rarely as possible: a new port
// once, 2 s after it appeared (a stick has started by then); a port marked by recheck()
// up to three times, 3 s apart, as a stick looks like a device without our firmware while
// it starts. Nothing else is probed again; the port list itself is only read.
void Receiver::scan()
{
    const auto ports = usb_serial_ports(kUsbVid, kUsbPid);
    const auto now = Clock::now();
    const auto present = [&](const std::string &port) {
        return std::find(ports.begin(), ports.end(), port) != ports.end();
    };
    std::vector<std::string> to_probe;
    bool changed = false;
    {
        std::lock_guard lock(dev_mu_);
        changed = std::erase_if(devices_, [&](const Probed &p) { return !present(p.device.port); }) > 0;
        std::erase_if(seen_, [&](const auto &kv) { return !present(kv.first); });
        for (const std::string &port : ports) {
            if (port == active_port_) {
                continue;
            }
            auto it = std::find_if(devices_.begin(), devices_.end(),
                                   [&](const Probed &p) { return p.device.port == port; });
            if (it == devices_.end()) {
                // ports present at the program's start are not new: probed at once
                const auto first = seen_.try_emplace(port, scanned_ ? now : now - 2s).first->second;
                if (now - first >= 2s) {
                    to_probe.push_back(port);
                }
            } else if (it->stale && (it->tries == 0 || now - it->at > 3s)) {
                to_probe.push_back(port);
            }
        }
    }
    for (const std::string &port : to_probe) {
        const FoundPort f = probe_port(port);
        Device d;
        d.port = port;
        d.serial = usb_serial_number(port);
        d.kind = f.status == FoundPort::Status::Stick  ? Device::Kind::Stick
                 : f.status == FoundPort::Status::Busy ? Device::Kind::Busy
                                                       : Device::Kind::Foreign;
        if (f.reply) {
            d.firmware = f.reply->firmware;
            d.matches = f.reply->accepted;
        }
        std::lock_guard lock(dev_mu_);
        if (paused_ || port == active_port_) {
            continue;                           // the probe ran into a pause or a session
        }
        auto it = std::find_if(devices_.begin(), devices_.end(),
                               [&](const Probed &p) { return p.device.port == port; });
        if (it == devices_.end()) {
            it = devices_.insert(std::upper_bound(devices_.begin(), devices_.end(), port,
                                                  [](const std::string &x, const Probed &p) {
                                                      return x < p.device.port;
                                                  }),
                                 Probed{d, now, 0});
            changed = true;
        } else if (!(it->device == d)) {
            it->device = d;
            changed = true;
        }
        it->at = Clock::now();
        it->tries++;
        // a rechecked device that does not answer yet may still be starting
        it->stale = it->stale && d.kind == Device::Kind::Foreign && it->tries < 3;
        seen_.erase(port);
    }
    scanned_ = true;
    if (changed && !paused_) {
        notify();
    }
}

// The stick to serve: the chosen one if it is plugged in; else the one in use, or the first
// found. A stick of another protocol version is never served: it would refuse the session
// on every try; the update is offered instead.
std::string Receiver::wanted_port() const
{
    const std::string chosen = options().stick;
    std::lock_guard lock(dev_mu_);
    std::string first;
    for (const Probed &p : devices_) {
        if (p.device.kind != Device::Kind::Stick || !p.device.matches || p.stale) {
            continue;                           // stale: the scanner may be probing it
        }
        if (!chosen.empty() && p.device.serial == chosen) {
            return p.device.port;
        }
        if (p.device.port == active_port_) {
            return active_port_;
        }
        if (first.empty()) {
            first = p.device.port;
        }
    }
    return first;
}

// Record d (the stick just connected) and report the list.
void Receiver::set_device(const Device &d)
{
    {
        std::lock_guard lock(dev_mu_);
        active_port_ = d.port;
        auto it = std::find_if(devices_.begin(), devices_.end(),
                               [&](const Probed &p) { return p.device.port == d.port; });
        if (it == devices_.end()) {
            devices_.insert(std::upper_bound(devices_.begin(), devices_.end(), d.port,
                                             [](const std::string &x, const Probed &p) {
                                                 return x < p.device.port;
                                             }),
                            Probed{d, Clock::now(), 0});
        } else {
            it->device = d;
            it->stale = false;
        }
    }
    notify();
}

std::vector<Device> Receiver::devices() const
{
    std::lock_guard lock(dev_mu_);
    std::vector<Device> out;
    for (const Probed &p : devices_) {
        out.push_back(p.device);
    }
    return out;
}

void Receiver::notify()
{
    if (on_devices) {
        on_devices(devices());
    }
}

void Receiver::pause(bool on)
{
    std::unique_lock lock(mu_);
    paused_ = on;
    cv_.notify_all();
    if (on) {
        cv_.wait(lock, [&] { return run_parked_ && scan_parked_; });
    }
}

void Receiver::recheck(const std::string &port)
{
    std::lock_guard lock(dev_mu_);
    for (Probed &p : devices_) {
        if (p.device.port == port) {
            p.stale = true;
            p.tries = 0;
        }
    }
}

// Set country and channel on a newly connected stick and report it.
void Receiver::apply_radio(Link &link)
{
    const ReceiverOptions o = options();
    link.set_country(o.country);
    link.set_channel(o.channel);
    const uint8_t channel = o.channel;
    const auto &r = link.reply();
    char info[112];
    std::snprintf(info, sizeof(info), "%s, firmware %u.%u.%u, country %s, channel %u",
                  link.port().c_str(), r.firmware[0], r.firmware[1], r.firmware[2],
                  o.country.c_str(), channel);
    say(std::string("stick on ") + info);
    Device d;
    d.kind = Device::Kind::Stick;
    d.port = link.port();
    d.serial = usb_serial_number(link.port());
    d.firmware = r.firmware;
    d.active = true;
    d.detail = info;
    set_device(d);
}

void Receiver::reconfigure(ReceiverOptions options)
{
    if (options.download_dir.empty()) {
        options.download_dir = downloads_dir();
    }
    std::lock_guard lock(opt_mu_);
    opt_ = std::move(options);
}

ReceiverOptions Receiver::options() const
{
    std::lock_guard lock(opt_mu_);
    return opt_;
}

void Receiver::serve(Link &link, const std::atomic<bool> &stop)
{
    std::optional<link::LedMode> led;           // as last set on the stick
    while (!stop && !paused_ && link.active() && wanted_port() == link.port()) {
        if (const link::LedMode want = options().led; want != led) {
            link.set_led(want);
            led = want;
        }
        if (const int pin = led_pin_request_.exchange(-1); pin >= 0) {
            link.set_led_pin(static_cast<uint8_t>(pin));
        }
        auto conn = link.accept(300ms);
        if (!conn) {
            continue;
        }
        const uint64_t number = ++conn_count_;
        {
            std::lock_guard lock(mu_);
            workers_++;
        }
        std::thread([this, conn, number] {
            try {
                handle(conn, number);
            } catch (const std::exception &e) {
                say("#" + std::to_string(number) + " error: " + e.what());
            } catch (...) {                     // e.g. from a callback; never end the program
                say("#" + std::to_string(number) + " error of unknown type");
            }
            std::lock_guard lock(mu_);
            workers_--;
            cv_.notify_all();
        }).detach();
    }
}

void Receiver::handle(std::shared_ptr<Conn> conn, uint64_t number)
{
    const std::string tag = "#" + std::to_string(number) + " ";
    const ReceiverOptions opt = options();      // settings as they are now
    TlsStream tls(*tls_, *conn, true);
    tls.handshake();
    Millis timeout = 60s;
    HttpReader http([&](uint8_t *b, size_t cap) { return tls.read(b, cap, timeout); });
    std::optional<HttpHead> head = http.read_head();

    // Read and drop the rest, so closing does not reset the link; until the peer closes,
    // max_s passes, or (until_next) the sender opens its next connection.
    auto drain = [&](std::chrono::milliseconds max, bool until_next) {
        const auto end = Clock::now() + max;
        uint8_t tmp[4096];
        while (Clock::now() < end && !(until_next && conn_count_ > number)) {
            try {
                if (tls.read(tmp, sizeof(tmp), 300ms) == 0) {
                    break;
                }
            } catch (const LinkTimeout &) {
            } catch (const LinkError &) {
                break;                          // the sender closed: the normal end
            }
        }
    };

    // The next request on this connection, within max, unless the sender opens its next
    // connection first.
    auto next_head = [&](std::chrono::milliseconds max) -> std::optional<HttpHead> {
        const auto end = Clock::now() + max;
        timeout = 300ms;
        while (Clock::now() < end && conn_count_ <= number) {
            try {
                auto h = http.read_head();
                timeout = 60s;
                return h;
            } catch (const LinkTimeout &) {
            } catch (const LinkError &) {
                break;                          // the sender closed
            }
        }
        return std::nullopt;
    };

    while (head) {
        const std::string path = head->path();
        say(tag + head->method() + " " + path + " (" + tls.version() + ")");
        http.begin_body(*head);
        std::optional<HttpHead> next;               // a further request on this connection
        if (path == "/Discover") {
            // What a Mac on macOS 27.2 answered, without SupportsAdjustmentBaseResources and
            // AssetBundleFormatVersion: those ask for edits and bundles saved apart, which
            // this receiver does not put together. Senders convert to formats outside it.
            const std::string profiles =
                R"({"3":{"VTMaxPlaybackLevel":186,"VTIsHardwareAccelerated":true,"VTMaxDecodeLevel":186},)"
                R"("1":{"VTMaxPlaybackLevel":186,"VTIsHardwareAccelerated":true,"VTMaxDecodeLevel":186},)"
                R"("4":{"VTMaxPlaybackLevel":186,"VTIsHardwareAccelerated":true,"VTMaxDecodeLevel":186},)"
                R"("2":{"VTMaxPlaybackLevel":186,"VTIsHardwareAccelerated":true,"VTMaxDecodeLevel":186}})";
            const std::string media =
                opt.originals
                    ? R"({"Version":3,"Codecs":{"hvc1":{"Profiles":{"VTIsHDRAllowedOnDevice":true,)"
                      R"("VTSupportedProfiles":[1,2,3,4],"VTDoViIsHardwareAccelerated":true,)"
                      R"("VTDoViSupportedLevels":["01","02","03","04","05","06","07","08","09"],)"
                      R"("VTPerProfileSupport":)" + profiles +
                      R"(,"VTDoViSupportedProfiles":["05","08"]}},)"
                      R"("CodecSupport":{"VTIsHDRAllowedOnDevice":true,"VTCodecSupportDict":{)"
                      R"("apcs":{"VTIsHardwareAccelerated":true},)"
                      R"("hvc1":{"VTIsHDRAllowedOnDevice":true,"VTPerProfileSupport":)" + profiles +
                      R"(,"VTSupportedProfiles":[1,2,3,4]},)"
                      R"("apcn":{"VTIsHardwareAccelerated":true},"apch":{"VTIsHardwareAccelerated":true},)"
                      R"("apco":{"VTIsHardwareAccelerated":true},"ap4x":{"VTIsHardwareAccelerated":true},)"
                      R"("ap4h":{"VTIsHardwareAccelerated":true}}}},)"
                      R"("ContainerFormats":{"public.heif-standard":{"HeifSubtypes":)"
                      R"(["public.avci","public.avif","public.heic","public.heics","public.heif"]}},)"
                      R"("Vendor":{"com.apple":{"LivePhotoFormatVersion":"1"}}})"
                    : R"({"Version":1})";
            tls.write(http_response(200, "OK", plist_write(PlistDict{
                {"ReceiverComputerName", opt.name},
                {"ReceiverMediaCapabilities", PlistData(media.begin(), media.end())},
                {"ReceiverModelName", "C5"},
            })));
            drain(500ms, false);
        } else if (path == "/Ask") {
            // A sender that holds back the final chunk only delays the answer by the timeout.
            std::vector<uint8_t> body;
            timeout = 3s;
            try {
                uint8_t tmp[16384];
                while (const size_t n = http.read_body(tmp, sizeof(tmp))) {
                    body.insert(body.end(), tmp, tmp + n);
                }
            } catch (const LinkTimeout &) {
                say(tag + "/Ask body incomplete, going on");
            }
            timeout = 60s;
            if (!opt.record_dir.empty()) {
                std::filesystem::create_directories(opt.record_dir);
                std::ofstream(opt.record_dir / ("ask-" + std::to_string(number) + ".bin"),
                              std::ios::binary)
                    .write(reinterpret_cast<const char *>(body.data()),
                           static_cast<std::streamsize>(body.size()));
            }
            const auto plist = plist_read(body);
            const AskInfo ask = plist ? parse_ask(*plist) : AskInfo{};
            say(tag + "from '" + ask.sender_name + "': " + std::to_string(ask.files.size()) +
                " file(s), " + mb(ask.total_size()));
            {
                // One transfer at a time. An accepted sender that has not started its upload
                // within 30 s gives up its turn.
                std::unique_lock lock(mu_);
                while (turn_ == Turn::Asking || turn_ == Turn::Uploading ||
                       (turn_ == Turn::Accepted && Clock::now() - accepted_at_ < 30s)) {
                    cv_.wait_for(lock, 1s);
                }
                turn_ = Turn::Asking;
            }
            bool accept = true;
            if (on_ask) {
                try {
                    accept = on_ask(ask);
                } catch (...) {                     // the user could not be asked
                    say(tag + "asking failed, declining");
                    accept = false;
                }
            }
            {
                std::lock_guard lock(mu_);
                turn_ = accept ? Turn::Accepted : Turn::Free;
                accepted_at_ = Clock::now();
                cv_.notify_all();
            }
            if (!accept) {
                say(tag + "declined");
                // What an iPhone answers when its user declines (lessons.md); a 403 left the
                // sending iPhone at "Waiting".
                const std::string no = "HTTP/1.1 401 Unauthorized\r\nContent-Length: 0\r\n"
                                       "Connection: keep-alive\r\n\r\n";
                tls.write({reinterpret_cast<const uint8_t *>(no.data()), no.size()});
                drain(1s, false);
            } else {
                tls.write(http_response(200, "OK", plist_write(PlistDict{
                    {"ReceiverComputerName", opt.name},
                    {"ReceiverModelName", "C5"},
                })));
                // iOS sends /Upload on a new connection; macOS and our own sender on this one.
                say(tag + "accepted, waiting for the upload");
                next = next_head(30s);
            }
        } else if (path == "/Upload") {
            if (head->header("expect").find("100-continue") != std::string::npos) {
                const std::string cont = "HTTP/1.1 100 Continue\r\n\r\n";
                tls.write({reinterpret_cast<const uint8_t *>(cont.data()), cont.size()});
            }
            {
                std::lock_guard lock(mu_);
                turn_ = Turn::Uploading;
            }
            UploadDecoder dec(opt.download_dir);
            const auto t0 = Clock::now();
            auto last = t0;
            uint64_t received = 0;
            uint8_t tmp[65536];
            std::ofstream record;
            if (!opt.record_dir.empty()) {
                std::filesystem::create_directories(opt.record_dir);
                record.open(opt.record_dir / ("upload-" + std::to_string(number) + ".bin"),
                            std::ios::binary);
            }
            try {
                while (const size_t n = http.read_body(tmp, sizeof(tmp))) {
                    if (record.is_open() && received < 256 * 1024) {
                        record.write(reinterpret_cast<const char *>(tmp),
                                     static_cast<std::streamsize>(std::min<uint64_t>(n, 256 * 1024 - received)));
                    }
                    received += n;
                    dec.feed({tmp, n});
                    // The archive trailer marks the end; the sender may never send the final
                    // empty HTTP chunk.
                    if (dec.done()) {
                        break;
                    }
                    const auto now = Clock::now();
                    if (now - last >= 500ms) {
                        last = now;
                        const double s = std::chrono::duration<double>(now - t0).count();
                        const double kbs = received / 1024.0 / s;
                        if (on_progress) {
                            on_progress(dec.current_name(), dec.current_size() - dec.current_left(),
                                        dec.current_size(), kbs);
                        }
                    }
                }
            } catch (const std::exception &e) {
                say(tag + "upload stopped: " + e.what());
            }
            const bool complete = dec.finish();
            const double s = std::chrono::duration<double>(Clock::now() - t0).count();
            char line[128];
            std::snprintf(line, sizeof(line), "upload %s: %llu bytes in %.1f s = %.0f KB/s",
                          complete ? "done" : "incomplete",
                          static_cast<unsigned long long>(received), s, received / 1024.0 / s);
            say(tag + line);
            for (const auto &f : dec.saved()) {
                say(tag + "saved " + path_utf8(f));
            }
            {
                std::lock_guard lock(mu_);
                turn_ = Turn::Free;
                cv_.notify_all();
            }
            if (on_finished) {
                on_finished(dec.saved(), complete);
            }
            if (complete) {
                tls.write(http_response(200, "OK", {}));
            }
        } else {
            tls.write(http_response(404, "Not Found", {}));
        }
        head = std::move(next);
    }
    tls.close();
}

}  // namespace c5::pc
