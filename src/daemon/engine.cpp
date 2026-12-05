// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine.h"
#include <QBuffer>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QStandardPaths>
#include <algorithm>
#include <cmath>

namespace {
QString autostartPath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/autostart/huesync.desktop");
}
QJsonArray rectJson(const hs::Rect &r) { return {r[0], r[1], r[2], r[3]}; }
}  // namespace

Engine::Engine(QObject *parent) : QObject(parent), m_streamer(this), m_capture(this), m_media(this) {
    m_cfg = Config::load();
    m_preset = hs::presetFromSlider(m_cfg.intensity);
    m_uptime.start();
    m_captureTimer.setInterval(int(hs::official::pollingIntervalMs));   // 61 ms analysis cadence
    m_captureTimer.setTimerType(Qt::PreciseTimer);
    connect(&m_captureTimer, &QTimer::timeout, &m_capture, &WlCapture::requestFrame);
    m_sendTimer.setInterval(1000 / int(hs::official::interpolationFps));
    m_sendTimer.setTimerType(Qt::PreciseTimer);
    connect(&m_sendTimer, &QTimer::timeout, this, &Engine::sendTick);
    m_fpsTimer.setInterval(1000);
    connect(&m_fpsTimer, &QTimer::timeout, this, [this] {
        m_capFps = m_capCount; m_sendFps = m_sendCount; m_capCount = m_sendCount = 0;
    });
    m_saveTimer.setSingleShot(true);
    m_saveTimer.setInterval(500);
    connect(&m_saveTimer, &QTimer::timeout, this, [this] { m_cfg.save(); });
    m_pairTimer.setInterval(2000);
    connect(&m_pairTimer, &QTimer::timeout, this, &Engine::onPairTick);
    connect(&m_capture, &WlCapture::frameReady, this, &Engine::onFrame);
    connect(&m_capture, &WlCapture::failed, this, [this](const QString &w) { fail(w); });
    connect(&m_streamer, &Streamer::opened, this, &Engine::onStreamerOpened);
    connect(&m_streamer, &Streamer::failed, this, &Engine::onStreamerFailed);
    connect(&m_media, &MediaWatch::playingChanged, this, &Engine::onMediaChanged);
}

Engine::~Engine() {
    if (m_saveTimer.isActive()) m_cfg.save();
    if (m_state == State::Streaming || m_state == State::Starting) teardown(true);
}

QString Engine::stateName() const {
    switch (m_state) {
    case State::Idle: return QStringLiteral("idle");
    case State::Waiting: return QStringLiteral("waiting");
    case State::Starting: return QStringLiteral("starting");
    case State::Streaming: return QStringLiteral("streaming");
    case State::Stopping: return QStringLiteral("stopping");
    case State::Error: return QStringLiteral("error");
    }
    return {};
}

void Engine::setState(State s, const QString &error) {
    m_state = s;
    m_error = error;
    if (!error.isEmpty()) qWarning().noquote() << "huesyncd:" << error;
    emit stateChanged();
}

void Engine::fail(const QString &why) {
    m_wanted = false;
    m_media.stop();
    teardown(true);
    setState(State::Error, why);
}

void Engine::saveLater() { m_saveTimer.start(); }

QStringList Engine::areaNames(QString *err) {
    QStringList names;
    if (!m_hue.loadCredentials(err)) return names;
    for (const auto &a : m_hue.areas(err)) names << a.name;
    return names;
}

void Engine::toggle() { m_wanted ? stop() : start(); }

// ---------------------------------------------------------------- start / stop
void Engine::start() {
    if (m_wanted && m_state != State::Error) return;
    m_wanted = true;
    if (m_cfg.mediaOnly) {
        m_media.start(false);
        if (!m_media.playing()) { setState(State::Waiting); return; }   // beginSession() follows when something plays
    }
    beginSession();
}

void Engine::stop() {
    m_wanted = false;
    m_media.stop();
    if (m_state == State::Streaming || m_state == State::Starting) teardown(true);
    setState(State::Idle);
}

void Engine::onMediaChanged(bool playing) {
    if (!m_wanted || !m_cfg.mediaOnly) return;
    if (playing && m_state == State::Waiting) beginSession();
    else if (!playing && (m_state == State::Streaming || m_state == State::Starting)) {
        teardown(true);
        setState(State::Waiting);
    }
}

