// Minimal HTTP/1.1 for AirDrop: request and response heads, bodies with Content-Length or
// chunked encoding. Reads from any byte source, so it works over TLS and in tests.
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace c5::pc {

class HttpError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Fills buf with up to cap bytes; returns 0 at the end of the stream.
using ByteSource = std::function<size_t(uint8_t *buf, size_t cap)>;

struct HttpHead {
    std::string first_line;                     // "POST /Ask HTTP/1.1" or "HTTP/1.1 200 OK"
    std::map<std::string, std::string> headers; // names in lower case
    std::string method() const;
    std::string path() const;
    int status() const;                         // of a response, 0 if none
    std::string header(const std::string &name) const;
};

class HttpReader {
public:
    explicit HttpReader(ByteSource src) : src_(std::move(src)) {}

    // The next request or response head; nullopt if the stream ended before one.
    std::optional<HttpHead> read_head();
    // Start reading the body that belongs to head.
    void begin_body(const HttpHead &head);
    // Body bytes, at most cap; 0 at the end of the body.
    size_t read_body(uint8_t *buf, size_t cap);
    // The whole remaining body.
    std::vector<uint8_t> read_all_body();

private:
    bool fill();
    std::optional<std::string> line();
    size_t take(uint8_t *buf, size_t cap);

    ByteSource src_;
    std::vector<uint8_t> buf_;
    size_t pos_ = 0;
    bool chunked_ = false;
    uint64_t left_ = 0;                         // bytes left in the body or current chunk
    bool body_end_ = true;
};

// A response head and body, ready to send.
std::vector<uint8_t> http_response(int status, const std::string &reason,
                                   const std::vector<uint8_t> &body);

}  // namespace c5::pc
