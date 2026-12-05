// SPDX-License-Identifier: GPL-3.0-or-later
#include "net.h"
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

using Clock = std::chrono::steady_clock;

namespace {
int msLeft(Clock::time_point deadline) {
    const auto d = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
    return d < 0 ? 0 : int(d);
}

bool waitFd(int fd, short ev, int ms) {
    pollfd p{fd, ev, 0};
    int r;
    do { r = ::poll(&p, 1, ms); } while (r < 0 && errno == EINTR);
    return r > 0;
}

std::string sslError() {
    char buf[200];
    const unsigned long e = ERR_get_error();
    if (!e) return "unknown TLS error";
    ERR_error_string_n(e, buf, sizeof buf);
    ERR_clear_error();
    return buf;
}

int connectTcp(const std::string &ip, int port, Clock::time_point deadline, std::string *err) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(uint16_t(port));
    if (inet_pton(AF_INET, ip.c_str(), &a.sin_addr) != 1) { *err = "'" + ip + "' is not an IPv4 address"; return -1; }
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) { *err = "cannot create a socket"; return -1; }
    int one = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    if (::connect(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) < 0 && errno != EINPROGRESS) {
        *err = std::string("cannot reach the bridge: ") + std::strerror(errno);
        ::close(fd);
        return -1;
    }
    if (!waitFd(fd, POLLOUT, msLeft(deadline))) { *err = "cannot reach the bridge: timed out"; ::close(fd); return -1; }
    int soerr = 0;
    socklen_t l = sizeof soerr;
    ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &l);
    if (soerr) { *err = std::string("cannot reach the bridge: ") + std::strerror(soerr); ::close(fd); return -1; }
    return fd;
}

std::string hex(const unsigned char *p, size_t n) {
    static const char *d = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; ++i) { s += d[p[i] >> 4]; s += d[p[i] & 15]; }
    return s;
}

// SHA-256 of the DER SubjectPublicKeyInfo of the peer certificate
std::string peerPin(SSL *ssl) {
    X509 *x = SSL_get1_peer_certificate(ssl);
    if (!x) return {};
    unsigned char *der = nullptr;
    const int n = i2d_X509_PUBKEY(X509_get_X509_PUBKEY(x), &der);
    std::string out;
    if (n > 0) {
        unsigned char md[EVP_MAX_MD_SIZE];
        unsigned mdl = 0;
        if (EVP_Digest(der, size_t(n), md, &mdl, EVP_sha256(), nullptr) == 1) out = hex(md, mdl);
    }
    OPENSSL_free(der);
    X509_free(x);
    return out;
}

std::string lower(std::string s) { for (auto &c : s) c = char(std::tolower((unsigned char)c)); return s; }

std::string unchunk(const std::string &in) {
    std::string out;
    size_t pos = 0;
    while (pos < in.size()) {
        const size_t e = in.find("\r\n", pos);
        if (e == std::string::npos) break;
        const size_t len = std::strtoul(in.substr(pos, e - pos).c_str(), nullptr, 16);
        if (len == 0) break;
        out.append(in, e + 2, len);
        pos = e + 2 + len + 2;
    }
    return out;
}
}  // namespace

std::string hexToBytes(const std::string &h) {
    std::string out;
    for (size_t i = 0; i + 1 < h.size(); i += 2) out += char(std::strtol(h.substr(i, 2).c_str(), nullptr, 16));
    return out;
}

