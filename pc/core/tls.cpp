#include "tls.hpp"

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include <fstream>
#include <iterator>

namespace c5::pc {

namespace fs = std::filesystem;

namespace {

std::string ssl_errors()
{
    std::string out;
    char buf[256];
    while (const unsigned long e = ERR_get_error()) {
        ERR_error_string_n(e, buf, sizeof(buf));
        out += out.empty() ? "" : "; ";
        out += buf;
    }
    return out.empty() ? "unknown error" : out;
}

// PEM text goes through memory BIOs and C++ streams: OpenSSL's DLLs on Windows must not
// be handed a FILE* from another C runtime.
std::string read_text(const fs::path &p)
{
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
}

template <class Write>
bool write_pem(const fs::path &p, Write write)
{
    BIO *mem = BIO_new(BIO_s_mem());
    const bool ok = write(mem) == 1;
    char *data = nullptr;
    const long n = BIO_get_mem_data(mem, &data);
    if (ok) {
        std::ofstream(p, std::ios::binary).write(data, n);
    }
    BIO_free(mem);
    return ok && fs::exists(p);
}

BIO *mem_bio(const std::string &s)
{
    return BIO_new_mem_buf(s.data(), static_cast<int>(s.size()));
}

// Create a self-signed RSA 2048 certificate valid for ten years.
void create_identity(const fs::path &cert_path, const fs::path &key_path, const std::string &name)
{
    EVP_PKEY *key = EVP_RSA_gen(2048);
    X509 *x = X509_new();
    if (!key || !x) {
        throw TlsError("cannot create a key: " + ssl_errors());
    }
    X509_set_version(x, 2);
    uint8_t serial[16];
    RAND_bytes(serial, sizeof(serial));
    serial[0] &= 0x7f;                          // positive
    BIGNUM *bn = BN_bin2bn(serial, sizeof(serial), nullptr);
    BN_to_ASN1_INTEGER(bn, X509_get_serialNumber(x));
    BN_free(bn);
    X509_gmtime_adj(X509_getm_notBefore(x), -24L * 3600);
    X509_gmtime_adj(X509_getm_notAfter(x), 3650L * 24 * 3600);
    X509_NAME *subject = X509_get_subject_name(x);
    X509_NAME_add_entry_by_txt(subject, "CN", MBSTRING_UTF8,
                               reinterpret_cast<const unsigned char *>(name.c_str()), -1, -1, 0);
    X509_set_issuer_name(x, subject);
    X509_set_pubkey(x, key);
    if (!X509_sign(x, key, EVP_sha256())) {
        throw TlsError("cannot sign the certificate: " + ssl_errors());
    }
    const bool ok =
        write_pem(key_path, [&](BIO *b) {
            return PEM_write_bio_PrivateKey(b, key, nullptr, nullptr, 0, nullptr, nullptr);
        }) &&
        write_pem(cert_path, [&](BIO *b) { return PEM_write_bio_X509(b, x); });
    X509_free(x);
    EVP_PKEY_free(key);
    if (!ok) {
        throw TlsError("cannot write the certificate files");
    }
}

}  // namespace

TlsContext::TlsContext(const fs::path &dir, const std::string &name, bool server)
{
    fs::create_directories(dir);
    const fs::path cert = dir / "rsa-cert.pem", key = dir / "rsa-key.pem";
    if (!fs::exists(cert) || !fs::exists(key)) {
        create_identity(cert, key, name);
    }
    ctx_ = SSL_CTX_new(server ? TLS_server_method() : TLS_client_method());
    if (!ctx_) {
        throw TlsError("cannot create a TLS context: " + ssl_errors());
    }
    // Both roles present the certificate; neither side checks the other's (Everyone mode).
    const std::string cert_pem = read_text(cert), key_pem = read_text(key);
    BIO *cb = mem_bio(cert_pem), *kb = mem_bio(key_pem);
    X509 *x = PEM_read_bio_X509(cb, nullptr, nullptr, nullptr);
    EVP_PKEY *k = PEM_read_bio_PrivateKey(kb, nullptr, nullptr, nullptr);
    BIO_free(cb);
    BIO_free(kb);
    const bool ok = x && k && SSL_CTX_use_certificate(ctx_, x) == 1 &&
                    SSL_CTX_use_PrivateKey(ctx_, k) == 1;
    X509_free(x);
    EVP_PKEY_free(k);
    if (!ok) {
        throw TlsError("cannot load the certificate: " + ssl_errors());
    }
    SSL_CTX_set_verify(ctx_, SSL_VERIFY_NONE, nullptr);
}

TlsContext::~TlsContext()
{
    SSL_CTX_free(ctx_);
}

TlsStream::TlsStream(const TlsContext &ctx, Conn &conn, bool server) : conn_(conn)
{
    ssl_ = SSL_new(ctx.get());
    in_ = BIO_new(BIO_s_mem());
    out_ = BIO_new(BIO_s_mem());
    SSL_set_bio(ssl_, in_, out_);
    if (server) {
        SSL_set_accept_state(ssl_);
    } else {
        SSL_set_connect_state(ssl_);
    }
}

TlsStream::~TlsStream()
{
    SSL_free(ssl_);                             // frees both BIOs
}

void TlsStream::flush()
{
    uint8_t buf[16384];
    while (BIO_ctrl_pending(out_) > 0) {
        const int n = BIO_read(out_, buf, sizeof(buf));
        if (n <= 0) {
            break;
        }
        conn_.send({buf, static_cast<size_t>(n)});
    }
}

bool TlsStream::pull(Millis timeout)
{
    const std::vector<uint8_t> data = conn_.recv(timeout);
    if (data.empty()) {
        peer_closed_ = true;
        return false;
    }
    BIO_write(in_, data.data(), static_cast<int>(data.size()));
    return true;
}

void TlsStream::handshake(Millis timeout)
{
    for (;;) {
        const int r = SSL_do_handshake(ssl_);
        flush();
        if (r == 1) {
            return;
        }
        if (SSL_get_error(ssl_, r) != SSL_ERROR_WANT_READ) {
            throw TlsError("TLS handshake failed: " + ssl_errors());
        }
        if (!pull(timeout)) {
            throw TlsError("connection closed during the TLS handshake");
        }
    }
}

size_t TlsStream::read(uint8_t *buf, size_t cap, Millis timeout)
{
    for (;;) {
        const int r = SSL_read(ssl_, buf, static_cast<int>(cap));
        if (r > 0) {
            return static_cast<size_t>(r);
        }
        const int e = SSL_get_error(ssl_, r);
        flush();                                // e.g. a key update answer
        if (e == SSL_ERROR_ZERO_RETURN) {
            return 0;                           // close_notify
        }
        if (e != SSL_ERROR_WANT_READ) {
            throw TlsError("TLS read failed: " + ssl_errors());
        }
        if (peer_closed_ || !pull(timeout)) {
            return 0;
        }
    }
}

void TlsStream::write(std::span<const uint8_t> data)
{
    while (!data.empty()) {
        const int r = SSL_write(ssl_, data.data(), static_cast<int>(data.size()));
        if (r <= 0) {
            throw TlsError("TLS write failed: " + ssl_errors());
        }
        data = data.subspan(static_cast<size_t>(r));
        flush();
    }
}

void TlsStream::close()
{
    try {
        SSL_shutdown(ssl_);
        flush();
        conn_.done();
    } catch (const LinkError &) {
        // the connection is gone already
    }
}

std::string TlsStream::version() const
{
    return SSL_get_version(ssl_);
}

}  // namespace c5::pc
