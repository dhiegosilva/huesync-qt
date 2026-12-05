// SPDX-License-Identifier: GPL-3.0-or-later
#include "config.h"
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStandardPaths>

QString Config::dir() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/huesync");
}

static QJsonObject readJson(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}

Config Config::load() {
    Config c;
    const QJsonObject o = readJson(dir() + QStringLiteral("/config.json"));
    c.area = o.value("area").toString(c.area);
    c.output = o.value("output").toString(c.output);
    c.intensity = o.value("intensity").toDouble(c.intensity);
    c.brightness = o.value("brightness").toDouble(c.brightness);
    c.colorSpace = o.value("colorSpace").toString(c.colorSpace);
    c.referenceWhite = o.value("referenceWhite").toDouble(c.referenceWhite);
    c.mediaOnly = o.value("mediaOnly").toBool(c.mediaOnly);
    c.autoStart = o.value("autoStart").toBool(c.autoStart);
    c.zones = o.value("zones").toObject();
    return c;
}

void Config::save() const {
    QDir().mkpath(dir());
    QSaveFile f(dir() + QStringLiteral("/config.json"));
    if (!f.open(QIODevice::WriteOnly)) return;
    f.write(QJsonDocument(QJsonObject{{"area", area}, {"output", output}, {"intensity", intensity},
                                      {"brightness", brightness}, {"colorSpace", colorSpace},
                                      {"referenceWhite", referenceWhite}, {"mediaOnly", mediaOnly},
                                      {"autoStart", autoStart}, {"zones", zones}}).toJson());
    f.commit();
}

Credentials Credentials::load() {
    const QJsonObject o = readJson(Config::dir() + QStringLiteral("/bridge.json"));
    return {o.value("bridge_ip").toString(), o.value("username").toString(), o.value("clientkey").toString()};
}