HttpResult httpsRequest(const std::string &ip, const std::string &method, const std::string &path, const std::string &body,
                        const std::string &appKey, std::string *pin, int timeoutMs) {
    HttpResult res;
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
    std::string err;
    const int fd = connectTcp(ip, 443, deadline, &err);
    if (fd < 0) { res.error = err; return res; }
    SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
    SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, nullptr);   // pinned below instead
    SSL_CTX_set_options(ctx, SSL_OP_IGNORE_UNEXPECTED_EOF);
    SSL *ssl = SSL_new(ctx);
    SSL_set_fd(ssl, fd);
    SSL_set_connect_state(ssl);
    auto finish = [&](const std::string &e) {
        if (!e.empty()) res.error = e;
        SSL_free(ssl);
        SSL_CTX_free(ctx);
        ::close(fd);
        return res;
    };
    // drive a non-blocking SSL call to completion
    auto run = [&](auto &&call) -> int {
        for (;;) {
            const int r = call();
            if (r > 0) return r;
            const int e = SSL_get_error(ssl, r);
            if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) {
                if (!waitFd(fd, e == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT, msLeft(deadline))) return -2;
                continue;
            }
            return e == SSL_ERROR_ZERO_RETURN ? 0 : -1;
        }
    };
    if (run([&] { return SSL_connect(ssl); }) <= 0) return finish("TLS handshake with the bridge failed: " + sslError());
    const std::string seen = peerPin(ssl);
    if (pin) {
        if (!pin->empty() && seen != *pin)
            return finish("The bridge's certificate changed. If you replaced the bridge, use \"Forget\" and pair again; otherwise someone may be impersonating it.");
        *pin = seen;
    }
    std::string req = method + " " + path + " HTTP/1.0\r\nHost: " + ip + "\r\nAccept: application/json\r\nConnection: close\r\n";
    if (!appKey.empty()) req += "hue-application-key: " + appKey + "\r\n";
    if (!body.empty()) req += "Content-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) + "\r\n";
    req += "\r\n" + body;
    for (size_t off = 0; off < req.size();) {
        const int n = run([&] { return SSL_write(ssl, req.data() + off, int(req.size() - off)); });
        if (n <= 0) return finish("sending the request to the bridge failed");
        off += size_t(n);
    }
    std::string raw;
    char buf[4096];
    for (;;) {
        const int n = run([&] { return SSL_read(ssl, buf, sizeof buf); });
        if (n == -2) return finish("the bridge did not answer in time");
        if (n <= 0) break;   // EOF (HTTP/1.0: the answer ends when the bridge closes)
        raw.append(buf, size_t(n));
        if (raw.size() > (8u << 20)) return finish("answer from the bridge too large");
    }
    const size_t hdrEnd = raw.find("\r\n\r\n");
    if (hdrEnd == std::string::npos) return finish("malformed answer from the bridge");
    const std::string head = raw.substr(0, hdrEnd);
    res.body = raw.substr(hdrEnd + 4);
    if (head.size() > 12) res.status = std::atoi(head.c_str() + head.find(' ') + 1);
    const std::string lh = lower(head);
    if (const size_t p = lh.find("\r\nhue-application-id:"); p != std::string::npos) {
        size_t s = p + 21, e = head.find("\r\n", s);
        std::string v = head.substr(s, e == std::string::npos ? std::string::npos : e - s);
        while (!v.empty() && v.front() == ' ') v.erase(v.begin());
        res.appId = v;
    }
    if (lh.find("transfer-encoding: chunked") != std::string::npos) res.body = unchunk(res.body);
    return finish("");
}

// ------------------------------------------------------------------ DTLS
namespace {
struct PskData { std::string identity, key; };

unsigned pskClient(SSL *ssl, const char *, char *identity, unsigned maxId, unsigned char *psk, unsigned maxPsk) {
    const auto *d = static_cast<PskData *>(SSL_get_app_data(ssl));
    if (!d || d->identity.size() + 1 > maxId || d->key.size() > maxPsk) return 0;
    std::memcpy(identity, d->identity.c_str(), d->identity.size() + 1);
    std::memcpy(psk, d->key.data(), d->key.size());
    return unsigned(d->key.size());
}
thread_local PskData g_psk;
}  // namespace

