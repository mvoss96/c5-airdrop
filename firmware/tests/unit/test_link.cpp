// link framing against the prototype PC side's reference values (COBS, CRC), corrupted
// input, and credit bookkeeping.
#include <cstdlib>

#include "check.h"
#include "link_codec.hpp"
#include "link_credit.hpp"
#include "ref.h"

using namespace c5::link;

static ref_line_t r;

static void test_cobs_crc_reference(const char *dir)
{
    FILE *f = ref_open(dir, "reference_py.txt");
    static uint8_t in[8192], want[8192], got[8192], back[8192];
    int cases = 0;
    while (ref_next(f, "COBS", &r)) {
        const size_t n = ref_hex(&r, "in", in, sizeof(in));
        const size_t want_len = ref_hex(&r, "out", want, sizeof(want));
        const size_t got_len = cobs_encode(in, n, got);
        CHECK_BYTES(got, got_len, want, want_len);
        size_t back_len = 0;
        CHECK(cobs_decode(got, got_len, back, sizeof(back), back_len));
        CHECK_BYTES(back, back_len, in, n);
        CHECK(cobs_decode(got, got_len, got, sizeof(got), back_len));   // in place
        CHECK_BYTES(got, back_len, in, n);
        cases++;
    }
    fclose(f);
    CHECK_EQ(cases, 19);

    f = ref_open(dir, "reference_py.txt");
    cases = 0;
    while (ref_next(f, "CRC", &r)) {
        const size_t n = ref_hex(&r, "in", in, sizeof(in));
        CHECK_EQ(crc16(in, n), strtol(ref_get(&r, "out"), nullptr, 16));
        cases++;
    }
    fclose(f);
    CHECK_EQ(cases, 19);
}

class Sink : public FrameSink {
public:
    void on_frame(MsgType t, const uint8_t *payload, size_t len) override
    {
        frames++;
        type = t;
        memcpy(data, payload, len);
        this->len = len;
    }
    void on_corrupted() override { errors++; }

    int frames = 0, errors = 0;
    MsgType type = MsgType::Ping;
    uint8_t data[kMaxPayload] = {};
    size_t len = 0;
};

static void feed_all(FrameReceiver &rx, const uint8_t *d, size_t n, Sink &sink)
{
    rx.feed(d, n, sink);
}

static void test_frames()
{
    static uint8_t enc[kFrameMax], payload[kMaxPayload + 1];
    srand(7);

    // payload sizes including 0 and the maximum, fed in random pieces
    const size_t sizes[] = {0, 1, 2, 253, 254, 255, 1000, kMaxPayload};
    for (size_t size : sizes) {
        for (size_t i = 0; i < size; i++) {
            payload[i] = static_cast<uint8_t>(i % 7 == 0 ? 0 : rand());
        }
        const size_t n = frame_encode(MsgType::Data, payload, size, enc);
        CHECK(n > 0 && n <= kFrameMax);
        CHECK(enc[0] == 0 && enc[n - 1] == 0 && memchr(&enc[1], 0, n - 2) == nullptr);
        FrameReceiver rx;
        static Sink sink;
        sink = Sink{};
        for (size_t pos = 0; pos < n;) {
            size_t piece = 1 + static_cast<size_t>(rand()) % 97;
            if (piece > n - pos) {
                piece = n - pos;
            }
            rx.feed(&enc[pos], piece, sink);
            pos += piece;
        }
        CHECK_EQ(sink.frames, 1);
        CHECK_EQ(sink.errors, 0);
        CHECK(sink.type == MsgType::Data);
        CHECK_BYTES(sink.data, sink.len, payload, size);
    }
    CHECK_EQ(frame_encode(MsgType::Data, payload, kMaxPayload + 1, enc), 0);

    static Sink sink;
    uint8_t stream[64];

    // two frames back to back, with an extra zero between them
    size_t a = frame_encode(MsgType::Ping, nullptr, 0, enc);
    memcpy(stream, enc, a);
    stream[a] = 0;
    const size_t b = frame_encode(MsgType::Pong, nullptr, 0, enc);
    memcpy(&stream[a + 1], enc, b);
    FrameReceiver rx;
    sink = Sink{};
    feed_all(rx, stream, a + 1 + b, sink);
    CHECK_EQ(sink.frames, 2);
    CHECK_EQ(sink.errors, 0);
    CHECK(sink.type == MsgType::Pong);

    // a flipped bit fails the CRC; the next frame is received normally
    const uint8_t hello[5] = {'h', 'e', 'l', 'l', 'o'};
    const size_t n = frame_encode(MsgType::Log, hello, sizeof(hello), enc);
    memcpy(stream, enc, n);
    stream[3] ^= 0x01;
    memcpy(&stream[n], enc, n);
    rx.reset();
    sink = Sink{};
    feed_all(rx, stream, 2 * n, sink);
    CHECK_EQ(sink.errors, 1);
    CHECK_EQ(sink.frames, 1);

    // too short (one byte between delimiters), invalid COBS (code points past the end)
    const uint8_t short_frame[] = {0, 0x02, 0x41, 0};
    const uint8_t bad_cobs[] = {0, 0x09, 0x41, 0x42, 0};
    rx.reset();
    sink = Sink{};
    feed_all(rx, short_frame, sizeof(short_frame), sink);
    feed_all(rx, bad_cobs, sizeof(bad_cobs), sink);
    CHECK_EQ(sink.errors, 2);
    CHECK_EQ(sink.frames, 0);

    // bytes beyond any frame without a delimiter: one error at the next 0x00
    static uint8_t junk[kFrameMax + 100];
    memset(junk, 0x55, sizeof(junk));
    rx.reset();
    sink = Sink{};
    feed_all(rx, junk, sizeof(junk), sink);
    CHECK_EQ(sink.errors, 0);
    const uint8_t zero = 0;
    feed_all(rx, &zero, 1, sink);
    CHECK_EQ(sink.errors, 1);
    a = frame_encode(MsgType::Pong, nullptr, 0, enc);
    feed_all(rx, enc, a, sink);
    CHECK_EQ(sink.frames, 1);
}

static void test_credit()
{
    TxCredit tx;
    CHECK_EQ(tx.allowed(100), 0);
    tx.grant(8192);
    CHECK_EQ(tx.allowed(4096), 4096);
    tx.spend(4096);
    CHECK_EQ(tx.allowed(9999), 4096);
    tx.spend(4096);
    CHECK_EQ(tx.allowed(1), 0);
    tx.grant(UINT32_MAX);
    tx.grant(10);
    CHECK_EQ(tx.available(), UINT32_MAX);

    RxCredit rx;
    CHECK_EQ(rx.start(8192), 8192);
    CHECK(rx.receive(4096));
    CHECK(rx.receive(4096));
    CHECK(!rx.receive(1));                      // beyond the grant
    CHECK_EQ(rx.consumed(1000), 0);             // below a quarter
    CHECK_EQ(rx.consumed(1048), 2048);
    CHECK_EQ(rx.outstanding(), 2048);
    CHECK(rx.receive(2048));
    CHECK(!rx.receive(1));
    CHECK_EQ(rx.consumed(99999), 8192);         // everything left in the buffer
    CHECK_EQ(rx.buffered(), 0);
    CHECK_EQ(rx.outstanding() + rx.buffered() + rx.returned(), rx.window());
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "tests/reference";
    test_cobs_crc_reference(dir);
    test_frames();
    test_credit();
    return check_summary("link");
}
