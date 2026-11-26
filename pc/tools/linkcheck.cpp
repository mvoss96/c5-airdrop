// Protocol scenarios of milestone P1: the C++ link against a stick with the test build
// (echo service on [::1]:7), plus noticing an unplugged and replugged stick.
// Usage: linkcheck [PORT] [SCENARIO ...]; "replug" runs only when named.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "link.hpp"
#include "link_session.hpp"

using namespace c5;
using namespace c5::pc;
using Clock = std::chrono::steady_clock;
using link::MsgType;
using link::StatKey;

namespace {

const link::Ipv6 kLoopback = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
constexpr uint16_t kEcho = 7;
int g_failed = 0;

void report(const char *name, bool ok, const std::string &detail)
{
    std::printf("%s  %-18s %s\n", ok ? "PASS" : "FAIL", name, detail.c_str());
    g_failed += ok ? 0 : 1;
}

std::string fmt(const char *f, auto... args)
{
    char buf[512];
    std::snprintf(buf, sizeof(buf), f, args...);
    return buf;
}

double ms_since(Clock::time_point t0)
{
    return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

void sleep_ms(int ms)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

std::vector<uint8_t> random_bytes(size_t n)
{
    std::mt19937 rng(12345);
    std::vector<uint8_t> v(n);
    for (auto &b : v) {
        b = static_cast<uint8_t>(rng());
    }
    return v;
}

// Send size bytes through the echo service and read them back; returns seconds.
// Sends 16 KB at a time and reads in between: the stick's connection task cannot fetch
// the echo while it waits to write into the echo socket.
double echo_round_trip(Conn &c, size_t size)
{
    const auto data = random_bytes(size);
    std::vector<uint8_t> got;
    const auto t0 = Clock::now();
    size_t sent = 0;
    while (sent < size || got.size() < size) {
        if (sent < size) {
            const size_t n = std::min<size_t>(16 * 1024, size - sent);
            c.send({data.data() + sent, n});
            sent += n;
        }
        try {
            const auto part = c.recv(sent < size ? 1ms : 5000ms);
            if (part.empty()) {
                break;
            }
            got.insert(got.end(), part.begin(), part.end());
        } catch (const LinkError &) {
            if (sent >= size || c.closed()) {
                throw;
            }
        }
    }
    const double s = ms_since(t0) / 1000;
    if (got != data) {
        throw LinkError("echo returned different bytes");
    }
    return s;
}

// ---- scenarios -------------------------------------------------------------------------

void s_find(const std::string &port)
{
    const auto found = find_sticks();
    std::string list;
    bool ok = false;
    for (const auto &f : found) {
        const char *st = f.status == FoundPort::Status::Stick  ? "stick"
                         : f.status == FoundPort::Status::Busy ? "busy"
                                                               : "unknown";
        list += f.port + "=" + st + " ";
        ok |= f.port == port && f.status == FoundPort::Status::Stick;
    }
    report("find", ok, list);
}

void s_handshake(const std::string &port)
{
    Link l(port, "linkcheck");
    const auto t0 = Clock::now();
    const auto r = l.open();
    const auto &m = r.awdl_mac;
    report("handshake", r.accepted,
           fmt("%.1f ms, protocol %u.%u, firmware %u.%u.%u, flash %u MB, rev %u, "
               "mac %02x:%02x:%02x:%02x:%02x:%02x",
               ms_since(t0), r.major, r.minor, r.firmware[0], r.firmware[1], r.firmware[2],
               r.flash_mb, r.chip_revision, m[0], m[1], m[2], m[3], m[4], m[5]));
}

void s_sign_of_life(const std::string &port)
{
    Link l(port, "linkcheck");
    l.open();
    const uint32_t before = l.stats()[StatKey::FramesRx];
    sleep_ms(5000);                             // only pings keep the session alive
    const uint32_t after = l.stats()[StatKey::FramesRx];
    double best = 1e9;
    for (int i = 0; i < 10; i++) {
        best = std::min(best, l.ping());
    }
    report("sign of life", l.active() && after > before + 3,
           fmt("%u frames from the PC in 5 s idle, ping %.2f ms", after - before, best));
}

void s_settings(const std::string &port)
{
    Link l(port, "linkcheck");
    l.open();
    const std::string old = value_text(l.get(link::SettingKey::Country));
    const uint8_t de[] = {'D', 'E'}, lower[] = {'d', 'e'};
    const auto ok_set = l.set(link::SettingKey::Country, de);
    const auto bad = l.set(link::SettingKey::Country, lower);
    const std::string now = value_text(l.get(link::SettingKey::Country));
    report("settings",
           ok_set.result == link::SettingResult::Ok &&
               bad.result == link::SettingResult::BadValue && now == "DE",
           "before '" + old + "', set DE ok, set de refused, now '" + now + "'");
}

void s_stats(const std::string &port)
{
    Link l(port, "linkcheck");
    l.open();
    auto st = l.stats();
    report("stats", st.count(StatKey::HeapFree) && st.count(StatKey::UptimeMs),
           fmt("%zu values, heap free %u, uptime %u s", st.size(), st[StatKey::HeapFree],
               st[StatKey::UptimeMs] / 1000));
}

void s_log(const std::string &port)
{
    Link l(port, "linkcheck");
    std::mutex mu;
    std::vector<std::pair<link::LogLevel, std::string>> lines;
    l.log_sink = [&](link::LogLevel level, std::string_view text) {
        std::lock_guard lock(mu);
        lines.emplace_back(level, std::string(text));
    };
    l.open();
    l.set_log_level(link::LogLevel::Info);
    sleep_ms(2500);                             // the status lines come every 2 s
    l.set_log_level(link::LogLevel::Warning);
    sleep_ms(200);
    size_t info = 0, mark;
    std::string sample;
    {
        std::lock_guard lock(mu);
        for (const auto &[level, text] : lines) {
            if (level == link::LogLevel::Info) {
                info++;
                sample = sample.empty() ? text.substr(0, 60) : sample;
            }
        }
        mark = lines.size();
    }
    sleep_ms(2500);
    bool quiet = true;
    {
        std::lock_guard lock(mu);
        for (size_t i = mark; i < lines.size(); i++) {
            quiet &= lines[i].first <= link::LogLevel::Warning;
        }
    }
    report("log", info > 0 && quiet, fmt("%zu info lines, e.g. '%s'", info, sample.c_str()));
}

void s_corrupted(const std::string &port)
{
    Link l(port, "linkcheck");
    l.open();
    uint8_t f[link::kFrameMax];
    const size_t n = link::frame_encode(MsgType::Ping, nullptr, 0, f);
    f[2] ^= 0x01;                               // wrong CRC
    l.send_raw({f, n});
    const auto pe = l.wait_for(MsgType::ProtocolError);
    link::ProtocolError e;
    link::decode(pe.data(), pe.size(), e);
    l.set_active_for_test(false);               // the stick ended the session
    const uint64_t pongs = l.pongs();
    l.send_frame(MsgType::Ping, {}, true);      // without a new Hello: no answer expected
    sleep_ms(500);
    const bool silent = l.pongs() == pongs;
    const auto r = l.hello();
    report("corrupted frame",
           e.kind == link::ProtocolErrorKind::CorruptedFrame && silent && r.accepted,
           "stick answered CorruptedFrame, ignored a ping until the new handshake");
}

void s_echo(const std::string &port)
{
    Link l(port, "linkcheck");
    l.open();
    auto t0 = Clock::now();
    auto c = l.connect(kLoopback, kEcho);
    const double t_conn = ms_since(t0);
    const double small = echo_round_trip(*c, 1000);
    const size_t size = 64 * 1024;              // correctness; speed has its own scenario
    const double big = echo_round_trip(*c, size);
    c->done();
    const bool end = c->recv(3s).empty();
    sleep_ms(200);
    auto st = l.stats(0x0a);
    report("echo", end && st[StatKey::ConnsOpen] == 0,
           fmt("connect %.0f ms, 1 KB round trip %.0f ms, 64 KB each way in %.2f s",
               t_conn, small * 1000, big));
}

// PC to stick through the discard service, stick to PC from the source service.
void s_speed(const std::string &port)
{
    Link l(port, "linkcheck");
    l.open();
    const size_t size = 2 * 1024 * 1024;
    auto c = l.connect(kLoopback, 9);
    auto t0 = Clock::now();
    c->send(std::vector<uint8_t>(size), 30s);
    c->done();
    c->recv(10s);                               // Done back: the stick has taken it all
    const double up = ms_since(t0) / 1000;
    c = l.connect(kLoopback, 19);
    size_t got = 0;
    t0 = Clock::now();
    while (ms_since(t0) < 3000) {
        got += c->recv(2s).size();
    }
    const double down = ms_since(t0) / 1000;
    c->abort();
    auto st = l.stats(0x0a);
    report("speed", true,
           fmt("PC to stick %.0f KB/s, stick to PC %.0f KB/s, heap min %u, USB timeouts %u",
               size / up / 1024, got / down / 1024, st[StatKey::HeapMin],
               st[StatKey::UsbTimeouts]));
}

void s_credit_exhausted(const std::string &port)
{
    Link l(port, "linkcheck");
    l.open();
    auto c = l.connect(kLoopback, kEcho);
    sleep_ms(100);
    // The stick grants kRxWindow. Less than a quarter is not granted back yet; then one
    // message that ignores the credit left.
    const uint32_t granted = link::kRxWindow;
    const uint32_t first = granted / 4 - 1;
    uint8_t payload[link::kMaxPayload];
    const auto zeros = std::vector<uint8_t>(granted, 0);
    l.send_frame(MsgType::Data,
                 {payload, link::encode(link::Data{c->id(), zeros.data(), first}, payload)});
    l.send_frame(MsgType::Data,
                 {payload, link::encode(link::Data{c->id(), zeros.data(), granted - first + 1},
                                        payload)});
    const auto p = l.wait_for(MsgType::Abort);
    link::Abort a;
    link::decode(p.data(), p.size(), a);
    const bool alive = l.ping() < 1000;
    report("credit exhausted",
           a.conn == c->id() && a.reason == link::ConnResult::ProtocolViolation && alive,
           fmt("granted %u, sent %u: stick aborted with protocol violation, session alive",
               granted, granted + 1));
}

void s_late_close(const std::string &port)
{
    Link l(port, "linkcheck");
    l.open();
    auto c = l.connect(kLoopback, kEcho);
    c->abort();
    sleep_ms(100);
    l.clear_inbox();
    uint8_t payload[link::kMaxPayload];
    // late: the connection is gone
    l.send_frame(MsgType::Done, {payload, link::encode(link::Done{c->id()}, payload)});
    l.send_frame(MsgType::Abort, {payload, link::encode(link::Abort{c->id(),
                                                                    link::ConnResult::Timeout},
                                                        payload)});
    l.send_frame(MsgType::Credit, {payload, link::encode(link::Credit{c->id(), 100}, payload)});
    auto c2 = l.connect(kLoopback, kEcho);      // the next connection is not touched
    sleep_ms(300);
    const bool quiet = l.inbox_size() == 0;
    const double t = echo_round_trip(*c2, 2000);
    report("late close", quiet && !c2->closed(),
           fmt("no answer to late Done/Abort/Credit; next connection echoes (%.0f ms)",
               t * 1000));
}

void s_pc_killed(const std::string &port, const char *self)
{
    uint32_t timeouts0, up0;
    {
        Link l(port, "linkcheck");
        l.open();
        auto st = l.stats(0x0c);
        timeouts0 = st[StatKey::SessionTimeouts];
        up0 = st[StatKey::UptimeMs];
    }
    // a separate process opens a session with a connection and ends without closing
    const std::string cmd = std::string("\"\"") + self + "\" " + port + " --killed\"";
#ifdef _WIN32
    std::system(cmd.c_str());
#else
    std::system((std::string("\"") + self + "\" " + port + " --killed").c_str());
#endif
    sleep_ms(4000);                             // longer than the 3 s sign-of-life limit
    Link l(port, "linkcheck");
    l.open();
    auto st = l.stats(0x0c);
    const uint32_t timeouts = st[StatKey::SessionTimeouts] - timeouts0;
    const bool no_reset = st[StatKey::UptimeMs] > up0;
    report("pc killed", timeouts == 1 && st[StatKey::ConnsOpen] == 0 && no_reset,
           fmt("session ended by timeout: %u, connections left %u, stick did not restart: %d",
               timeouts, st[StatKey::ConnsOpen], no_reset));
}

void s_port_reopened(const std::string &port)
{
    uint32_t timeouts0, up0;
    {
        Link l(port, "linkcheck");
        l.open();
        auto st = l.stats(0x0c);
        timeouts0 = st[StatKey::SessionTimeouts];
        up0 = st[StatKey::UptimeMs];
        l.connect(kLoopback, kEcho);
        l.close();
    }
    const auto t0 = Clock::now();
    Link l(port, "linkcheck");
    l.open();                                   // within 3 s: the new Hello replaces it
    const double t = ms_since(t0);
    auto st = l.stats(0x0c);
    const bool same = st[StatKey::SessionTimeouts] == timeouts0;
    const bool no_reset = st[StatKey::UptimeMs] > up0;
    report("port reopened", st[StatKey::ConnsOpen] == 0 && same && no_reset,
           fmt("reopened in %.0f ms, connections left %u, no timeout counted: %d, "
               "no restart: %d",
               t, st[StatKey::ConnsOpen], same, no_reset));
}

void s_replug(const std::string &port)
{
    Link l(port, "linkcheck");
    l.open();
    std::printf("      unplug the stick now, then plug it in again\n");
    while (l.active()) {
        sleep_ms(10);
    }
    std::printf("      session ended: %s\n", l.lost().c_str());
    l.close();
    // find the port again, then open a session as soon as the stick answers
    Clock::time_point seen{};
    for (;;) {
        const auto ports = usb_serial_ports(kUsbVid, kUsbPid);
        if (std::find(ports.begin(), ports.end(), port) != ports.end()) {
            if (seen == Clock::time_point{}) {
                seen = Clock::now();
            }
            try {
                l.open(300ms);
                break;
            } catch (const LinkError &) {
                l.close();
            }
        }
        sleep_ms(100);
    }
    const double t = ms_since(seen);
    report("replug", t < 2000, fmt("new session %.0f ms after the port appeared", t));
}

}  // namespace

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    std::string port;
    std::vector<std::string> names;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--killed") {                  // helper for the "pc killed" scenario
            Link l(port, "linkcheck killed");
            l.open();
            l.connect(kLoopback, kEcho);
            std::_Exit(9);
        }
        if (port.empty() && (a.rfind("COM", 0) == 0 || a.rfind("/", 0) == 0)) {
            port = a;
        } else {
            names.push_back(a);
        }
    }
    if (port.empty()) {
        for (const auto &f : find_sticks()) {
            if (f.status == FoundPort::Status::Stick) {
                port = f.port;
                break;
            }
        }
        if (port.empty()) {
            std::printf("no stick found\n");
            return 1;
        }
    }
    struct Scenario {
        const char *name;
        void (*run)(const std::string &);
    };
    static const char *self = argv[0];
    const Scenario all[] = {
        {"find", s_find},
        {"handshake", s_handshake},
        {"sign_of_life", s_sign_of_life},
        {"settings", s_settings},
        {"stats", s_stats},
        {"log", s_log},
        {"corrupted", s_corrupted},
        {"echo", s_echo},
        {"speed", s_speed},
        {"credit_exhausted", s_credit_exhausted},
        {"late_close", s_late_close},
        {"pc_killed", [](const std::string &p) { s_pc_killed(p, self); }},
        {"port_reopened", s_port_reopened},
        {"replug", s_replug},
    };
    for (const auto &s : all) {
        const bool named = std::find(names.begin(), names.end(), s.name) != names.end();
        if (names.empty() ? std::strcmp(s.name, "replug") == 0 : !named) {
            continue;
        }
        try {
            s.run(port);
        } catch (const std::exception &e) {
            report(s.name, false, std::string("error: ") + e.what());
        }
    }
    std::printf("%s\n", g_failed ? "FAILED" : "all scenarios passed");
    return g_failed ? 1 : 0;
}