bool DtlsStream::open(const std::string &ip, const std::string &identity, const std::string &key, int timeoutMs, std::string *err) {
    close();
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(2100);
    if (inet_pton(AF_INET, ip.c_str(), &a.sin_addr) != 1) { *err = "bad bridge address"; return false; }
    m_fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (m_fd < 0 || ::connect(m_fd, reinterpret_cast<sockaddr *>(&a), sizeof a) < 0) { *err = "cannot open the light stream socket"; close(); return false; }
    SSL_CTX *ctx = SSL_CTX_new(DTLS_client_method());
    // the bridge only offers PSK-AES128-GCM-SHA256, which OpenSSL 4 keeps only at security level 0
    SSL_CTX_set_security_level(ctx, 0);
    SSL_CTX_set_min_proto_version(ctx, DTLS1_2_VERSION);
    SSL_CTX_set_max_proto_version(ctx, DTLS1_2_VERSION);
    SSL_CTX_set_cipher_list(ctx, "PSK-AES128-GCM-SHA256");
    SSL_CTX_set_psk_client_callback(ctx, pskClient);
    if (std::getenv("HUESYNC_DEBUG"))   // trace the handshake (never prints the key)
        SSL_CTX_set_info_callback(ctx, [](const SSL *ssl, int where, int ret) {
            std::fprintf(stderr, "dtls: %s %s ret=%d\n", SSL_state_string_long(ssl), (where & SSL_CB_ALERT) ? SSL_alert_desc_string_long(ret) : "", ret);
        });
    m_ctx = ctx;
    SSL *ssl = SSL_new(ctx);
    m_ssl = ssl;
    g_psk = {identity, key};
    SSL_set_app_data(ssl, &g_psk);
    BIO *bio = BIO_new_dgram(m_fd, BIO_NOCLOSE);
    BIO_ctrl(bio, BIO_CTRL_DGRAM_SET_CONNECTED, 0, &a);
    SSL_set_bio(ssl, bio, bio);
    SSL_set_connect_state(ssl);
    for (;;) {
        const int r = SSL_do_handshake(ssl);
        if (r == 1) break;
        const int e = SSL_get_error(ssl, r);
        if (e != SSL_ERROR_WANT_READ && e != SSL_ERROR_WANT_WRITE) { *err = "DTLS handshake failed: " + sslError(); close(); return false; }
        timeval tv{};
        int wait = msLeft(deadline);
        if (DTLSv1_get_timeout(ssl, &tv)) wait = std::min(wait, int(tv.tv_sec * 1000 + tv.tv_usec / 1000) + 1);
        if (msLeft(deadline) == 0) { *err = "DTLS handshake timed out"; close(); return false; }
        if (!waitFd(m_fd, e == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT, wait)) DTLSv1_handle_timeout(ssl);
    }
    g_psk = {};
    SSL_set_app_data(ssl, nullptr);
    return true;
}

bool DtlsStream::send(const unsigned char *data, size_t len, std::string *err) {
    if (!m_ssl) return false;
    const int r = SSL_write(static_cast<SSL *>(m_ssl), data, int(len));
    if (r > 0) return true;
    const int e = SSL_get_error(static_cast<SSL *>(m_ssl), r);
    if (e == SSL_ERROR_WANT_WRITE || e == SSL_ERROR_WANT_READ) return true;   // a dropped packet is fine for a live stream
    if (err) *err = "DTLS write failed: " + sslError();
    return false;
}

bool DtlsStream::drain(std::string *err) {
    if (!m_ssl) return false;
    unsigned char buf[512];
    for (;;) {
        const int r = SSL_read(static_cast<SSL *>(m_ssl), buf, sizeof buf);
        if (r > 0) continue;
        const int e = SSL_get_error(static_cast<SSL *>(m_ssl), r);
        if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) return true;
        if (err) *err = e == SSL_ERROR_ZERO_RETURN ? "the bridge closed the light stream" : "DTLS read failed: " + sslError();
        return false;
    }
}

void DtlsStream::close() {
    if (m_ssl) {
        SSL_shutdown(static_cast<SSL *>(m_ssl));
        SSL_free(static_cast<SSL *>(m_ssl));
        m_ssl = nullptr;
    }
    if (m_ctx) { SSL_CTX_free(static_cast<SSL_CTX *>(m_ctx)); m_ctx = nullptr; }
    if (m_fd >= 0) { ::close(m_fd); m_fd = -1; }
}
