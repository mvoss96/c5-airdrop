/*
 * Framing of the USB protocol: every message is [type (1)][payload][CRC-16 (2, LE)],
 * COBS-encoded and enclosed in 0x00 bytes.
 *
 * COBS replaces every 0x00 so that 0x00 only appears as a delimiter; a receiver that joins
 * mid-stream finds the next frame at the next 0x00. The CRC is CRC-16/CCITT-FALSE.
 */
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

#include "link_types.hpp"

namespace c5::link {

constexpr size_t kMaxPayload = 4096;
// Bytes of one encoded frame at most: COBS adds 1 byte per 254, plus both delimiters.
constexpr size_t kFrameMax = 1 + (1 + kMaxPayload + 2) + (1 + kMaxPayload + 2) / 254 + 1 + 1;

uint16_t crc16(const uint8_t *data, size_t len);

// COBS without delimiters; out needs len + len / 254 + 1 bytes. Returns the length.
size_t cobs_encode(const uint8_t *in, size_t len, uint8_t *out);

// Reverse of cobs_encode; out may equal in. False if the input is not valid COBS or does
// not fit into cap.
bool cobs_decode(const uint8_t *in, size_t len, uint8_t *out, size_t cap, size_t &out_len);

// One complete frame with both delimiters; out needs kFrameMax bytes. Returns its length,
// 0 if the payload is too long.
size_t frame_encode(MsgType type, const uint8_t *payload, size_t len, uint8_t *out);

// Receives what the frame receiver finds. type may be a value MsgType does not name.
class FrameSink {
public:
    virtual void on_frame(MsgType type, const uint8_t *payload, size_t len) = 0;
    virtual void on_corrupted() = 0;            // bad COBS, too short, too long, wrong CRC

protected:
    ~FrameSink() = default;
};

// Collects bytes up to the next 0x00 and decodes them in place.
class FrameReceiver {
public:
    // Feed received bytes in any chunking.
    void feed(const uint8_t *data, size_t len, FrameSink &sink);
    void reset();

private:
    void finish(FrameSink &sink);

    std::array<uint8_t, kFrameMax> buf_{};
    size_t len_ = 0;
    bool overflow_ = false;
};

}  // namespace c5::link
