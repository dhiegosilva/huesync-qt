// SPDX-License-Identifier: GPL-3.0-or-later
// Streams a fixed colour to a Hue entertainment area over DTLS 1.2 PSK (HueStream v2).
// The area must already be started (action "start") - tools/hue-stream-test.py does that.
// usage: huesync-dtls-test <ip> <application-id> <clientkey-hex> <area-uuid> <channels> <r16> <g16> <b16> <seconds>
// Secrets come in through the environment would be nicer; this is a test tool only.
#include <QCoreApplication>
#include <QDtls>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QSslPreSharedKeyAuthenticator>
#include <QSslConfiguration>
#include <QSslCipher>
#include <QTimer>
#include <QUdpSocket>
#include <QDebug>

class Streamer : public QObject {
public:
    Streamer(QString ip, QByteArray appId, QByteArray key, QByteArray area, int channels,
             quint16 r, quint16 g, quint16 b, int seconds)
        : m_ip(ip), m_appId(appId), m_key(key), m_area(area), m_channels(channels),
          m_r(r), m_g(g), m_b(b), m_seconds(seconds), m_dtls(QSslSocket::SslClientMode) {
        auto cfg = QSslConfiguration::defaultDtlsConfiguration();
        cfg.setPeerVerifyMode(QSslSocket::VerifyNone);
        cfg.setProtocol(QSsl::DtlsV1_2);
        // Qt tags this cipher "TLSv1.2"; take the object Qt itself lists instead of building one
        QList<QSslCipher> ciphers;
        for (const auto &c : QSslConfiguration::supportedCiphers())
            if (c.name() == QLatin1String("PSK-AES128-GCM-SHA256")) ciphers << c;
        cfg.setCiphers(ciphers);
        m_dtls.setDtlsConfiguration(cfg);
        m_dtls.setPeer(QHostAddress(m_ip), 2100);
        connect(&m_dtls, &QDtls::pskRequired, this, [this](QSslPreSharedKeyAuthenticator *a) {
            a->setIdentity(m_appId);
            a->setPreSharedKey(m_key);
        });
        connect(&m_dtls, &QDtls::handshakeTimeout, this, [this] { m_dtls.handleTimeout(&m_udp); });
        connect(&m_udp, &QUdpSocket::readyRead, this, &Streamer::onRead);
        m_udp.connectToHost(QHostAddress(m_ip), 2100);
        if (!m_dtls.doHandshake(&m_udp))
            fail("handshake start: " + m_dtls.dtlsErrorString());
        m_hsTimer.setSingleShot(true);
        connect(&m_hsTimer, &QTimer::timeout, this, [this] { fail("handshake timed out"); });
        m_hsTimer.start(8000);
    }

private:
    void fail(const QString &why) { qWarning().noquote() << "FAIL:" << why; QCoreApplication::exit(2); }

    void onRead() {
        while (m_udp.hasPendingDatagrams()) {
            QByteArray d(m_udp.pendingDatagramSize(), Qt::Uninitialized);
            m_udp.readDatagram(d.data(), d.size());
            if (m_dtls.isConnectionEncrypted()) { m_dtls.decryptDatagram(&m_udp, d); continue; }
            if (!m_dtls.doHandshake(&m_udp, d)) {
                if (m_dtls.dtlsError() != QDtlsError::NoError && m_dtls.handshakeState() != QDtls::HandshakeInProgress)
                    return fail("handshake: " + m_dtls.dtlsErrorString());
            }
            if (m_dtls.isConnectionEncrypted()) {
                m_hsTimer.stop();
                qInfo() << "DTLS established, cipher" << m_dtls.sessionCipher().name();
                m_clock.start();
                connect(&m_tick, &QTimer::timeout, this, &Streamer::send);
                m_tick.start(40); // 25 messages/s; the bridge forwards to lamps at ~25 Hz
            }
        }
    }

    void send() {
        if (m_clock.elapsed() > m_seconds * 1000) {
            qInfo() << "sent" << m_seq << "messages";
            m_dtls.shutdown(&m_udp);
            QCoreApplication::quit();
            return;
        }
        QByteArray p("HueStream", 9);
        p.append(char(2)).append(char(0));          // API version 2.0
        p.append(char(m_seq++ & 0xff));             // sequence
        p.append(char(0)).append(char(0));          // reserved
        p.append(char(0));                          // colour space 0 = RGB
        p.append(char(0));                          // reserved
        p.append(m_area.left(36));                  // entertainment configuration id
        for (int ch = 0; ch < m_channels; ++ch) {
            p.append(char(ch));
            for (quint16 v : {m_r, m_g, m_b}) { p.append(char(v >> 8)); p.append(char(v & 0xff)); }
        }
        if (m_dtls.writeDatagramEncrypted(&m_udp, p) < 0)
            fail("write: " + m_dtls.dtlsErrorString());
    }

    QString m_ip; QByteArray m_appId, m_key, m_area; int m_channels; quint16 m_r, m_g, m_b; int m_seconds;
    QUdpSocket m_udp; QDtls m_dtls; QTimer m_hsTimer, m_tick; QElapsedTimer m_clock; int m_seq = 0;
};

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    if (argc != 10) { qWarning() << "usage: ip appid keyhex area channels r16 g16 b16 seconds"; return 1; }
    Streamer s(argv[1], argv[2], QByteArray::fromHex(argv[3]), argv[4], atoi(argv[5]),
               quint16(atoi(argv[6])), quint16(atoi(argv[7])), quint16(atoi(argv[8])), atoi(argv[9]));
    return app.exec();
}
