// SPDX-License-Identifier: GPL-3.0-or-later
#include "hueclient.h"
#include <QElapsedTimer>
#include <QHash>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSslError>
#include <QTimer>

HueClient::HueClient(QObject *parent) : QObject(parent) {}

bool HueClient::loadCredentials(QString *err) {
    m_cred = Credentials::load();
    if (!m_cred.valid()) {
        if (err) *err = QStringLiteral("not paired with a Hue bridge (no ~/.config/huesync/bridge.json)");
        return false;
    }
    return true;
}

QByteArray HueClient::clientKey() const { return QByteArray::fromHex(m_cred.clientKeyHex.toLatin1()); }

QJsonObject HueClient::request(const QByteArray &method, const QString &path, const QJsonObject &body, QString *err,
                               QByteArray *appIdHeader) {
    QNetworkRequest req(QUrl(QStringLiteral("https://%1%2").arg(m_cred.bridgeIp, path)));
    req.setRawHeader("hue-application-key", m_cred.username.toUtf8());
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setTransferTimeout(8000);
    const QByteArray payload = body.isEmpty() ? QByteArray() : QJsonDocument(body).toJson(QJsonDocument::Compact);
    QNetworkReply *reply = method == "GET" ? m_nam.get(req) : m_nam.sendCustomRequest(req, method, payload);
    // The bridge presents a certificate signed by Signify's private CA. TODO: pin that CA / the bridge id.
    connect(reply, &QNetworkReply::sslErrors, reply, [reply] { reply->ignoreSslErrors(); });
    QEventLoop loop;
    connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    loop.exec();
    QJsonObject out;
    if (reply->error() != QNetworkReply::NoError) {
        if (err) *err = QStringLiteral("bridge request %1 failed: %2").arg(path, reply->errorString());
    } else {
        if (appIdHeader) *appIdHeader = reply->rawHeader("hue-application-id");
        out = QJsonDocument::fromJson(reply->readAll()).object();
    }
    reply->deleteLater();
    return out;
}

QByteArray HueClient::applicationId(QString *err) {
    if (m_appId.isEmpty()) request("GET", QStringLiteral("/auth/v1"), {}, err, &m_appId);
    return m_appId;
}

QList<AreaInfo> HueClient::areas(QString *err) {
    QList<AreaInfo> out;
    QString firstErr;
    const QJsonObject r = request("GET", QStringLiteral("/clip/v2/resource/entertainment_configuration"), {}, &firstErr);
    if (!firstErr.isEmpty()) { if (err) *err = firstErr; return out; }   // unreachable: do not wait for two more timeouts
    // entertainment service id -> (device id, lamp name), to label the channels
    QHash<QString, QString> deviceName, ownerOf;
    {
        QString e;
        for (const QJsonValue &d : request("GET", QStringLiteral("/clip/v2/resource/device"), {}, &e).value("data").toArray()) {
            const QJsonObject o = d.toObject();
            deviceName[o.value("id").toString()] = o.value("metadata").toObject().value("name").toString();
        }
        for (const QJsonValue &d : request("GET", QStringLiteral("/clip/v2/resource/entertainment"), {}, &e).value("data").toArray()) {
            const QJsonObject o = d.toObject();
            ownerOf[o.value("id").toString()] = o.value("owner").toObject().value("rid").toString();
        }
    }
    for (const QJsonValue &v : r.value("data").toArray()) {
        const QJsonObject o = v.toObject();
        AreaInfo a;
        a.id = o.value("id").toString();
        a.name = o.value("metadata").toObject().value("name").toString();
        for (const QJsonValue &c : o.value("channels").toArray()) {
            const QJsonObject co = c.toObject(), p = co.value("position").toObject();
            a.channels.push_back({co.value("channel_id").toInt(), p.value("x").toDouble(), p.value("y").toDouble(),
                                  p.value("z").toDouble()});
            const QString rid = co.value("members").toArray().first().toObject().value("service").toObject().value("rid").toString();
            const QString dev = ownerOf.value(rid);
            a.channelInfo.push_back({co.value("channel_id").toInt(), deviceName.value(dev), dev});
        }
        // gradient lamps have several channels with the same name: number their segments
        QHash<QString, int> total, seen;
        for (const auto &ci : a.channelInfo) total[ci.name]++;
        for (auto &ci : a.channelInfo) if (!ci.name.isEmpty() && total[ci.name] > 1) ci.name += QStringLiteral(" %1").arg(++seen[ci.name]);
        for (const QJsonValue &l : o.value("light_services").toArray()) a.lightIds << l.toObject().value("rid").toString();
        out << a;
    }
    return out;
}

