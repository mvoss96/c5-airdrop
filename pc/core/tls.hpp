// TLS for AirDrop with OpenSSL: the program's self-signed certificate, and TLS carried
// over a connection of the stick through memory BIOs.
#pragma once
#include <cstdint>
#include <filesystem>
#include <span>
#include <stdexcept>
#include <string>

#include "link.hpp"

typedef struct ssl_ctx_st SSL_CTX;
typedef struct ssl_st SSL;
typedef struct bio_st BIO;

namespace c5::pc {

class TlsError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// The program's certificate and key. iOS ignores /Ask from a sender whose certificate has
// an EC key, but accepts RSA (lessons.md), so it is RSA 2048, self-signed.
class TlsContext {
public:
    // Load rsa-cert.pem and rsa-key.pem from dir, or create them; server or client role.
    TlsContext(const std::filesystem::path &dir, const std::string &name, bool server);
    ~TlsContext();
    TlsContext(const TlsContext &) = delete;
    TlsContext &operator=(const TlsContext &) = delete;

    SSL_CTX *get() const { return ctx_; }

private:
    SSL_CTX *ctx_ = nullptr;
};

// TLS over one stick connection.
class TlsStream {
public:
    TlsStream(const TlsContext &ctx, Conn &conn, bool server);
    ~TlsStream();
    TlsStream(const TlsStream &) = delete;
    TlsStream &operator=(const TlsStream &) = delete;

    // Throws TlsError, LinkError (LinkTimeout if the peer is silent for timeout).
    void handshake(Millis timeout = 10s);
    // Plain bytes, at most cap; 0 once the peer closed. Throws LinkTimeout after timeout.
    size_t read(uint8_t *buf, size_t cap, Millis timeout);
    void write(std::span<const uint8_t> data);
    // Send close_notify and Done.
    void close();

    std::string version() const;

private:
    void flush();                               // pass what OpenSSL wrote on to the stick
    bool pull(Millis timeout);                  // feed received bytes to OpenSSL; false at end

    Conn &conn_;
    SSL *ssl_ = nullptr;
    BIO *in_ = nullptr;                         // owned by ssl_
    BIO *out_ = nullptr;
    bool peer_closed_ = false;
};

}  // namespace c5::pc
