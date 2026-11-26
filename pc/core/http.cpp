#include "http.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>

namespace c5::pc {

std::string HttpHead::method() const
{
    return first_line.substr(0, first_line.find(' '));
}

std::string HttpHead::path() const
{
    const size_t a = first_line.find(' ');
    if (a == std::string::npos) {
        return "";
    }
    const size_t b = first_line.find(' ', a + 1);
    return first_line.substr(a + 1, b == std::string::npos ? std::string::npos : b - a - 1);
}

int HttpHead::status() const
{
    if (first_line.rfind("HTTP/", 0) != 0) {
        return 0;
    }
    const size_t a = first_line.find(' ');
    return a == std::string::npos ? 0 : std::atoi(first_line.c_str() + a + 1);
}

std::string HttpHead::header(const std::string &name) const
{
    auto it = headers.find(name);
    return it == headers.end() ? "" : it->second;
}

bool HttpReader::fill()
{
    if (pos_ > 0) {
        buf_.erase(buf_.begin(), buf_.begin() + static_cast<ptrdiff_t>(pos_));
        pos_ = 0;
    }
    uint8_t tmp[16384];
    const size_t n = src_(tmp, sizeof(tmp));
    if (n == 0) {
        return false;
    }
    buf_.insert(buf_.end(), tmp, tmp + n);
    return true;
}

std::optional<std::string> HttpReader::line()
{
    for (;;) {
        const auto begin = buf_.begin() + static_cast<ptrdiff_t>(pos_);
        const auto nl = std::find(begin, buf_.end(), '\n');
        if (nl != buf_.end()) {
            std::string s(begin, nl);
            pos_ = static_cast<size_t>(nl - buf_.begin()) + 1;
            if (!s.empty() && s.back() == '\r') {
                s.pop_back();
            }
            return s;
        }
        if (buf_.size() - pos_ > 16384) {
            throw HttpError("header line too long");
        }
        if (!fill()) {
            return std::nullopt;
        }
    }
}

std::optional<HttpHead> HttpReader::read_head()
{
    HttpHead h;
    auto first = line();
    if (!first) {
        return std::nullopt;
    }
    h.first_line = *first;
    for (;;) {
        auto l = line();
        if (!l) {
            throw HttpError("stream ended inside the header");
        }
        if (l->empty()) {
            return h;
        }
        const size_t colon = l->find(':');
        if (colon == std::string::npos) {
            continue;
        }
        std::string name = l->substr(0, colon);
        std::transform(name.begin(), name.end(), name.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        std::string value = l->substr(colon + 1);
        value.erase(0, value.find_first_not_of(" \t"));
        value.erase(value.find_last_not_of(" \t") + 1);
        h.headers[name] = value;
    }
}

void HttpReader::begin_body(const HttpHead &head)
{
    std::string te = head.header("transfer-encoding");
    std::transform(te.begin(), te.end(), te.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    chunked_ = te.find("chunked") != std::string::npos;
    left_ = chunked_ ? 0 : std::strtoull(head.header("content-length").c_str(), nullptr, 10);
    body_end_ = !chunked_ && left_ == 0;
}

size_t HttpReader::take(uint8_t *buf, size_t cap)
{
    if (pos_ == buf_.size() && !fill()) {
        return 0;
    }
    const size_t n = std::min(cap, buf_.size() - pos_);
    std::memcpy(buf, buf_.data() + pos_, n);
    pos_ += n;
    return n;
}

size_t HttpReader::read_body(uint8_t *buf, size_t cap)
{
    if (body_end_) {
        return 0;
    }
    if (chunked_ && left_ == 0) {
        auto size_line = line();
        if (!size_line) {
            throw HttpError("stream ended inside a chunked body");
        }
        left_ = std::strtoull(size_line->c_str(), nullptr, 16);
        if (left_ == 0) {
            while (auto trailer = line()) {     // trailer headers up to an empty line
                if (trailer->empty()) {
                    break;
                }
            }
            body_end_ = true;
            return 0;
        }
    }
    const size_t n = take(buf, static_cast<size_t>(std::min<uint64_t>(cap, left_)));
    if (n == 0) {
        throw HttpError("stream ended inside the body");
    }
    left_ -= n;
    if (left_ == 0) {
        if (chunked_) {
            line();                             // CRLF after the chunk
        } else {
            body_end_ = true;
        }
    }
    return n;
}

std::vector<uint8_t> HttpReader::read_all_body()
{
    std::vector<uint8_t> out;
    uint8_t tmp[16384];
    while (const size_t n = read_body(tmp, sizeof(tmp))) {
        out.insert(out.end(), tmp, tmp + n);
    }
    return out;
}

std::vector<uint8_t> http_response(int status, const std::string &reason,
                                   const std::vector<uint8_t> &body)
{
    const std::string head = "HTTP/1.1 " + std::to_string(status) + " " + reason +
                             "\r\nContent-Type: application/octet-stream" +
                             "\r\nContent-Length: " + std::to_string(body.size()) +
                             "\r\nConnection: close\r\n\r\n";
    std::vector<uint8_t> out(head.begin(), head.end());
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

}  // namespace c5::pc