bool HueClient::setStreaming(const QString &areaId, bool on, QString *err) {
    QString e;
    const QJsonObject r = request("PUT", QStringLiteral("/clip/v2/resource/entertainment_configuration/") + areaId,
                                  {{"action", on ? "start" : "stop"}}, &e);
    if (!e.isEmpty()) { if (err) *err = e; return false; }
    if (!r.value("errors").toArray().isEmpty()) {
        if (err) *err = r.value("errors").toArray().first().toObject().value("description").toString();
        return false;
    }
    return true;
}

QList<QJsonObject> HueClient::snapshotLights(const QStringList &lightIds, QString *err) {
    QList<QJsonObject> out;
    for (const QString &id : lightIds) {
        const QJsonArray d = request("GET", QStringLiteral("/clip/v2/resource/light/") + id, {}, err).value("data").toArray();
        if (!d.isEmpty()) out << d.first().toObject();
    }
    return out;
}

void HueClient::restoreLights(const QList<QJsonObject> &snapshot) {
    for (const QJsonObject &l : snapshot) {
        QJsonObject body{{"on", l.value("on")}, {"dimming", QJsonObject{{"brightness", l.value("dimming").toObject().value("brightness")}}}};
        const QJsonObject ct = l.value("color_temperature").toObject();
        if (!ct.value("mirek").isNull() && !ct.value("mirek").isUndefined())
            body["color_temperature"] = QJsonObject{{"mirek", ct.value("mirek")}};
        else if (l.contains("color"))
            body["color"] = QJsonObject{{"xy", l.value("color").toObject().value("xy")}};
        QString e;
        request("PUT", QStringLiteral("/clip/v2/resource/light/") + l.value("id").toString(), body, &e);
    }
}

#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QHostInfo>
#include <QSaveFile>
#include <QThread>

HueClient::PairResult HueClient::tryPair(const QString &bridgeIp, QString *err) {
    QNetworkAccessManager nam;
    QNetworkRequest req(QUrl(QStringLiteral("https://%1/api").arg(bridgeIp)));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setTransferTimeout(4000);
    QNetworkReply *reply = nam.post(req, QJsonDocument(QJsonObject{
        {"devicetype", QStringLiteral("huesync-qt#%1").arg(QHostInfo::localHostName().left(19))},
        {"generateclientkey", true}}).toJson(QJsonDocument::Compact));
    QObject::connect(reply, &QNetworkReply::sslErrors, reply, [reply] { reply->ignoreSslErrors(); });
    QEventLoop loop;
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    loop.exec();
    PairResult res = PairResult::Failed;
    if (reply->error() != QNetworkReply::NoError) {
        if (err) *err = QStringLiteral("cannot reach the bridge at %1: %2").arg(bridgeIp, reply->errorString());
    } else {
        const QJsonObject o = QJsonDocument::fromJson(reply->readAll()).array().first().toObject();
        if (o.contains("success")) {
            const QJsonObject s = o.value("success").toObject();
            QDir().mkpath(Config::dir());
            QSaveFile f(Config::dir() + QStringLiteral("/bridge.json"));
            f.setDirectWriteFallback(false);
            if (f.open(QIODevice::WriteOnly)) {
                f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
                f.write(QJsonDocument(QJsonObject{{"bridge_ip", bridgeIp}, {"username", s.value("username")},
                                                  {"clientkey", s.value("clientkey")}}).toJson());
                if (f.commit()) res = PairResult::Paired;
            }
            if (res != PairResult::Paired && err) *err = QStringLiteral("cannot write bridge.json");
        } else {
            const QJsonObject e = o.value("error").toObject();
            if (e.value("type").toInt() == 101) res = PairResult::ButtonNotPressed;
            if (err) *err = e.value("description").toString(QStringLiteral("link button not pressed"));
        }
    }
    reply->deleteLater();
    return res;
}

bool HueClient::pair(const QString &bridgeIp, int timeoutSec, QString *err) {
    QElapsedTimer t;
    t.start();
    QString last;
    while (t.elapsed() < timeoutSec * 1000) {
        const PairResult r = tryPair(bridgeIp, &last);
        if (r == PairResult::Paired) return true;
        if (r == PairResult::Failed) { if (err) *err = last; return false; }
        QThread::msleep(2000);
    }
    if (err) *err = last.isEmpty() ? QStringLiteral("link button not pressed") : last;
    return false;
}

QString HueClient::bridgeName() {
    QString e;
    return request("GET", QStringLiteral("/api/config"), {}, &e).value("name").toString();
}

bool HueClient::identify(const QString &deviceId, QString *err) {
    QString e;
    request("PUT", QStringLiteral("/clip/v2/resource/device/") + deviceId, {{"identify", QJsonObject{{"action", "identify"}}}}, &e);
    if (!e.isEmpty() && err) *err = e;
    return e.isEmpty();
}