void Engine::beginSession() {
    setState(State::Starting);
    QString err;
    if (!m_hue.loadCredentials(&err)) return fail(err);
    m_appId = m_hue.applicationId(&err);
    if (m_appId.isEmpty()) return fail(err.isEmpty() ? QStringLiteral("no application id from the bridge") : err);
    const auto areas = m_hue.areas(&err);
    if (areas.isEmpty()) return fail(err.isEmpty() ? QStringLiteral("no entertainment areas on the bridge") : err);
    m_area = areas.first();
    for (const auto &a : areas) if (a.name == m_cfg.area) m_area = a;
    m_channels = m_area.channels;
    rebuildZones();
    m_snapshot = m_hue.snapshotLights(m_area.lightIds, &err);

    if (!m_capture.start(m_cfg.output, m_cfg.colorSpace, m_cfg.referenceWhite, &err)) return fail(err);
    qInfo().noquote() << "huesyncd: area" << m_area.name << "output" << m_capture.outputName() << (m_capture.isPq() ? "(HDR/PQ)" : "(SDR)");
    if (!m_hue.setStreaming(m_area.id, true, &err)) { m_capture.stop(); return fail(err); }
    m_smoother.reset();
    m_bars.reset();
    m_haveFrame = false;
    m_drops = 0;
    m_dropTimes.clear();
    m_streamer.open(m_hue.bridgeIp(), m_appId, m_hue.clientKey());   // continues in onStreamerOpened()
}

void Engine::onStreamerOpened() {
    m_clock.start();
    m_lastTickNs = 0;
    m_capCount = m_sendCount = 0;
    m_captureTimer.start();
    m_sendTimer.start();
    m_fpsTimer.start();
    m_capture.requestFrame();
    setState(State::Streaming);
}

// The bridge ended the stream or the network cut it: reconnect (capture keeps running), but not forever
void Engine::onStreamerFailed(const QString &why) {
    if (m_state != State::Streaming && m_state != State::Starting) return;
    const qint64 now = m_uptime.elapsed();
    if (m_state == State::Starting && m_dropTimes.isEmpty()) return fail(why);   // the first handshake failed: say so
    m_dropTimes << now;
    while (!m_dropTimes.isEmpty() && now - m_dropTimes.first() > 120000) m_dropTimes.removeFirst();
    ++m_drops;
    if (m_dropTimes.size() > 3) return fail(QStringLiteral("The light stream keeps breaking (%1)").arg(why));
    qWarning().noquote() << "huesyncd: stream dropped, reconnecting:" << why;
    m_sendTimer.stop();
    m_captureTimer.stop();
    m_streamer.close();
    setState(State::Starting);
    QTimer::singleShot(1000, this, [this] {
        if (m_state != State::Starting) return;
        QString err;
        m_hue.setStreaming(m_area.id, false, &err);
        if (!m_hue.setStreaming(m_area.id, true, &err)) return fail(err);
        m_streamer.open(m_hue.bridgeIp(), m_appId, m_hue.clientKey());
    });
}

// ---------------------------------------------------------------- frames
void Engine::onFrame() {
    const auto &img = m_capture.image();
    const auto content = m_bars.update(img, m_clock.elapsed());
    if (img.width > 0 && img.height > 0)
        m_contentFrac = {double(content[0]) / img.width, double(content[1]) / img.width, double(content[2]) / img.height, double(content[3]) / img.height};
    for (const auto &[ch, rgb] : hs::channelColors(img, m_channels, content, &m_custom)) m_smoother.setTarget(ch, rgb);
    m_smoother.commit();
    m_haveFrame = true;
    ++m_capCount;
}

void Engine::sendTick() {
    if (!m_haveFrame) return;   // nothing captured yet: keep quiet, the bridge tolerates a short silence
    const qint64 now = m_clock.nsecsElapsed();
    const double dtMs = m_lastTickNs ? double(now - m_lastTickNs) / 1e6 : 1000.0 / hs::official::interpolationFps;
    m_lastTickNs = now;
    auto out = m_smoother.step(dtMs, &m_preset);
    // "which lamp is this?": that lamp pulses white for a few seconds
    const qint64 upMs = m_uptime.elapsed();
    if (m_identifyChannel >= 0 && upMs < m_identifyUntilMs) {
        const double v = 255 * (0.5 + 0.5 * std::sin(upMs / 120.0));
        for (auto &c : out) if (int(c[0]) == m_identifyChannel) { c[1] = c[2] = c[3] = v; }
    } else {
        m_identifyChannel = -1;
    }
    m_lastOut = out;
    const double k = m_cfg.brightness * 257;
    std::vector<std::array<quint16, 4>> frame;
    frame.reserve(out.size());
    for (const auto &c : out) {
        auto u16 = [k](double v) { return quint16(std::clamp(std::llround(v * k), 0ll, 65535ll)); };
        frame.push_back({quint16(c[0]), u16(c[1]), u16(c[2]), u16(c[3])});
    }
    if (m_streamer.send(m_area.id.toLatin1(), frame)) ++m_sendCount;
}

