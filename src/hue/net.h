// SPDX-License-Identifier: GPL-3.0-or-later
// Network pieces on plain sockets + OpenSSL: a tiny blocking HTTPS client for the bridge's REST API and the
// DTLS-PSK stream (HueStream). Both block, so the daemon only calls them from its worker thread.
#pragma once
#include <string>
#include <vector>

struct HttpResult {
    int status = 0;
    std::string body, appId;   // appId = hue-application-id response header
    std::string error;         // empty when the request went through (any HTTP status)
};

// HTTP/1.0 request over TLS. The bridge's certificate is signed by Signify's private CA, so it is not checked
// against a CA store. Instead its public key is pinned: *pin in = expected SHA-256 of the key (hex), empty =
// first contact, accept; *pin out = the key seen. A different key than the pinned one is refused.
HttpResult httpsRequest(const std::string &ip, const std::string &method, const std::string &path, const std::string &body,
                        const std::string &appKey, std::string *pin, int timeoutMs = 8000);

class DtlsStream {
public:
    DtlsStream() = default;
    DtlsStream(const DtlsStream &) = delete;
    DtlsStream &operator=(const DtlsStream &) = delete;
    ~DtlsStream() { close(); }
    // Blocking handshake (PSK: identity = application id, key = raw bytes). Returns false and fills err on failure.
    bool open(const std::string &ip, const std::string &identity, const std::string &key, int timeoutMs, std::string *err);
    bool isOpen() const { return m_ssl != nullptr; }
    bool send(const unsigned char *data, size_t len, std::string *err);
    int fd() const { return m_fd; }
    bool drain(std::string *err);   // reads and drops whatever the bridge sent; false = the bridge closed the stream
    void close();

private:
    int m_fd = -1;
    void *m_ctx = nullptr, *m_ssl = nullptr;
};

std::string hexToBytes(const std::string &hex);
