// SPDX-License-Identifier: GPL-3.0-or-later
// The sync engine: bridge session, capture loop (16 Hz analysis), model, 60 Hz DTLS output, plus everything the
// settings window needs (areas and lamps, own zones, live colours, pairing, media gate).
#pragma once
#include <QElapsedTimer>
#include <QJsonObject>
#include <QObject>
#include <QTimer>
#include <map>
#include "../capture/wlcapture.h"
#include "../config.h"
#include "../hue/hueclient.h"
#include "../hue/streamer.h"
#include "../model/huesync_model.h"
#include "mediawatch.h"

class Engine : public QObject {
    Q_OBJECT
public:
    // Waiting: switched on, but "only while a video or game plays" and nothing plays: lamps untouched
    enum class State { Idle, Waiting, Starting, Streaming, Stopping, Error };
    explicit Engine(QObject *parent = nullptr);
    ~Engine() override;

    State state() const { return m_state; }
    QString stateName() const;
    QString lastError() const { return m_error; }
    const Config &config() const { return m_cfg; }
    QStringList areaNames(QString *err = nullptr);
    QString infoJson(bool refresh);                 // bridge, areas with lamps and zones, settings, outputs
    QString liveJson(bool withPicture);             // state, status line, fps, lamp colours, thumbnail, pairing

    void start();
    void stop();
    void toggle();
    void setArea(const QString &name);
    void setIntensity(double v);
    void setBrightness(double v);
    void setOutput(const QString &name);
    void setColorSpace(const QString &cs);
    void setReferenceWhite(double nits);
    void setMediaOnly(bool on);
    void setAutoStart(bool on);
    void setZones(const QString &areaId, const QString &json);   // "{}" = back to automatic zones
    void identify(int channelId);
    void pair(const QString &bridgeIp);
    void cancelPair();
    void forget();

signals:
    void stateChanged();

private:
    void setState(State s, const QString &error = QString());
    void fail(const QString &why);
    void beginSession();
    void onStreamerOpened();
    void onStreamerFailed(const QString &why);
    void onFrame();
    void sendTick();
    void onMediaChanged(bool playing);
    void teardown(bool restoreLamps);
    void restartIfActive();
    void saveLater();
    void rebuildZones();
    void onPairTick();
    void refreshAreas(bool force);
    QString statusLine() const;
    static QStringList outputNames();

    Config m_cfg;
    State m_state = State::Idle;
    QString m_error;
    bool m_wanted = false;
    HueClient m_hue;
    Streamer m_streamer;
    WlCapture m_capture;
    MediaWatch m_media;
    QTimer m_captureTimer, m_sendTimer, m_fpsTimer, m_saveTimer, m_pairTimer;
    QElapsedTimer m_clock;
    qint64 m_lastTickNs = 0;
    AreaInfo m_area;
    QByteArray m_appId;
    QList<QJsonObject> m_snapshot;
    std::vector<hs::Channel> m_channels;
    std::map<int, hs::Rect> m_custom;
    hs::LabSmoother m_smoother;
    hs::BlackBarDetector m_bars;
    hs::Preset m_preset = hs::kPresets[1];
    bool m_haveFrame = false;
    // live numbers for the settings window
    int m_capCount = 0, m_sendCount = 0, m_capFps = 0, m_sendFps = 0, m_drops = 0;
    QList<qint64> m_dropTimes;
    std::vector<std::array<double, 4>> m_lastOut;
    hs::Rect m_contentFrac{0, 1, 0, 1};
    int m_identifyChannel = -1;
    qint64 m_identifyUntilMs = 0;
    QElapsedTimer m_uptime;
    // bridge facts, cached
    QList<AreaInfo> m_areas;
    QString m_bridgeName, m_areaError;
    QElapsedTimer m_areasAge;
    bool m_haveAreas = false;
    // pairing
    QString m_pairState = QStringLiteral("idle"), m_pairError, m_pairIp;
    QElapsedTimer m_pairClock;
};