// restoreLamps: put the lamps back as they were; the bridge keeps the last streamed colour otherwise
void Engine::teardown(bool restoreLamps) {
    m_captureTimer.stop();
    m_sendTimer.stop();
    m_fpsTimer.stop();
    m_streamer.close();
    m_capture.stop();
    m_lastOut.clear();
    m_capFps = m_sendFps = 0;
    QString err;
    if (!m_area.id.isEmpty()) m_hue.setStreaming(m_area.id, false, &err);
    if (restoreLamps && !m_snapshot.isEmpty()) {
        const auto snap = m_snapshot;
        QTimer::singleShot(400, this, [this, snap] { m_hue.restoreLights(snap); });   // after the bridge left streaming mode
    }
    m_snapshot.clear();
}

void Engine::restartIfActive() {
    if (m_state != State::Streaming && m_state != State::Starting) return;
    teardown(true);
    QTimer::singleShot(600, this, [this] { if (m_wanted) beginSession(); });   // lets the restore finish first
}

// ---------------------------------------------------------------- settings
void Engine::setArea(const QString &name) { m_cfg.area = name; saveLater(); restartIfActive(); emit stateChanged(); }
void Engine::setOutput(const QString &name) { m_cfg.output = name; saveLater(); restartIfActive(); }
void Engine::setColorSpace(const QString &cs) {
    if (cs != "auto" && cs != "srgb" && cs != "pq") return;
    m_cfg.colorSpace = cs; saveLater(); restartIfActive();
}
void Engine::setReferenceWhite(double nits) { m_cfg.referenceWhite = std::clamp(nits, 80.0, 1000.0); saveLater(); restartIfActive(); }
void Engine::setIntensity(double v) {
    m_cfg.intensity = std::clamp(v, 0.0, 1.0); saveLater();
    m_preset = hs::presetFromSlider(m_cfg.intensity);   // live
}
void Engine::setBrightness(double v) { m_cfg.brightness = std::clamp(v, 0.0, 1.0); saveLater(); }   // live

void Engine::setMediaOnly(bool on) {
    m_cfg.mediaOnly = on;
    saveLater();
    if (!m_wanted) return;
    if (on) {
        m_media.start(m_state == State::Streaming || m_state == State::Starting);   // lamps running: the first quiet 8 s end them
    } else {
        m_media.stop();
        if (m_state == State::Waiting) beginSession();
    }
}

void Engine::setAutoStart(bool on) {
    m_cfg.autoStart = on;
    saveLater();
    const QString path = autostartPath();
    if (!on) { QFile::remove(path); return; }
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        f.write("[Desktop Entry]\nType=Application\nName=Hue Sync\nComment=Switch the Hue screen sync on at login\n"
                "Exec=huesyncd --autostart\nNoDisplay=true\n");
}

void Engine::rebuildZones() {
    m_custom.clear();
    const QJsonObject z = m_cfg.zones.value(m_area.id).toObject();
    for (auto it = z.begin(); it != z.end(); ++it) {
        const QJsonArray a = it.value().toArray();
        if (a.size() == 4) m_custom[it.key().toInt()] = {a[0].toDouble(), a[1].toDouble(), a[2].toDouble(), a[3].toDouble()};
    }
}

void Engine::setZones(const QString &areaId, const QString &json) {
    const QJsonObject z = QJsonDocument::fromJson(json.toUtf8()).object();
    QJsonObject clean;
    for (auto it = z.begin(); it != z.end(); ++it) {
        const QJsonArray a = it.value().toArray();
        if (a.size() != 4) continue;
        double x0 = std::clamp(a[0].toDouble(), 0.0, 1.0), x1 = std::clamp(a[1].toDouble(), 0.0, 1.0);
        double y0 = std::clamp(a[2].toDouble(), 0.0, 1.0), y1 = std::clamp(a[3].toDouble(), 0.0, 1.0);
        if (x1 - x0 < 0.02 || y1 - y0 < 0.02) continue;
        clean[it.key()] = QJsonArray{x0, x1, y0, y1};
    }
    if (clean.isEmpty()) m_cfg.zones.remove(areaId);
    else m_cfg.zones[areaId] = clean;
    saveLater();
    if (areaId == m_area.id) rebuildZones();   // a running sync follows at once
}

