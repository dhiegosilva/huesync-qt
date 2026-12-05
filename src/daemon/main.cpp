// SPDX-License-Identifier: GPL-3.0-or-later
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDebug>
#include <QTimer>
#include <csignal>
#include "dbus.h"

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("huesyncd"));
    if (argc > 1 && QByteArray(argv[1]) == "--pair") {
        if (argc < 3) { qWarning() << "usage: huesyncd --pair <bridge-ip>   (then press the link button on the bridge)"; return 1; }
        qInfo().noquote() << "Press the round link button on the Hue bridge now (waiting up to 90 s)...";
        QString err;
        if (!HueClient::pair(QString::fromLocal8Bit(argv[2]), qEnvironmentVariableIntValue("HUESYNC_PAIR_TIMEOUT") ? qEnvironmentVariableIntValue("HUESYNC_PAIR_TIMEOUT") : 90, &err)) { qWarning().noquote() << "pairing failed:" << err; return 2; }
        qInfo().noquote() << "Paired. Credentials saved to" << Config::dir() + "/bridge.json";
        return 0;
    }
    Engine engine;
    new DaemonAdaptor(&engine);
    auto bus = QDBusConnection::sessionBus();
    if (!bus.registerService(QStringLiteral("org.huesync.Daemon")) ||
        !bus.registerObject(QStringLiteral("/org/huesync/Daemon"), &engine)) {
        qCritical() << "huesyncd: cannot own org.huesync.Daemon on the session bus (already running?)";
        return 1;
    }
    // stop cleanly (lamps restored) on SIGTERM/SIGINT
    auto quit = [](int) { QCoreApplication::quit(); };
    std::signal(SIGTERM, quit);
    std::signal(SIGINT, quit);
    if (argc > 1 && QByteArray(argv[1]) == "--start") engine.start();
    // at login: give the desktop (compositor, monitor layout) a moment, then switch the sync on
    if (argc > 1 && QByteArray(argv[1]) == "--autostart") QTimer::singleShot(4000, &engine, [&engine] { engine.start(); });
    return app.exec();
}
