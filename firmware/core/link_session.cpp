/*
 * Stick side of the USB protocol; see link_session.hpp.
 */
#include "link_session.hpp"

namespace c5::link {

void Session::send_frame(MsgType type, size_t len)
{
    const size_t n = frame_encode(type, payload_.data(), len, frame_.data());
    if (n) {
        stick_.send(frame_.data(), n);
        frames_tx_++;
    }
}

void Session::error(ProtocolErrorKind kind, MsgType type)
{
    protocol_errors_++;
    send(ProtocolError{kind, type});
}

// ---- session ---------------------------------------------------------------------

void Session::on_frame(MsgType type, const uint8_t *p, size_t n)
{
    if (type == MsgType::Hello) {
        hello(p, n);
        return;
    }
    if (!active_) {
        return;                             // before the handshake only Hello counts
    }
    rx_seen_ = true;
    frames_rx_++;
    handle(type, p, n);
}

void Session::on_corrupted()
{
    corrupted_++;
    if (!active_) {
        return;                             // boot text from the ROM, or a stale stream
    }
    error(ProtocolErrorKind::CorruptedFrame, MsgType::Ping);
    end();
}

void Session::poll(int64_t now)
{
    if (rx_seen_) {
        rx_seen_ = false;
        last_rx_ = now;
    } else if (active_ && now - last_rx_ > kSessionTimeoutUs) {
        timeouts_++;
        end();
    }
}

void Session::report(const Receivers &r)
{
    if (active_) {
        send(r);
    }
}

void Session::report(const RadioState &s)
{
    if (active_) {
        send(s);
    }
}

void Session::drop()
{
    if (active_) {
        end();
    }
}

void Session::hello(const uint8_t *p, size_t n)
{
    Hello h;
    if (!decode(p, n, h)) {
        error(ProtocolErrorKind::BadLength, MsgType::Hello);
        return;
    }
    if (active_) {
        end();                              // the PC program started again
    }
    HelloReply r = stick_.board();
    r.major = kProtocolMajor;
    r.minor = kProtocolMinor;
    r.accepted = h.major == kProtocolMajor && h.minor == kProtocolMinor;
    send(r);
    if (r.accepted) {
        begin();
    }
}

void Session::begin()
{
    active_ = true;
    rx_seen_ = true;
    next_id_ = 1;
    frames_rx_ = 0;
    frames_tx_ = 0;
    data_sent_ = 0;
    data_confirmed_ = 0;
    stick_.session_changed(true);
}

void Session::end()
{
    for (Conn &c : conns_) {
        if (c.state != State::Free) {
            release(c);
        }
    }
    active_ = false;
    stick_.session_changed(false);
}

void Session::handle(MsgType type, const uint8_t *p, size_t n)
{
    switch (type) {
    case MsgType::Ping:
    case MsgType::Wake:
    case MsgType::Reboot:
        if (n != 0) {
            error(ProtocolErrorKind::BadLength, type);
        } else if (type == MsgType::Ping) {
            send_empty(MsgType::Pong);
        } else if (type == MsgType::Wake) {
            stick_.wake();
        } else {
            stick_.reboot();
        }
        return;
    case MsgType::Pong:
    case MsgType::ProtocolError:
        return;                             // counted as a sign of life, nothing to do
    case MsgType::Connect:
        connect(p, n);
        return;
    case MsgType::Data:
        data(p, n);
        return;
    case MsgType::Received: {
        Received m;
        if (!decode(p, n, m)) {
            error(ProtocolErrorKind::BadLength, type);
        } else {
            data_confirmed_ = m.bytes;
        }
        return;
    }
    case MsgType::Credit: {
        Credit m;
        if (!decode(p, n, m)) {
            error(ProtocolErrorKind::BadLength, type);
        } else if (Conn *c = find(m.conn)) {
            c->tx.grant(m.bytes);
        }
        return;
    }
    case MsgType::Done: {
        Done m;
        if (!decode(p, n, m)) {
            error(ProtocolErrorKind::BadLength, type);
            return;
        }
        Conn *c = find(m.conn);
        if (!c || c->pc_done) {
            return;                         // late: the connection has ended
        }
        c->pc_done = true;
        stick_.conn_shutdown(c->id);
        if (c->peer_done) {
            release(*c);
        }
        return;
    }
    case MsgType::Abort: {
        Abort m;
        if (!decode(p, n, m)) {
            error(ProtocolErrorKind::BadLength, type);
        } else if (Conn *c = find(m.conn)) {
            release(*c);
        }
        return;
    }
    case MsgType::Set: {
        Set m;
        if (!decode(p, n, m)) {
            error(ProtocolErrorKind::BadLength, type);
            return;
        }
        Value v;
        v.key = m.key;
        stick_.set_setting(m, v);
        send(v);
        return;
    }
    case MsgType::Get: {
        Get m;
        if (!decode(p, n, m)) {
            error(ProtocolErrorKind::BadLength, type);
            return;
        }
        Value v;
        v.key = m.key;
        stick_.get_setting(m, v);
        send(v);
        return;
    }
    case MsgType::StatsRequest: {
        StatsRequest m;
        if (!decode(p, n, m)) {
            error(ProtocolErrorKind::BadLength, type);
        } else {
            stats_request(m.areas);
        }
        return;
    }
    case MsgType::LogLevel: {
        LogLevelSet m;
        if (!decode(p, n, m)) {
            error(ProtocolErrorKind::BadLength, type);
        } else {
            stick_.log_level(m.lowest);
        }
        return;
    }
    default:
        // unknown, or a message only the stick sends
        error(ProtocolErrorKind::UnknownType, type);
        return;
    }
}

void Session::stats_request(uint8_t areas)
{
    // the stick's entries first, then the session's own; payload_ is the frame scratch,
    // so the entries are built in frame_ and copied
    uint8_t *out = frame_.data();
    size_t len = stick_.stats(areas, out, kMaxPayload);
    if (areas & static_cast<uint8_t>(StatsArea::Link)) {
        len = put_stat(out, len, kMaxPayload, StatKey::FramesRx, frames_rx_);
        len = put_stat(out, len, kMaxPayload, StatKey::FramesTx, frames_tx_);
        len = put_stat(out, len, kMaxPayload, StatKey::Corrupted, corrupted_);
        len = put_stat(out, len, kMaxPayload, StatKey::ProtocolErrors, protocol_errors_);
        len = put_stat(out, len, kMaxPayload, StatKey::ConnsOpen,
                       static_cast<uint32_t>(open_conns()));
        len = put_stat(out, len, kMaxPayload, StatKey::SessionTimeouts, timeouts_);
    }
    for (size_t i = 0; i < len; i++) {
        payload_[i] = out[i];
    }
    send_frame(MsgType::Stats, len);
}

// ---- connections -----------------------------------------------------------------

Session::Conn *Session::find(ConnId id)
{
    for (Conn &c : conns_) {
        if (c.state != State::Free && c.id == id) {
            return &c;
        }
    }
    return nullptr;
}

const Session::Conn *Session::find(ConnId id) const
{
    for (const Conn &c : conns_) {
        if (c.state != State::Free && c.id == id) {
            return &c;
        }
    }
    return nullptr;
}

Session::Conn *Session::free_slot()
{
    for (Conn &c : conns_) {
        if (c.state == State::Free) {
            return &c;
        }
    }
    return nullptr;
}

size_t Session::open_conns() const
{
    size_t n = 0;
    for (const Conn &c : conns_) {
        n += c.state != State::Free;
    }
    return n;
}

void Session::release(Conn &c)
{
    if (c.id == bulk_) {
        bulk_ = 0;
    }
    stick_.conn_close(c.id);
    c = Conn{};
}

void Session::abort(Conn &c, ConnResult reason)
{
    send(Abort{c.id, reason});
    release(c);
}

void Session::connect(const uint8_t *p, size_t n)
{
    Connect m;
    if (!decode(p, n, m)) {
        error(ProtocolErrorKind::BadLength, MsgType::Connect);
        return;
    }
    if (!(m.conn & kConnFromPc) || find(m.conn)) {
        send(Connected{m.conn, ConnResult::BadRequest});
        return;
    }
    Conn *c = free_slot();
    if (!c) {
        send(Connected{m.conn, ConnResult::NoSlot});
        return;
    }
    c->state = State::Opening;
    c->id = m.conn;
    stick_.conn_open(m.conn, m.addr, m.port);
}

void Session::opened(ConnId id, ConnResult result)
{
    Conn *c = find(id);
    if (!c || c->state != State::Opening) {
        return;                             // aborted or session ended meanwhile
    }
    send(Connected{id, result});
    if (result != ConnResult::Ok) {
        release(*c);
        return;
    }
    c->state = State::Open;
    send(Credit{id, c->rx.start(kRxWindow)});
}

ConnId Session::incoming(const Ipv6 &addr, const Mac &mac)
{
    Conn *c = active_ ? free_slot() : nullptr;
    if (!c) {
        return 0;
    }
    c->state = State::Open;
    c->id = next_id_;
    next_id_ = next_id_ + 1 < kConnFromPc ? next_id_ + 1 : 1;
    send(Incoming{c->id, addr, mac});
    send(Credit{c->id, c->rx.start(kRxWindow)});
    return c->id;
}

void Session::data(const uint8_t *p, size_t n)
{
    Data m;
    if (!decode(p, n, m)) {
        error(ProtocolErrorKind::BadLength, MsgType::Data);
        return;
    }
    Conn *c = find(m.conn);
    if (!c) {
        send(Abort{m.conn, ConnResult::ProtocolViolation});
        return;
    }
    if (c->pc_done || !c->rx.receive(static_cast<uint32_t>(m.len))) {
        abort(*c, ConnResult::ProtocolViolation);
        return;
    }
    const ConnResult r = stick_.conn_write(c->id, m.bytes, m.len);
    if (r != ConnResult::Ok) {
        abort(*c, r);
        return;
    }
    if (!bulk_ && c->rx.outstanding() == 0) {   // the PC used its whole grant
        bulk_ = c->id;
        c->rx.set_window(kRxWindowBulk);
    }
}

void Session::written(ConnId id, uint32_t n)
{
    Conn *c = find(id);
    if (!c || c->state != State::Open) {
        return;
    }
    if (const uint32_t grant = c->rx.consumed(n)) {
        send(Credit{c->id, grant});
    }
}

uint32_t Session::may_read(ConnId id) const
{
    const Conn *c = find(id);
    if (!c || c->state != State::Open || c->peer_done) {
        return 0;
    }
    const uint32_t allowed = c->tx.allowed(kMaxData);
    const uint32_t unconfirmed = data_sent_ - data_confirmed_;          // wraps like both
    const uint32_t room = unconfirmed < kUsbUnconfirmed ? kUsbUnconfirmed - unconfirmed : 0;
    return allowed < room ? allowed : room;
}

void Session::from_peer(ConnId id, const uint8_t *data, size_t len)
{
    Conn *c = find(id);
    if (!c || c->state != State::Open || c->peer_done) {
        return;
    }
    if (len == 0) {
        c->peer_done = true;
        send(Done{id});
        if (c->pc_done) {
            release(*c);
        }
        return;
    }
    c->tx.spend(static_cast<uint32_t>(len));
    data_sent_ += static_cast<uint32_t>(len);
    send(Data{id, data, len});
}

void Session::peer_failed(ConnId id, ConnResult reason)
{
    if (Conn *c = find(id)) {
        abort(*c, reason);
    }
}

}  // namespace c5::link
