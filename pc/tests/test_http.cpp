// HTTP heads and bodies, fed one byte at a time and in one piece.
#include <algorithm>
#include <cstring>
#include <memory>
#include <string>

#include "check.h"
#include "http.hpp"

using namespace c5::pc;

namespace {

// A byte source over a string that hands out at most step bytes per call.
ByteSource source(const std::string &s, size_t step)
{
    auto pos = std::make_shared<size_t>(0);
    return [s, step, pos](uint8_t *buf, size_t cap) {
        const size_t n = std::min({cap, step, s.size() - *pos});
        std::memcpy(buf, s.data() + *pos, n);
        *pos += n;
        return n;
    };
}

void test_content_length(size_t step)
{
    HttpReader r(source("POST /Ask HTTP/1.1\r\nContent-Length: 5\r\nX-Thing:  a b \r\n\r\n"
                        "hello",
                        step));
    const auto h = r.read_head();
    CHECK(h.has_value());
    CHECK(h->method() == "POST");
    CHECK(h->path() == "/Ask");
    CHECK(h->header("x-thing") == "a b");
    r.begin_body(*h);
    const auto body = r.read_all_body();
    CHECK(std::string(body.begin(), body.end()) == "hello");
    CHECK(!r.read_head().has_value());                  // the stream ended
}

void test_chunked(size_t step)
{
    HttpReader r(source("POST /Upload HTTP/1.1\r\nTransfer-Encoding: Chunked\r\n\r\n"
                        "3\r\nabc\r\n10;ext=1\r\n0123456789abcdef\r\n0\r\nTrailer: x\r\n\r\n"
                        "GET /next HTTP/1.1\r\n\r\n",
                        step));
    const auto h = r.read_head();
    r.begin_body(*h);
    const auto body = r.read_all_body();
    CHECK(std::string(body.begin(), body.end()) == "abc0123456789abcdef");
    const auto next = r.read_head();                    // the body ended at the right place
    CHECK(next && next->path() == "/next");
}

void test_response()
{
    const auto bytes = http_response(200, "OK", {'x', 'y'});
    HttpReader r(source(std::string(bytes.begin(), bytes.end()), 1000));
    const auto h = r.read_head();
    CHECK(h && h->status() == 200);
    CHECK(h->header("content-length") == "2");
    CHECK(h->header("connection") == "close");
}

}  // namespace

int main()
{
    for (size_t step : {size_t{1}, size_t{7}, size_t{100000}}) {
        test_content_length(step);
        test_chunked(step);
    }
    test_response();
    return check_summary("http");
}
