// SPDX-License-Identifier: GPL-3.0-or-later
#include "streamer.h"
#include <QHostAddress>
#include <QSslCipher>
#include <QSslConfiguration>
#include <QSslPreSharedKeyAuthenticator>

Streamer::Streamer(QObject *parent) : QObject(parent), m_dtls(QSslSocket::SslClientMode) {
    auto cfg = QSslConfiguration::defaultDtlsConfiguration();
    cfg.setPeerVerifyMode(QSslSocket::VerifyNone);   // authenticated by the pre-shared key
    cfg.setProtocol(QSsl::DtlsV1_2);
    // Qt tags this cipher "TLSv1.2": take the object Qt itself lists, a hand-built DtlsV1_2 one is rejected
    QList<QSslCipher> ciphers;
    for (const auto &c : QSslConfiguration::supportedCiphers())
        if (c.name() == QLatin1String("PSK-AES128-GCM-SHA256")) ciphers << c;
    cfg.setCiphers(ciphers);
    m_dtls.setDtlsConfiguration(cfg);
    connect(&m_dtls, &QDtls::pskRequired, this, [this](QSslPreSharedKeyAuthenticator *a) {
        a->setIdentity(m_appId);
        a->setPreSharedKey(m_key);
    });
    connect(&m_dtls, &QDtls::handshakeTimeout, this, [this] { m_dtls.handleTimeout(&m_udp); });
    connect(&m_udp, &QUdpSocket::readyRead, this, &Streamer::onRead);
    m_handshakeTimeout.setSingleShot(true);
    connect(&m_handshakeTimeout, &QTimer::timeout, this, [this] { fail(QStringLiteral("DTLS handshake timed out")); });
}

void Streamer::open(const QString &ip, const QByteArray &applicationId, const QByteArray &presharedKey) {
    close();
    m_failed = false;
    m_appId = applicationId;
    m_key = presharedKey;
    m_dtls.setPeer(QHostAddress(ip), 2100);
    m_udp.connectToHost(QHostAddress(ip), 2100);
    if (!m_dtls.doHandshake(&m_udp)) { fail(QStringLiteral("DTLS start: ") + m_dtls.dtlsErrorString()); return; }
    m_handshakeTimeout.start(8000);
}

void Streamer::close() {
    m_handshakeTimeout.stop();
    if (m_dtls.isConnectionEncrypted()) m_dtls.shutdown(&m_udp);
    m_udp.abort();
    m_dtls.abortHandshake(&m_udp);
}

void Streamer::fail(const QString &why) {
    if (m_failed) return;
    m_failed = true;
    m_handshakeTimeout.stop();
    emit failed(why);
}

void Streamer::onRead() {
    while (m_udp.hasPendingDatagrams()) {
        QByteArray d(m_udp.pendingDatagramSize(), Qt::Uninitialized);
        m_udp.readDatagram(d.data(), d.size());
        if (m_dtls.isConnectionEncrypted()) { m_dtls.decryptDatagram(&m_udp, d); continue; }
        if (!m_dtls.doHandshake(&m_udp, d) && m_dtls.dtlsError() != QDtlsError::NoError &&
            m_dtls.handshakeState() != QDtls::HandshakeInProgress) {
            fail(QStringLiteral("DTLS handshake: ") + m_dtls.dtlsErrorString());
            return;
        }
        if (m_dtls.isConnectionEncrypted()) {
            m_handshakeTimeout.stop();
            emit opened();
        }
    }
}

bool Streamer::send(const QByteArray &areaId, const std::vector<std::array<quint16, 4>> &frame) {
    if (!m_dtls.isConnectionEncrypted()) return false;
    QByteArray p("HueStream", 9);
    p.append(char(2)).append(char(0));    // API version 2.0
    p.append(char(m_seq++));
    p.append(char(0)).append(char(0));    // reserved
    p.append(char(0));                    // colour space 0 = RGB
    p.append(char(0));                    // reserved
    p.append(areaId.left(36));
    for (const auto &c : frame) {
        p.append(char(c[0]));
        for (int k = 1; k <= 3; ++k) { p.append(char(c[k] >> 8)); p.append(char(c[k] & 0xff)); }
    }
    if (m_dtls.writeDatagramEncrypted(&m_udp, p) < 0) { fail(QStringLiteral("DTLS write: ") + m_dtls.dtlsErrorString()); return false; }
    return true;
}
