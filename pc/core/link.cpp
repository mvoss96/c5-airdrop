#include "link.hpp"

#include <algorithm>
#include <cstring>

namespace c5::pc {

using Clock = std::chrono::steady_clock;
using link::ConnResult;
using link::MsgType;

namespace {

const char *name(ConnResult r)
{
    switch (r) {
    case ConnResult::Ok: return "ok";
    case ConnResult::Timeout: return "timeout";
    case ConnResult::Refused: return "refused";
    case ConnResult::Unreachable: return "unreachable";
    case ConnResult::NoSlot: return "no free slot";
    case ConnResult::BadRequest: return "bad request";
    case ConnResult::ProtocolViolation: return "protocol violation";
    case ConnResult::SessionEnded: return "session ended";
    }
    return "unknown";
}

std::string conn_text(link::ConnId id)
{
    char buf[16];
    std::snprintf(buf, sizeof(buf), "conn %#06x", id);
    return buf;
}

// Builds a whole frame for a message.
template <class M>
std::vector<uint8_t> frame_of(const M &m)
{
    uint8_t payload[link::kMaxPayload];
    std::vector<uint8_t> f(link::kFrameMax);
    f.resize(link::encode_frame(m, payload, f.data()));
    return f;
}

}  // namespace

// ---- Conn ------------------------------------------------------------------------------

void Conn::send(std::span<const uint8_t> data, Millis timeout)
{
    const auto deadline = Clock::now() + timeout;
    while (!data.empty()) {
        size_t n;
        {
            std::unique_lock lock(link_.mu_);
            if (!link_.cv_.wait_until(lock, deadline,
                                      [&] { return tx_.available() > 0 || closed_; })) {
                throw LinkTimeout(conn_text(id_) + ": no credit");
            }
            if (closed_) {
                throw LinkError(conn_text(id_) + " closed: " + name(*result_));
            }
            n = tx_.allowed(static_cast<uint32_t>(std::min(data.size(), link::kMaxData)));
            tx_.spend(static_cast<uint32_t>(n));
        }
        link_.send_msg(link::Data{id_, data.data(), n});
        data = data.subspan(n);
    }
}

std::vector<uint8_t> Conn::recv(Millis timeout)
{
    std::vector<uint8_t> out;
    uint32_t grant = 0;
    {
        std::unique_lock lock(link_.mu_);
        if (!link_.cv_.wait_for(lock, timeout,
                                [&] { return !rx_.empty() || peer_done_ || closed_; })) {
            throw LinkTimeout(conn_text(id_) + ": nothing received");
        }
        if (rx_.empty() && closed_ && !peer_done_) {
            throw LinkError(conn_text(id_) + " closed: " + name(*result_));
        }
        out.swap(rx_);
        grant = rx_credit_.consumed(static_cast<uint32_t>(out.size()));
        if (closed_) {
            grant = 0;
        }
    }
    if (grant) {
        link_.send_msg(link::Credit{id_, grant});
    }
    return out;
}

void Conn::done()
{
    link_.send_msg(link::Done{id_});
    std::lock_guard lock(link_.mu_);
    own_done_ = true;
    if (peer_done_) {
        link_.conns_.erase(id_);                // both sides finished: the stick frees it too
    }
}

void Conn::abort(ConnResult reason)
{
    try {
        link_.send_msg(link::Abort{id_, reason});
    } catch (const LinkError &) {
        // the session is gone; the connection ends anyway
    }
    std::lock_guard lock(link_.mu_);
    link_.close_conn(*this, reason);
}

bool Conn::closed() const
{
    std::lock_guard lock(link_.mu_);
    return closed_;
}

ConnResult Conn::result() const
{
    std::lock_guard lock(link_.mu_);
    return result_.value_or(ConnResult::Ok);
}

// ---- Link: lifetime --------------------------------------------------------------------

Link::Link(std::string port, std::string program)
    : port_(std::move(port)), program_(std::move(program))
{
}

Link::~Link()
{
    close();
}

link::HelloReply Link::open(Millis timeout)
{
    close();
    if (!serial_.open(port_)) {
        throw LinkError("cannot open " + port_ + " (missing or in use)");
    }
    frames_.reset();
    {
        std::lock_guard lock(mu_);
        stop_ = false;
        last_rx_ = last_tx_ = Clock::now();
    }
    reader_ = std::thread([this] { read_loop(); });
    keepalive_ = std::thread([this] { keepalive_loop(); });
    return hello(timeout);
}

link::HelloReply Link::hello(Millis timeout)
{
    {
        std::lock_guard lock(mu_);
        have_reply_ = false;
        active_ = false;
        data_read_ = 0;
        data_confirmed_ = 0;
        lost_.clear();
        for (auto &[id, c] : std::map(conns_)) {
            close_conn(*c, ConnResult::SessionEnded);
        }
        incoming_.clear();
        inbox_.clear();
    }
    link::Hello h;
    std::memcpy(h.program.data(), program_.data(),
                std::min(program_.size(), link::kMaxProgramName));
    send_msg(h, true);
    std::unique_lock lock(mu_);
    if (!cv_.wait_for(lock, timeout, [&] { return have_reply_; })) {
        throw LinkError("no handshake answer from " + port_);
    }
    if (!reply_.accepted) {
        throw LinkError("the stick speaks protocol " + std::to_string(reply_.major) + "." +
                        std::to_string(reply_.minor));
    }
    active_ = true;
    last_rx_ = Clock::now();
    return reply_;
}

void Link::close()
{
    {
        std::lock_guard lock(mu_);
        stop_ = true;
        if (active_) {
            end("closed");
        }
    }
    cv_.notify_all();
    if (reader_.joinable()) {
        reader_.join();
    }
    if (keepalive_.joinable()) {
        keepalive_.join();
    }
    serial_.close();
}

bool Link::active() const
{
    std::lock_guard lock(mu_);
    return active_;
}

std::string Link::lost() const
{
    std::lock_guard lock(mu_);
    return lost_;
}

// ---- Link: sending ---------------------------------------------------------------------

void Link::send_raw(std::span<const uint8_t> bytes, bool force)
{
    {
        std::lock_guard lock(mu_);
        if (!force && !active_) {
            throw LinkError("no session: " + lost_);
        }
    }
    {
        std::lock_guard lock(write_mu_);
        if (!serial_.write(bytes.data(), bytes.size())) {
            throw LinkError("the stick did not take a frame");
        }
    }
    std::lock_guard lock(mu_);
    last_tx_ = Clock::now();
}

void Link::send_frame(MsgType type, std::span<const uint8_t> payload, bool force)
{
    uint8_t f[link::kFrameMax];
    const size_t n = link::frame_encode(type, payload.data(), payload.size(), f);
    send_raw({f, n}, force);
}

// ---- Link: requests --------------------------------------------------------------------

std::vector<uint8_t> Link::wait_for(MsgType type, Millis timeout)
{
    std::unique_lock lock(mu_);
    std::vector<uint8_t> got;
    bool found = false;
    cv_.wait_for(lock, timeout, [&] {
        for (auto it = inbox_.begin(); it != inbox_.end(); ++it) {
            if (it->first == type) {
                got = std::move(it->second);
                inbox_.erase(it);
                found = true;
                return true;
            }
        }
        return !active_;
    });
    if (found) {
        return got;
    }
    if (!active_) {
        throw LinkError("session lost: " + lost_);
    }
    throw LinkError("no answer of type " + std::to_string(static_cast<int>(type)));
}

double Link::ping(Millis timeout)
{
    uint64_t before;
    {
        std::lock_guard lock(mu_);
        before = pongs_;
    }
    const auto t0 = Clock::now();
    send_frame(MsgType::Ping, {});
    std::unique_lock lock(mu_);
    if (!cv_.wait_for(lock, timeout, [&] { return pongs_ > before || !active_; }) ||
        !active_) {
        throw LinkError("no pong");
    }
    return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

std::map<link::StatKey, uint32_t> Link::stats(uint8_t areas)
{
    std::lock_guard req(request_mu_);
    send_msg(link::StatsRequest{areas});
    const std::vector<uint8_t> p = wait_for(MsgType::Stats);
    std::map<link::StatKey, uint32_t> out;
    for (size_t i = 0; i + 2 <= p.size();) {
        const uint8_t key = p[i], len = p[i + 1];
        if (i + 2 + len > p.size()) {
            break;
        }
        uint32_t v = 0;
        for (size_t k = 0; k < len && k < 4; k++) {
            v |= static_cast<uint32_t>(p[i + 2 + k]) << (8 * k);
        }
        out[static_cast<link::StatKey>(key)] = v;
        i += 2 + len;
    }
    return out;
}

link::Value Link::set(link::SettingKey key, std::span<const uint8_t> value)
{
    std::lock_guard req(request_mu_);
    link::Set s;
    s.key = key;
    s.len = static_cast<uint8_t>(std::min(value.size(), link::kMaxSettingValue));
    std::copy_n(value.begin(), s.len, s.value.begin());
    send_msg(s);
    const std::vector<uint8_t> p = wait_for(MsgType::Value);
    link::Value v;
    if (!link::decode(p.data(), p.size(), v)) {
        throw LinkError("malformed setting answer");
    }
    return v;
}

link::Value Link::get(link::SettingKey key)
{
    std::lock_guard req(request_mu_);
    send_msg(link::Get{key});
    const std::vector<uint8_t> p = wait_for(MsgType::Value);
    link::Value v;
    if (!link::decode(p.data(), p.size(), v)) {
        throw LinkError("malformed setting answer");
    }
    return v;
}

void Link::set_country(std::string_view cc)
{
    const auto v = set(link::SettingKey::Country,
                       {reinterpret_cast<const uint8_t *>(cc.data()), cc.size()});
    if (v.result != link::SettingResult::Ok) {
        throw LinkError("country " + std::string(cc) + " refused");
    }
}

void Link::set_channel(uint8_t channel)
{
    const auto v = set(link::SettingKey::Channel, {&channel, 1});
    if (v.result != link::SettingResult::Ok) {
        throw LinkError("channel " + std::to_string(channel) + " refused");
    }
}

void Link::set_led(link::LedMode mode)
{
    const uint8_t value = static_cast<uint8_t>(mode);
    const auto v = set(link::SettingKey::Led, {&value, 1});
    if (v.result != link::SettingResult::Ok) {
        throw LinkError("LED mode " + std::to_string(value) + " refused");
    }
}

void Link::set_led_pin(uint8_t pin)
{
    const auto v = set(link::SettingKey::LedPin, {&pin, 1});
    if (v.result != link::SettingResult::Ok) {
        throw LinkError("LED pin " + std::to_string(pin) + " refused");
    }
}

uint8_t Link::led_pin()
{
    const link::Value v = get(link::SettingKey::LedPin);
    if (v.result != link::SettingResult::Ok || v.len != 1) {
        throw LinkError("LED pin not readable");
    }
    return v.value[0];
}

void Link::set_log_level(link::LogLevel lowest)
{
    send_msg(link::LogLevelSet{lowest});
}

void Link::wake()
{
    send_frame(MsgType::Wake, {});
}

std::shared_ptr<Conn> Link::accept(Millis timeout)
{
    std::unique_lock lock(mu_);
    cv_.wait_for(lock, timeout, [&] { return !incoming_.empty() || !active_; });
    if (incoming_.empty()) {
        return nullptr;
    }
    auto c = incoming_.front();
    incoming_.erase(incoming_.begin());
    return c;
}

std::shared_ptr<Conn> Link::connect(const link::Ipv6 &addr, uint16_t port, Millis timeout)
{
    std::shared_ptr<Conn> c;
    {
        std::lock_guard lock(mu_);
        const link::ConnId id = link::kConnFromPc | next_conn_;
        next_conn_ = static_cast<uint16_t>(next_conn_ % 0x7fff + 1);
        c.reset(new Conn(*this, id));
        c->addr_ = addr;
        conns_[id] = c;
    }
    send_msg(link::Connect{c->id_, addr, port});
    uint32_t grant;
    {
        std::unique_lock lock(mu_);
        if (!cv_.wait_for(lock, timeout, [&] { return c->result_ || c->closed_; })) {
            conns_.erase(c->id_);
            throw LinkError("no answer to connect " + conn_text(c->id_));
        }
        if (c->result_ != ConnResult::Ok) {
            conns_.erase(c->id_);
            throw LinkError("connect " + conn_text(c->id_) + ": " + name(*c->result_));
        }
        grant = c->rx_credit_.start(kPcRxWindow);
    }
    send_msg(link::Credit{c->id_, grant});
    return c;
}

void Link::abort_to(const link::Ipv6 &addr)
{
    std::vector<std::shared_ptr<Conn>> found;
    {
        std::lock_guard lock(mu_);
        for (const auto &[id, c] : conns_) {
            if ((id & link::kConnFromPc) && c->addr_ == addr && !c->closed_) {
                found.push_back(c);
            }
        }
    }
    for (const auto &c : found) {
        c->abort(ConnResult::Timeout);          // takes the mutex itself
    }
}

std::vector<link::ReceiverEntry> Link::receivers() const
{
    std::lock_guard lock(mu_);
    return receivers_;
}

uint64_t Link::pongs() const
{
    std::lock_guard lock(mu_);
    return pongs_;
}

void Link::set_active_for_test(bool active)
{
    std::lock_guard lock(mu_);
    active_ = active;
}

size_t Link::inbox_size() const
{
    std::lock_guard lock(mu_);
    return inbox_.size();
}

void Link::clear_inbox()
{
    std::lock_guard lock(mu_);
    inbox_.clear();
}

// ---- Link: receiving -------------------------------------------------------------------

void Link::close_conn(Conn &c, ConnResult reason)
{
    c.closed_ = true;
    if (!c.result_ || *c.result_ == ConnResult::Ok) {
        c.result_ = reason;
    }
    conns_.erase(c.id_);
    cv_.notify_all();
}

void Link::end(const std::string &reason)
{
    active_ = false;
    lost_ = reason;
    for (auto &[id, c] : std::map(conns_)) {
        close_conn(*c, ConnResult::SessionEnded);
    }
    cv_.notify_all();
}

void Link::on_frame(MsgType type, const uint8_t *payload, size_t len)
{
    std::lock_guard lock(mu_);
    handle(type, payload, len);
}

void Link::on_corrupted()
{
    std::lock_guard lock(mu_);
    if (active_) {
        end("corrupted frame from the stick");
    }
}

void Link::handle(MsgType type, const uint8_t *p, size_t n)
{
    last_rx_ = Clock::now();
    if (type == MsgType::HelloReply) {
        if (link::decode(p, n, reply_)) {
            have_reply_ = true;
            cv_.notify_all();
        }
        return;
    }
    if (type == MsgType::Pong) {                // counted also outside a session, for tests
        pongs_++;
        cv_.notify_all();
        return;
    }
    if (!active_) {
        return;
    }
    auto find = [&](link::ConnId id) -> Conn * {
        auto it = conns_.find(id);
        return it == conns_.end() ? nullptr : it->second.get();
    };
    switch (type) {
    case MsgType::Data: {
        link::Data m;
        if (!link::decode(p, n, m)) {
            return;
        }
        data_read_ += static_cast<uint32_t>(m.len);
        if (Conn *c = find(m.conn)) {
            if (!c->rx_credit_.receive(static_cast<uint32_t>(m.len))) {
                pending_tx_.push_back(frame_of(link::Abort{m.conn,
                                                           ConnResult::ProtocolViolation}));
                close_conn(*c, ConnResult::ProtocolViolation);
                return;
            }
            c->rx_.insert(c->rx_.end(), m.bytes, m.bytes + m.len);
            cv_.notify_all();
        }
        return;
    }
    case MsgType::Credit: {
        link::Credit m;
        if (link::decode(p, n, m)) {
            if (Conn *c = find(m.conn)) {
                c->tx_.grant(m.bytes);
                cv_.notify_all();
            }
        }
        return;
    }
    case MsgType::Connected: {
        link::Connected m;
        if (link::decode(p, n, m)) {
            if (Conn *c = find(m.conn)) {
                c->result_ = m.result;
                cv_.notify_all();
            }
        }
        return;
    }
    case MsgType::Done: {
        link::Done m;
        if (link::decode(p, n, m)) {
            if (Conn *c = find(m.conn)) {
                c->peer_done_ = true;
                if (c->own_done_) {
                    conns_.erase(m.conn);       // both sides finished
                }
                cv_.notify_all();
            }
        }
        return;
    }
    case MsgType::Abort: {
        link::Abort m;
        if (link::decode(p, n, m)) {
            if (Conn *c = find(m.conn)) {
                close_conn(*c, m.reason);
            }
        }
        break;                                  // also into the inbox, for tests
    }
    case MsgType::Incoming: {
        link::Incoming m;
        if (!link::decode(p, n, m)) {
            return;
        }
        std::shared_ptr<Conn> c(new Conn(*this, m.conn));
        c->result_ = ConnResult::Ok;
        c->addr_ = m.addr;
        conns_[m.conn] = c;
        incoming_.push_back(c);
        pending_tx_.push_back(frame_of(link::Credit{m.conn, c->rx_credit_.start(kPcRxWindow)}));
        cv_.notify_all();
        return;
    }
    case MsgType::Receivers: {
        link::Receivers m;
        if (link::decode(p, n, m)) {
            receivers_.assign(m.list.begin(), m.list.begin() + std::min<size_t>(m.count,
                                                                               m.list.size()));
        }
        return;
    }
    case MsgType::RadioState:
        return;                                 // not shown; kept out of the inbox
    case MsgType::Log: {
        link::Log m;
        if (link::decode(p, n, m)) {
            pending_logs_.emplace_back(m.level, std::string(m.text, m.len));
        }
        return;
    }
    default:
        break;
    }
    inbox_.emplace_back(type, std::vector<uint8_t>(p, p + n));
    cv_.notify_all();
}

void Link::read_loop()
{
    uint8_t buf[16384];
    for (;;) {
        {
            std::lock_guard lock(mu_);
            if (stop_) {
                return;
            }
        }
        const int n = serial_.read(buf, sizeof(buf), 50);
        if (n < 0) {
            std::lock_guard lock(mu_);
            end("port error (stick unplugged?)");
            return;
        }
        if (n == 0) {
            continue;
        }
        frames_.feed(buf, static_cast<size_t>(n), *this);
        std::vector<std::vector<uint8_t>> tx;
        {
            std::lock_guard lock(mu_);
            // Confirm the Data bytes read; the stick keeps what is unconfirmed below what
            // Windows' USB serial driver can hold while this thread is held up.
            if (active_ && data_read_ != data_confirmed_) {
                pending_tx_.push_back(frame_of(link::Received{data_read_}));
                data_confirmed_ = data_read_;
            }
            tx.swap(pending_tx_);
        }
        for (const auto &f : tx) {
            try {
                send_raw(f);
            } catch (const LinkError &) {
                // the session ended meanwhile
            }
        }
    }
}

// Also hands the stick's log lines to log_sink. The reader thread must not do that: while
// it waits, Windows' USB serial driver fills its buffer (16 KB) and then drops a packet,
// which breaks a frame (lessons.md).
void Link::keepalive_loop()
{
    std::unique_lock lock(mu_);
    while (!cv_.wait_for(lock, 100ms, [&] { return stop_; })) {
        if (!pending_logs_.empty()) {
            std::vector<std::pair<link::LogLevel, std::string>> logs;
            logs.swap(pending_logs_);
            lock.unlock();
            if (log_sink) {
                for (const auto &[level, text] : logs) {
                    log_sink(level, text);
                }
            }
            lock.lock();
        }
        if (!active_) {
            continue;
        }
        const auto now = Clock::now();
        if (now - last_rx_ > kGoneAfter) {
            end("stick silent for 3 s");
            continue;
        }
        if (now - last_tx_ > kPingAfter) {
            lock.unlock();
            try {
                send_frame(MsgType::Ping, {});
            } catch (const LinkError &) {
                // reported by the reader or the silence check
            }
            lock.lock();
        }
    }
}

// ---- finding sticks --------------------------------------------------------------------

namespace {

// Keeps the first handshake answer.
class ProbeSink : public link::FrameSink {
public:
    void on_frame(MsgType type, const uint8_t *p, size_t n) override
    {
        if (type == MsgType::HelloReply && !reply) {
            link::HelloReply r;
            if (link::decode(p, n, r)) {
                reply = r;
            }
        }
    }
    void on_corrupted() override {}
    std::optional<link::HelloReply> reply;
};

}  // namespace

FoundPort probe_port(const std::string &port, Millis timeout)
{
    SerialPort s;
    if (!s.open(port)) {
        // gone for a moment (e.g. restarting) counts as a device that does not answer
        return {port, s.busy() ? FoundPort::Status::Busy : FoundPort::Status::Unknown, {}};
    }
    link::Hello h;
    std::memcpy(h.program.data(), "c5 probe", sizeof("c5 probe"));
    const auto f = frame_of(h);
    ProbeSink sink;
    if (s.write(f.data(), f.size())) {          // no answer to a write: not our firmware
        link::FrameReceiver rx;
        uint8_t buf[1024];
        const auto deadline = Clock::now() + timeout;
        while (!sink.reply && Clock::now() < deadline) {
            const int n = s.read(buf, sizeof(buf), 50);
            if (n < 0) {
                break;
            }
            rx.feed(buf, static_cast<size_t>(n), sink);
        }
    }
    return {port, sink.reply ? FoundPort::Status::Stick : FoundPort::Status::Unknown, sink.reply};
}

std::vector<FoundPort> find_sticks(Millis timeout)
{
    std::vector<FoundPort> found;
    for (const std::string &port : usb_serial_ports(kUsbVid, kUsbPid)) {
        found.push_back(probe_port(port, timeout));
    }
    return found;
}

std::string value_text(const link::Value &v)
{
    return std::string(reinterpret_cast<const char *>(v.value.data()), v.len);
}

}  // namespace c5::pc
