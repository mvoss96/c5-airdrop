/*
 * USB protocol framing; see link_codec.hpp.
 */
#include "link_codec.hpp"

#include <cstring>

namespace c5::link {

namespace {

// Table for CRC-16/CCITT-FALSE (polynomial 0x1021), computed at compile time.
constexpr std::array<uint16_t, 256> make_crc_table()
{
    std::array<uint16_t, 256> t{};
    for (unsigned i = 0; i < 256; i++) {
        auto crc = static_cast<uint16_t>(i << 8);
        for (int b = 0; b < 8; b++) {
            crc = (crc & 0x8000) ? static_cast<uint16_t>((crc << 1) ^ 0x1021)
                                 : static_cast<uint16_t>(crc << 1);
        }
        t[i] = crc;
    }
    return t;
}

constexpr std::array<uint16_t, 256> kCrcTable = make_crc_table();

uint16_t crc_update(uint16_t crc, const uint8_t *d, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        crc = static_cast<uint16_t>((crc << 8) ^ kCrcTable[(crc >> 8) ^ d[i]]);
    }
    return crc;
}

// COBS writer that takes one byte at a time, so a frame is encoded straight from its
// parts without first being copied together.
class CobsWriter {
public:
    explicit CobsWriter(uint8_t *out) : out_(out) {}

    void put(uint8_t b)
    {
        if (b == 0) {
            close_block();
            return;
        }
        out_[o_++] = b;
        if (++code_ == 0xff) {
            close_block();
        }
    }
    size_t end()
    {
        out_[code_pos_] = code_;
        return o_;
    }

private:
    void close_block()
    {
        out_[code_pos_] = code_;
        code_pos_ = o_++;
        code_ = 1;
    }

    uint8_t *out_;
    size_t code_pos_ = 0;
    size_t o_ = 1;
    uint8_t code_ = 1;
};

}  // namespace

uint16_t crc16(const uint8_t *d, size_t n)
{
    return crc_update(0xffff, d, n);
}

size_t cobs_encode(const uint8_t *in, size_t n, uint8_t *out)
{
    CobsWriter w(out);
    for (size_t i = 0; i < n; i++) {
        w.put(in[i]);
    }
    return w.end();
}

// Each code byte c is followed by c - 1 data bytes; a zero follows unless c is 0xff or the
// input ends. The output index never passes the input index, so out may equal in.
bool cobs_decode(const uint8_t *in, size_t n, uint8_t *out, size_t cap, size_t &out_len)
{
    size_t i = 0, o = 0;
    while (i < n) {
        const uint8_t code = in[i++];
        const size_t run = static_cast<size_t>(code) - 1;
        if (code == 0 || i + run > n || o + run > cap) {
            return false;
        }
        std::memmove(&out[o], &in[i], run);
        o += run;
        i += run;
        if (code != 0xff && i < n) {
            if (o >= cap) {
                return false;
            }
            out[o++] = 0;
        }
    }
    out_len = o;
    return true;
}

size_t frame_encode(MsgType type, const uint8_t *payload, size_t len, uint8_t *out)
{
    if (len > kMaxPayload) {
        return 0;
    }
    const auto t = static_cast<uint8_t>(type);
    uint16_t crc = crc_update(0xffff, &t, 1);
    crc = crc_update(crc, payload, len);
    out[0] = 0;
    CobsWriter w(&out[1]);
    w.put(t);
    for (size_t i = 0; i < len; i++) {
        w.put(payload[i]);
    }
    w.put(static_cast<uint8_t>(crc));
    w.put(static_cast<uint8_t>(crc >> 8));
    const size_t n = w.end();
    out[n + 1] = 0;
    return n + 2;
}

void FrameReceiver::reset()
{
    len_ = 0;
    overflow_ = false;
}

void FrameReceiver::finish(FrameSink &sink)
{
    size_t n = 0;
    if (overflow_ || !cobs_decode(buf_.data(), len_, buf_.data(), buf_.size(), n) || n < 3 ||
        n - 3 > kMaxPayload) {
        sink.on_corrupted();
        return;
    }
    const auto crc = static_cast<uint16_t>(buf_[n - 2] | (buf_[n - 1] << 8));
    if (crc16(buf_.data(), n - 2) != crc) {
        sink.on_corrupted();
        return;
    }
    sink.on_frame(static_cast<MsgType>(buf_[0]), &buf_[1], n - 3);
}

void FrameReceiver::feed(const uint8_t *data, size_t len, FrameSink &sink)
{
    for (size_t i = 0; i < len; i++) {
        if (data[i] == 0) {
            if (len_ > 0 || overflow_) {
                finish(sink);
            }
            reset();
        } else if (len_ < buf_.size()) {
            buf_[len_++] = data[i];
        } else {
            overflow_ = true;
        }
    }
}

}  // namespace c5::link
