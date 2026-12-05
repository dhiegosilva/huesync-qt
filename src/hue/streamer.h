// SPDX-License-Identifier: GPL-3.0-or-later
// HueStream v2 over DTLS 1.2 PSK (UDP 2100) using QDtls (OpenSSL backend).
#pragma once
#include <QDtls>
#include <QObject>
#include <QTimer>
#include <QUdpSocket>
#include <array>
#include <vector>

class Streamer : public QObject {
    Q_OBJECT
public:
    explicit Streamer(QObject *parent = nullptr);
    void open(const QString &ip, const QByteArray &applicationId, const QByteArray &presharedKey);
    void close();
    bool isOpen() const { return m_dtls.isConnectionEncrypted(); }
    // one message: [channel, r16, g16, b16] per channel
    bool send(const QByteArray &areaId, const std::vector<std::array<quint16, 4>> &frame);

signals:
    void opened();
    void failed(const QString &why);

private:
    void onRead();
    void fail(const QString &why);
    QUdpSocket m_udp;
    QDtls m_dtls;
    QTimer m_handshakeTimeout;
    QByteArray m_appId, m_key;
    quint8 m_seq = 0;
    bool m_failed = false;
};
