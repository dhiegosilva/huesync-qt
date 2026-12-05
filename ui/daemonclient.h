// SPDX-License-Identifier: GPL-3.0-or-later
// Thin asynchronous D-Bus client for huesyncd (org.huesync.Daemon). Never blocks the GUI thread; calling a
// method starts the daemon through D-Bus activation when it is not running yet.
#pragma once
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <functional>

class DaemonClient : public QObject {
    Q_OBJECT
public:
    using JsonCb = std::function<void(const QJsonObject &)>;
    explicit DaemonClient(QObject *parent = nullptr) : QObject(parent) {}

    static bool running() {
        auto *i = QDBusConnection::sessionBus().interface();
        return i && i->isServiceRegistered(QStringLiteral("org.huesync.Daemon"));
    }
    // fire and forget
    void call(const QString &method, const QVariantList &args = {}) {
        QDBusConnection::sessionBus().asyncCall(message(method, args), 60000);
    }
    // method returning a JSON string; cb gets an empty object on failure
    void callJson(const QString &method, const QVariantList &args, JsonCb cb) {
        auto *w = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(message(method, args), 60000), this);
        connect(w, &QDBusPendingCallWatcher::finished, this, [w, cb] {
            QDBusPendingReply<QString> r = *w;
            cb(r.isError() ? QJsonObject() : QJsonDocument::fromJson(r.value().toUtf8()).object());
            w->deleteLater();
        });
    }

private:
    static QDBusMessage message(const QString &method, const QVariantList &args) {
        QDBusMessage m = QDBusMessage::createMethodCall(QStringLiteral("org.huesync.Daemon"), QStringLiteral("/org/huesync/Daemon"),
                                                        QStringLiteral("org.huesync.Daemon1"), method);
        m.setArguments(args);
        return m;
    }
};