void Engine::identify(int channelId) {
    if (m_state == State::Streaming && std::any_of(m_channels.begin(), m_channels.end(), [&](const hs::Channel &c) { return c.id == channelId; })) {
        m_identifyChannel = channelId;
        m_identifyUntilMs = m_uptime.elapsed() + 3000;
        return;
    }
    refreshAreas(false);
    for (const auto &a : m_areas)
        for (const auto &ci : a.channelInfo)
            if (ci.id == channelId && a.name == (m_cfg.area.isEmpty() && !m_areas.isEmpty() ? m_areas.first().name : m_cfg.area) && !ci.deviceId.isEmpty()) {
                QString err;
                m_hue.identify(ci.deviceId, &err);
                return;
            }
}

// ---------------------------------------------------------------- pairing
void Engine::pair(const QString &bridgeIp) {
    if (m_wanted || m_state == State::Streaming) stop();
    m_pairIp = bridgeIp.trimmed();
    m_pairError.clear();
    if (m_pairIp.isEmpty()) { m_pairState = QStringLiteral("failed"); m_pairError = QStringLiteral("Enter the bridge's IP address"); emit stateChanged(); return; }
    m_pairState = QStringLiteral("waiting");
    m_pairClock.start();
    m_pairTimer.start();
    emit stateChanged();
    QTimer::singleShot(0, this, &Engine::onPairTick);
}

void Engine::onPairTick() {
    if (m_pairState != QLatin1String("waiting")) return;
    QString err;
    const auto r = HueClient::tryPair(m_pairIp, &err);
    if (r == HueClient::PairResult::Paired) {
        m_pairTimer.stop();
        m_pairState = QStringLiteral("ok");
        m_haveAreas = false;
        emit stateChanged();
    } else if (r == HueClient::PairResult::Failed || m_pairClock.elapsed() > 90000) {
        m_pairTimer.stop();
        m_pairState = QStringLiteral("failed");
        m_pairError = r == HueClient::PairResult::Failed ? err : QStringLiteral("The link button was not pressed within 90 seconds");
        emit stateChanged();
    }
}

void Engine::cancelPair() {
    m_pairTimer.stop();
    m_pairState = QStringLiteral("idle");
    emit stateChanged();
}

void Engine::forget() {
    stop();
    QFile::remove(Config::dir() + QStringLiteral("/bridge.json"));
    m_haveAreas = false;
    m_areas.clear();
    m_bridgeName.clear();
    m_pairState = QStringLiteral("idle");
    m_appId.clear();
    m_hue.forgetCredentials();
    emit stateChanged();
}

// ---------------------------------------------------------------- facts for the settings window
void Engine::refreshAreas(bool force) {
    if (!force && m_haveAreas && m_areasAge.elapsed() < 60000) return;
    QString err;
    if (!m_hue.loadCredentials(&err)) { m_areas.clear(); m_areaError = err; m_haveAreas = false; return; }
    m_areas = m_hue.areas(&err);
    m_areaError = m_areas.isEmpty() ? (err.isEmpty() ? QStringLiteral("No entertainment areas. Create one in the Hue app (Settings → Entertainment areas).") : err) : QString();
    if (m_bridgeName.isEmpty()) m_bridgeName = m_hue.bridgeName();
    m_haveAreas = !m_areas.isEmpty();
    m_areasAge.start();
}

QStringList Engine::outputNames() {
    QStringList out;
    const QDir drm(QStringLiteral("/sys/class/drm"));
    for (const QString &e : drm.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const int dash = e.indexOf('-');
        if (!e.startsWith(QLatin1String("card")) || dash < 0) continue;
        QFile st(drm.filePath(e + QStringLiteral("/status")));
        if (st.open(QIODevice::ReadOnly) && st.readAll().trimmed() == "connected") out << e.mid(dash + 1);
    }
    return out;
}

