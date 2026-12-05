// SPDX-License-Identifier: GPL-3.0-or-later
// Settings (~/.config/huesync/config.json) and bridge credentials (bridge.json, mode 0600).
#pragma once
#include <QJsonObject>
#include <QString>

struct Config {
    QString area = QStringLiteral("");           // entertainment area name; empty = first area
    QString output;                               // Wayland output name; empty = first non-eDP output
    double intensity = 0.375;                     // 0..1 slider, 0.375 = official "Moderate"
    double brightness = 1.0;                      // 0..1 multiplier on the streamed colour
    QString colorSpace = QStringLiteral("auto");  // auto | srgb | pq (how captured pixels are encoded)
    double referenceWhite = 203.0;                // nits that map to sRGB white when colorSpace is pq
    bool mediaOnly = false;                       // sync only while a video/music/game plays (MPRIS / PipeWire)
    bool autoStart = false;                       // switch the sync on at login (~/.config/autostart/huesync.desktop)
    QJsonObject zones;                            // own zones: areaId -> { channelId -> [left, right, top, bottom] (0..1) }

    static QString dir();
    static Config load();
    void save() const;
};

struct Credentials {
    QString bridgeIp, username, clientKeyHex;
    bool valid() const { return !bridgeIp.isEmpty() && !username.isEmpty() && !clientKeyHex.isEmpty(); }
    static Credentials load();   // never logged or sent anywhere except to the bridge
};
