// SPDX-License-Identifier: GPL-3.0-or-later
// Philips Hue bridge REST API v2 (HTTPS). Calls block (nested event loop) with a timeout; they are
// only used to start/stop streaming and to read areas, never while colours are being sent.
#pragma once
#include <QJsonObject>
#include <QList>
#include <QNetworkAccessManager>
#include <QObject>
#include <QStringList>
#include "../config.h"
#include "../model/huesync_model.h"

struct ChannelInfo {
    int id = 0;
    QString name;       // the lamp's name ("Hue play 1", gradient lamps: "Strip 1", "Strip 2", ...)
    QString deviceId;   // for "identify"
};

struct AreaInfo {
    QString id, name;
    std::vector<hs::Channel> channels;
    std::vector<ChannelInfo> channelInfo;   // same order as channels
    QStringList lightIds;
};

class HueClient : public QObject {
    Q_OBJECT
public:
    explicit HueClient(QObject *parent = nullptr);
    bool loadCredentials(QString *err);
    void forgetCredentials() { m_cred = {}; m_appId.clear(); }
    QByteArray applicationId(QString *err);     // identity for the DTLS PSK
    QByteArray clientKey() const;               // raw PSK bytes
    QString bridgeIp() const { return m_cred.bridgeIp; }
    QList<AreaInfo> areas(QString *err);
    bool setStreaming(const QString &areaId, bool on, QString *err);
    // One-time pairing: polls the bridge until its link button is pressed (or timeoutSec passed), then
    // stores the credentials in ~/.config/huesync/bridge.json (mode 0600).
    static bool pair(const QString &bridgeIp, int timeoutSec, QString *err);
    enum class PairResult { Paired, ButtonNotPressed, Failed };
    static PairResult tryPair(const QString &bridgeIp, QString *err);   // one attempt, stores bridge.json on success
    QString bridgeName();                       // from the bridge's /api/config (no key needed)
    bool identify(const QString &deviceId, QString *err);   // let the lamp breathe once (not while streaming it)
    QList<QJsonObject> snapshotLights(const QStringList &lightIds, QString *err);
    void restoreLights(const QList<QJsonObject> &snapshot);   // best effort

private:
    QJsonObject request(const QByteArray &method, const QString &path, const QJsonObject &body, QString *err,
                        QByteArray *appIdHeader = nullptr);
    QNetworkAccessManager m_nam;
    Credentials m_cred;
    QByteArray m_appId;
};