QString Engine::infoJson(bool refresh) {
    const Credentials cred = Credentials::load();
    QJsonObject o;
    o["paired"] = cred.valid();
    o["bridgeIp"] = cred.bridgeIp;
    QJsonObject s;
    s["area"] = m_cfg.area; s["output"] = m_cfg.output; s["intensity"] = m_cfg.intensity; s["brightness"] = m_cfg.brightness;
    s["colorSpace"] = m_cfg.colorSpace; s["referenceWhite"] = m_cfg.referenceWhite;
    s["mediaOnly"] = m_cfg.mediaOnly; s["autoStart"] = m_cfg.autoStart;
    o["settings"] = s;
    o["outputs"] = QJsonArray::fromStringList(outputNames());
    if (!cred.valid()) return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
    refreshAreas(refresh);
    o["bridgeName"] = m_bridgeName;
    o["areaError"] = m_areaError;
    QJsonArray areas;
    for (const auto &a : m_areas) {
        QJsonObject ao{{"id", a.id}, {"name", a.name}};
        const QJsonObject custom = m_cfg.zones.value(a.id).toObject();
        QJsonArray chans;
        for (size_t i = 0; i < a.channels.size(); ++i) {
            const auto &c = a.channels[i];
            QJsonObject co{{"id", c.id}, {"name", a.channelInfo[i].name}, {"x", c.x}, {"y", c.y}, {"z", c.z},
                           {"auto", rectJson(hs::screenRectForPosition(c.x, c.y, c.z))}};
            const QJsonArray z = custom.value(QString::number(c.id)).toArray();
            if (z.size() == 4) co["zone"] = z;
            chans << co;
        }
        ao["channels"] = chans;
        areas << ao;
    }
    o["areas"] = areas;
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

QString Engine::statusLine() const {
    switch (m_state) {
    case State::Idle: return QStringLiteral("Ready");
    case State::Waiting: return QStringLiteral("Switched on. Waiting for a video or game to play; your lights stay as normal until then.");
    case State::Starting: return m_drops > 0 ? QStringLiteral("Reconnecting to the bridge…") : QStringLiteral("Connecting…");
    case State::Streaming:
        return QStringLiteral("%1 · %2%3 · %4 updates/s · screen %5/s").arg(m_area.name, m_capture.outputName(),
            m_capture.isPq() ? QStringLiteral(" (HDR)") : QString(), QString::number(m_sendFps), QString::number(m_capFps));
    case State::Stopping: return QStringLiteral("Stopping…");
    case State::Error: return m_error;
    }
    return {};
}

QString Engine::liveJson(bool withPicture) {
    QJsonObject o;
    o["state"] = stateName();
    o["error"] = m_error;
    o["status"] = statusLine();
    o["captureFps"] = m_capFps;
    o["sendFps"] = m_sendFps;
    o["drops"] = m_drops;
    o["mediaPlaying"] = m_media.playing();
    o["output"] = m_state == State::Streaming ? m_capture.outputName() : QString();
    o["hdr"] = m_state == State::Streaming && m_capture.isPq();
    o["area"] = m_state == State::Streaming ? m_area.name : QString();
    QJsonObject pr{{"state", m_pairState}, {"error", m_pairError}};
    if (m_pairState == QLatin1String("waiting")) pr["secondsLeft"] = std::max(0, 90 - int(m_pairClock.elapsed() / 1000));
    o["pairing"] = pr;
    QJsonArray colors;
    for (const auto &c : m_lastOut) colors << QJsonArray{int(c[0]), int(std::lround(c[1])), int(std::lround(c[2])), int(std::lround(c[3]))};
    o["colors"] = colors;
    o["content"] = rectJson(m_contentFrac);   // the picture without black bars: left, right, top, bottom
    if (withPicture && m_state == State::Streaming && m_capture.image().width > 0) {
        // a 96 px wide copy of the captured screen for the lamp map in the settings window (nearest neighbour)
        const hs::Image &img = m_capture.image();
        const int w = std::min(96, img.width), h = std::max(1, img.height * w / img.width);
        QByteArray px;
        px.reserve(w * h * 3);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const int sx = x * img.width / w, sy = y * img.height / h;
                for (int c = 0; c < 3; ++c) px.append(char(img.at(sx, sy, c)));
            }
        o["picture"] = QJsonObject{{"w", w}, {"h", h}, {"rgb", QString::fromLatin1(px.toBase64())}};
    }
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}
