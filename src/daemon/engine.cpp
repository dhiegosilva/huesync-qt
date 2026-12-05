// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {
int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
int64_t nowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
uint64_t nowUs(sd_event *ev) {
    uint64_t t = 0;
    sd_event_now(ev, CLOCK_MONOTONIC, &t);
    return t;
}
std::string autostartPath() {
    const char *x = std::getenv("XDG_CONFIG_HOME"), *h = std::getenv("HOME");
    return (x && *x ? std::string(x) : std::string(h ? h : ".") + "/.config") + "/autostart/huesync.desktop";
}
json rectJson(const hs::Rect &r) { return json::array({r[0], r[1], r[2], r[3]}); }
std::string base64(const std::string &in) {
    static const char *t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((in.size() + 2) / 3 * 4);
    for (size_t i = 0; i < in.size(); i += 3) {
        const uint32_t v = (uint8_t(in[i]) << 16) | (i + 1 < in.size() ? uint8_t(in[i + 1]) << 8 : 0) | (i + 2 < in.size() ? uint8_t(in[i + 2]) : 0);
        out += t[v >> 18 & 63]; out += t[v >> 12 & 63];
        out += i + 1 < in.size() ? t[v >> 6 & 63] : '=';
        out += i + 2 < in.size() ? t[v & 63] : '=';
    }
    return out;
}
void logInfo(const std::string &s) { std::cerr << "huesyncd: " << s << "\n"; }

// An sd-event timer that fires once; (re)arm with arm(). Accuracy 1 ms for the 60 Hz output, coarse otherwise.
int rearm(sd_event *ev, sd_event_source **src, uint64_t atUs, uint64_t accuracyUs, sd_event_time_handler_t cb, void *u) {
    if (*src) {
        sd_event_source_set_time(*src, atUs);
        return sd_event_source_set_enabled(*src, SD_EVENT_ONESHOT);
    }
    return sd_event_add_time(ev, src, CLOCK_MONOTONIC, atUs, accuracyUs, cb, u);
}
}  // namespace

// What the worker thread hands back after setting up a session (bridge facts, lamp snapshot, open DTLS stream)
struct Engine::Session {
    bool ok = false;
    std::string err, appId;
    AreaInfo area;
    std::vector<json> snapshot;
    std::unique_ptr<DtlsStream> stream;
};

Engine::Engine(sd_event *ev, sd_bus *bus) : m_ev(ev), m_bus(bus), m_media(ev, bus) {
    m_cfg = Config::load();
    m_preset = hs::presetFromSlider(m_cfg.intensity);
    m_capture.onFrame = [this] { onFrame(); };
    m_capture.onFailed = [this](const std::string &w) { fail(w); };
    m_media.onChanged = [this](bool p) { onMediaChanged(p); };
    sd_event_add_io(ev, &m_workerIo, m_worker.fd(), EPOLLIN,
                    [](sd_event_source *, int, uint32_t, void *u) { static_cast<Engine *>(u)->m_worker.dispatch(); return 0; }, this);
}

Engine::~Engine() {
    shutdown();
    m_workerIo = sd_event_source_unref(m_workerIo);
    for (auto **s : {&m_capTimer, &m_sendTimer, &m_saveTimer, &m_pairTimer, &m_captureIo, &m_streamIo}) *s = sd_event_source_unref(*s);
}

std::string Engine::stateName() const {
    switch (m_state) {
    case State::Idle: return "idle";
    case State::Waiting: return "waiting";
    case State::Starting: return "starting";
    case State::Streaming: return "streaming";
    case State::Stopping: return "stopping";
    case State::Error: return "error";
    }
    return {};
}

bool Engine::busy() const {
    return m_state == State::Waiting || m_state == State::Starting || m_state == State::Streaming || m_state == State::Stopping ||
           m_pairState == "waiting" || m_worker.busy() || m_infoFetching || m_saveTimer != nullptr;
}

void Engine::setState(State s, const std::string &error) {
    m_state = s;
    m_error = error;
    if (!error.empty()) logInfo(error);
    if (onStateChanged) onStateChanged();
}

void Engine::fail(const std::string &why) {
    m_wanted = false;
    m_media.stop();
    teardown(true);
    setState(State::Error, why);
}

void Engine::shutdown() {
    if (m_state == State::Streaming || m_state == State::Starting) teardown(true);
    if (m_saveTimer) { m_saveTimer = sd_event_source_unref(m_saveTimer); m_cfg.save(); }
    m_worker.drain(8000);   // "stop streaming, restore the lamps" must finish before the process ends
}

void Engine::saveLater() {
    rearm(m_ev, &m_saveTimer, nowUs(m_ev) + 500'000, 100'000, [](sd_event_source *s, uint64_t, void *u) {
        auto *e = static_cast<Engine *>(u);
        e->m_saveTimer = sd_event_source_unref(s);
        e->m_cfg.save();
        return 0;
    }, this);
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
    ++m_sid;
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

// Capture is set up first (fast, touches nothing on the bridge); then one worker job does all the network
// work: credentials, areas, lamp snapshot, "streaming on", DTLS handshake.
void Engine::beginSession() {
    setState(State::Starting);
    const uint64_t sid = ++m_sid;
    std::string err;
    if (!m_capture.start(m_cfg.output, m_cfg.colorSpace, m_cfg.referenceWhite, &err)) return fail(err);
    logInfo("capturing " + m_capture.outputName() + (m_capture.isPq() ? " (HDR/PQ)" : " (SDR)"));
    auto s = std::make_shared<Session>();
    const std::string areaName = m_cfg.area;
    m_worker.post([this, s, areaName] {
        std::string err;
        if (!m_bridge.load(&err)) { s->err = err; return; }
        s->appId = m_bridge.applicationId(&err);
        if (s->appId.empty()) { s->err = err.empty() ? "no application id from the bridge" : err; return; }
        const auto areas = m_bridge.areas(&err);
        if (areas.empty()) { s->err = err.empty() ? "no entertainment areas on the bridge" : err; return; }
        s->area = areas.front();
        for (const auto &a : areas) if (a.name == areaName) s->area = a;
        s->snapshot = m_bridge.snapshotLights(s->area.lightIds, &err);
        if (!m_bridge.setStreaming(s->area.id, true, &err)) { s->err = err; return; }
        s->stream = std::make_unique<DtlsStream>();
        // the bridge's DTLS port can need a moment after "streaming on": one retry before giving up
        bool opened = s->stream->open(m_bridge.cred().bridgeIp, s->appId, m_bridge.clientKey(), 5000, &err);
        if (!opened) opened = s->stream->open(m_bridge.cred().bridgeIp, s->appId, m_bridge.clientKey(), 5000, &err);
        if (!opened) {
            std::string ignore;
            m_bridge.setStreaming(s->area.id, false, &ignore);
            s->err = err;
            s->stream.reset();
            return;
        }
        s->ok = true;
    }, [this, s, sid] {
        if (sid != m_sid || !m_wanted) {   // abandoned while the worker was busy: undo what it did
            if (s->ok) {
                s->stream.reset();
                const std::string id = s->area.id;
                const auto snap = s->snapshot;
                m_worker.post([this, id, snap] { std::string e; m_bridge.setStreaming(id, false, &e); std::this_thread::sleep_for(std::chrono::milliseconds(400)); m_bridge.restoreLights(snap); });
            }
            return;
        }
        if (!s->ok) { m_capture.stop(); return fail(s->err); }
        installSession(*s);
    });
}

void Engine::installSession(Session &s) {
    m_appId = s.appId;
    m_area = s.area;
    m_snapshot = s.snapshot;
    m_channels = m_area.channels;
    rebuildZones();
    m_stream = std::move(s.stream);
    m_smoother.reset();
    m_bars.reset();
    m_haveFrame = false;
    m_drops = 0;
    m_dropTimes.clear();
    startTimers();
    setState(State::Streaming);
}

void Engine::startTimers() {
    m_t0Ms = nowMs();
    m_lastTickNs = 0;
    m_statStartMs = m_t0Ms;
    m_capCount = m_sendCount = 0;
    m_quietTicks = 0;
    m_lastPayload.clear();
    const uint64_t now = nowUs(m_ev);
    rearm(m_ev, &m_capTimer, now + uint64_t(hs::official::pollingIntervalMs * 1000), 5'000, [](sd_event_source *, uint64_t t, void *u) {
        auto *e = static_cast<Engine *>(u);
        if (e->m_state != State::Streaming) return 0;
        e->m_capture.requestFrame();
        rearm(e->m_ev, &e->m_capTimer, t + uint64_t(hs::official::pollingIntervalMs * 1000), 5'000, nullptr, nullptr);
        return 0;
    }, this);
    armSend(1000'000 / uint64_t(hs::official::interpolationFps));
    if (m_capture.fd() >= 0 && !m_captureIo)
        sd_event_add_io(m_ev, &m_captureIo, m_capture.fd(), EPOLLIN, [](sd_event_source *, int, uint32_t, void *u) { static_cast<Engine *>(u)->m_capture.dispatch(); return 0; }, this);
    if (m_stream && m_stream->fd() >= 0) {
        m_streamIo = sd_event_source_unref(m_streamIo);
        sd_event_add_io(m_ev, &m_streamIo, m_stream->fd(), EPOLLIN, [](sd_event_source *, int, uint32_t, void *u) {
            auto *e = static_cast<Engine *>(u);
            std::string err;
            if (e->m_stream && !e->m_stream->drain(&err)) e->onStreamFailed(err);
            return 0;
        }, this);
    }
    m_capture.requestFrame();
}

void Engine::stopTimers() {
    for (auto **s : {&m_capTimer, &m_sendTimer, &m_streamIo}) *s = sd_event_source_unref(*s);
}

void Engine::armSend(uint64_t afterUs) {
    rearm(m_ev, &m_sendTimer, nowUs(m_ev) + afterUs, 1'000, [](sd_event_source *, uint64_t, void *u) {
        static_cast<Engine *>(u)->sendTick();
        return 0;
    }, this);
}

// The bridge ended the stream or the network cut it: reconnect (capture keeps running), but not forever
void Engine::onStreamFailed(const std::string &why) {
    if (m_state != State::Streaming) return;
    const int64_t now = nowMs();
    m_dropTimes.push_back(now);
    while (!m_dropTimes.empty() && now - m_dropTimes.front() > 120'000) m_dropTimes.erase(m_dropTimes.begin());
    ++m_drops;
    if (m_dropTimes.size() > 3) return fail("The light stream keeps breaking (" + why + ")");
    logInfo("stream dropped, reconnecting: " + why);
    sd_event_source_unref(m_sendTimer); m_sendTimer = nullptr;
    m_streamIo = sd_event_source_unref(m_streamIo);
    m_stream.reset();
    setState(State::Starting);
    resumeAfterDrop(++m_sid);
}

void Engine::resumeAfterDrop(uint64_t sid) {
    auto s = std::make_shared<Session>();
    const AreaInfo area = m_area;
    m_worker.post([this, s, area] {
        std::string err;
        std::this_thread::sleep_for(std::chrono::seconds(1));
        m_bridge.setStreaming(area.id, false, &err);
        if (!m_bridge.setStreaming(area.id, true, &err)) { s->err = err; return; }
        s->stream = std::make_unique<DtlsStream>();
        const std::string id = m_bridge.applicationId(&err);
        bool opened = s->stream->open(m_bridge.cred().bridgeIp, id, m_bridge.clientKey(), 5000, &err);
        if (!opened) opened = s->stream->open(m_bridge.cred().bridgeIp, id, m_bridge.clientKey(), 5000, &err);
        if (!opened) { s->err = err; s->stream.reset(); return; }
        s->ok = true;
    }, [this, s, sid, area] {
        if (sid != m_sid || !m_wanted || m_state != State::Starting) {
            if (s->ok) { s->stream.reset(); const std::string id = area.id; m_worker.post([this, id] { std::string e; m_bridge.setStreaming(id, false, &e); }); }
            return;
        }
        if (!s->ok) return fail(s->err);
        m_stream = std::move(s->stream);
        startTimers();
        setState(State::Streaming);
    });
}

// ---------------------------------------------------------------- frames
void Engine::onFrame() {
    if (m_state != State::Streaming) return;
    const auto &img = m_capture.image();
    const auto content = m_bars.update(img, nowMs() - m_t0Ms);
    if (img.width > 0 && img.height > 0)
        m_contentFrac = {double(content[0]) / img.width, double(content[1]) / img.width, double(content[2]) / img.height, double(content[3]) / img.height};
    for (const auto &[ch, rgb] : hs::channelColors(img, m_channels, content, &m_custom)) m_smoother.setTarget(ch, rgb);
    m_smoother.commit();
    m_haveFrame = true;
    ++m_capCount;
}

void Engine::sendTick() {
    if (m_state != State::Streaming || !m_stream) return;
    const int64_t nowMsV = nowMs();
    if (nowMsV - m_statStartMs >= 1000) { m_capFps = m_capCount; m_sendFps = m_sendCount; m_capCount = m_sendCount = 0; m_statStartMs = nowMsV; }
    if (!m_haveFrame) { armSend(1000'000 / 60); return; }   // nothing captured yet: keep quiet, the bridge tolerates a short silence
    const int64_t now = nowNs();
    const double dtMs = m_lastTickNs ? double(now - m_lastTickNs) / 1e6 : 1000.0 / hs::official::interpolationFps;
    m_lastTickNs = now;
    auto out = m_smoother.step(dtMs, &m_preset);
    // "which lamp is this?": that lamp pulses white for a few seconds
    if (m_identifyChannel >= 0 && nowMsV < m_identifyUntilMs) {
        const double v = 255 * (0.5 + 0.5 * std::sin(double(nowMsV) / 120.0));
        for (auto &c : out) if (int(c[0]) == m_identifyChannel) c[1] = c[2] = c[3] = v;
    } else {
        m_identifyChannel = -1;
    }
    m_lastOut = out;
    // HueStream v2: "HueStream" 2.0, sequence, 2 reserved, colour space 0 = RGB, reserved, area id, then per lamp: id + 3x16 bit
    std::string p;
    p.reserve(52 + out.size() * 7);
    p.append("HueStream", 9);
    p += char(2); p += char(0);
    p += char(m_seq++);
    p += char(0); p += char(0);
    p += char(0);
    p += char(0);
    p.append(m_area.id.substr(0, 36));
    p.resize(52, '\0');
    const double k = m_cfg.brightness * 257;
    for (const auto &c : out) {
        p += char(int(c[0]));
        for (int i = 1; i <= 3; ++i) {
            const auto v = uint16_t(std::clamp(std::llround(c[i] * k), 0ll, 65535ll));
            p += char(v >> 8); p += char(v & 0xff);
        }
    }
    // colours moving: 60 Hz. Picture still for a while: a 10 Hz heartbeat keeps the stream alive
    bool moved = m_lastPayload.size() != p.size();
    for (size_t ch = 52; !moved && ch + 7 <= p.size(); ch += 7)
        for (size_t i = ch + 1; i < ch + 7; i += 2) {
            const int now16 = uint8_t(p[i]) << 8 | uint8_t(p[i + 1]), old16 = uint8_t(m_lastPayload[i]) << 8 | uint8_t(m_lastPayload[i + 1]);
            if (std::abs(now16 - old16) >= 128) { moved = true; break; }   // half a step of the 8-bit colour
        }
    m_lastPayload = p;
    m_quietTicks = moved ? 0 : m_quietTicks + 1;
    std::string err;
    if (!m_stream->send(reinterpret_cast<const unsigned char *>(p.data()), p.size(), &err)) { onStreamFailed(err); return; }
    ++m_sendCount;
    armSend(m_quietTicks > 30 ? 100'000 : 1000'000 / 60);
}

// restoreLamps: put the lamps back as they were; the bridge keeps the last streamed colour otherwise
void Engine::teardown(bool restoreLamps) {
    stopTimers();
    m_captureIo = sd_event_source_unref(m_captureIo);
    m_stream.reset();
    m_capture.stop();
    m_lastOut.clear();
    m_capFps = m_sendFps = 0;
    ++m_sid;
    if (!m_area.id.empty() && (m_state == State::Streaming || m_state == State::Starting)) {
        const std::string id = m_area.id;
        const auto snap = restoreLamps ? m_snapshot : std::vector<json>();
        m_worker.post([this, id, snap] {
            std::string e;
            m_bridge.setStreaming(id, false, &e);
            if (!snap.empty()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(400));   // after the bridge left streaming mode
                m_bridge.restoreLights(snap);
            }
        });
    }
    m_snapshot.clear();
}

void Engine::restartIfActive() {
    if (m_state != State::Streaming && m_state != State::Starting) return;
    teardown(true);
    const uint64_t sid = m_sid;
    setState(State::Starting);
    // lets the restore finish first (the worker runs the jobs in order), then begins again
    m_worker.post([] {}, [this, sid] { if (m_wanted && sid == m_sid) beginSession(); });
}

// ---------------------------------------------------------------- settings
void Engine::setArea(const std::string &name) { m_cfg.area = name; saveLater(); restartIfActive(); if (onStateChanged) onStateChanged(); }
void Engine::setOutput(const std::string &name) { m_cfg.output = name; saveLater(); restartIfActive(); }
void Engine::setColorSpace(const std::string &cs) {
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
    const std::string path = autostartPath();
    if (!on) { ::unlink(path.c_str()); return; }
    writeFileAtomic(path, "[Desktop Entry]\nType=Application\nName=Hue Sync\nComment=Switch the Hue screen sync on at login\n"
                          "Exec=huesyncd --autostart\nNoDisplay=true\n", 0644);
}

void Engine::rebuildZones() {
    m_custom.clear();
    if (!m_cfg.zones.contains(m_area.id) || !m_cfg.zones[m_area.id].is_object()) return;
    for (auto it = m_cfg.zones[m_area.id].begin(); it != m_cfg.zones[m_area.id].end(); ++it) {
        const json &a = it.value();
        if (a.is_array() && a.size() == 4) m_custom[std::atoi(it.key().c_str())] = {a[0].get<double>(), a[1].get<double>(), a[2].get<double>(), a[3].get<double>()};
    }
}

void Engine::setZones(const std::string &areaId, const std::string &jsonText) {
    const json z = json::parse(jsonText, nullptr, false);
    json clean = json::object();
    if (z.is_object())
        for (auto it = z.begin(); it != z.end(); ++it) {
            const json &a = it.value();
            if (!a.is_array() || a.size() != 4) continue;
            const double x0 = std::clamp(a[0].get<double>(), 0.0, 1.0), x1 = std::clamp(a[1].get<double>(), 0.0, 1.0);
            const double y0 = std::clamp(a[2].get<double>(), 0.0, 1.0), y1 = std::clamp(a[3].get<double>(), 0.0, 1.0);
            if (x1 - x0 < 0.02 || y1 - y0 < 0.02) continue;
            clean[it.key()] = json::array({x0, x1, y0, y1});
        }
    if (clean.empty()) m_cfg.zones.erase(areaId); else m_cfg.zones[areaId] = clean;
    saveLater();
    if (areaId == m_area.id) rebuildZones();   // a running sync follows at once
}

void Engine::identify(int channelId) {
    if (m_state == State::Streaming && std::any_of(m_channels.begin(), m_channels.end(), [&](const hs::Channel &c) { return c.id == channelId; })) {
        m_identifyChannel = channelId;
        m_identifyUntilMs = nowMs() + 3000;
        return;
    }
    const std::string want = m_cfg.area.empty() && !m_areas.empty() ? m_areas.front().name : m_cfg.area;
    for (const auto &a : m_areas)
        for (const auto &ci : a.info)
            if (ci.id == channelId && a.name == want && !ci.deviceId.empty()) {
                const std::string dev = ci.deviceId;
                m_worker.post([this, dev] { std::string e; if (m_bridge.load(&e)) m_bridge.identify(dev, &e); });
                return;
            }
}

// ---------------------------------------------------------------- pairing
void Engine::pair(const std::string &ip) {
    if (m_wanted || m_state == State::Streaming) stop();
    std::string t = ip;
    t.erase(0, t.find_first_not_of(" \t"));
    t.erase(t.find_last_not_of(" \t") + 1);
    m_pairIp = t;
    m_pairError.clear();
    if (m_pairIp.empty()) { m_pairState = "failed"; m_pairError = "Enter the bridge's IP address"; if (onStateChanged) onStateChanged(); return; }
    m_pairState = "waiting";
    m_pairStartMs = nowMs();
    if (onStateChanged) onStateChanged();
    onPairTick();
}

void Engine::onPairTick() {
    if (m_pairState != "waiting") { m_pairTimer = sd_event_source_unref(m_pairTimer); return; }
    if (!m_pairBusy) {
        m_pairBusy = true;
        auto res = std::make_shared<std::pair<Bridge::PairResult, std::string>>();
        const std::string ip = m_pairIp;
        m_worker.post([res, ip] { res->first = Bridge::tryPair(ip, &res->second); }, [this, res] {
            m_pairBusy = false;
            if (m_pairState != "waiting") return;
            if (res->first == Bridge::PairResult::Paired) {
                m_pairState = "ok";
                m_haveAreas = false;
                m_worker.post([this] { m_bridge.forget(); });   // pick up the new credentials
            } else if (res->first == Bridge::PairResult::Failed || nowMs() - m_pairStartMs > 90'000) {
                m_pairState = "failed";
                m_pairError = res->first == Bridge::PairResult::Failed ? res->second : "The link button was not pressed within 90 seconds";
            } else {
                return;
            }
            m_pairTimer = sd_event_source_unref(m_pairTimer);
            if (onStateChanged) onStateChanged();
        });
    }
    rearm(m_ev, &m_pairTimer, nowUs(m_ev) + 2'000'000, 200'000, [](sd_event_source *, uint64_t, void *u) { static_cast<Engine *>(u)->onPairTick(); return 0; }, this);
}

void Engine::cancelPair() {
    m_pairTimer = sd_event_source_unref(m_pairTimer);
    m_pairState = "idle";
    if (onStateChanged) onStateChanged();
}

void Engine::forget() {
    stop();
    Credentials::remove();
    m_haveAreas = false;
    m_areas.clear();
    m_bridgeName.clear();
    m_pairState = "idle";
    m_appId.clear();
    m_worker.post([this] { m_bridge.forget(); });
    if (onStateChanged) onStateChanged();
}

// ---------------------------------------------------------------- facts for the settings window
std::vector<std::string> Engine::outputNames() {
    std::vector<std::string> out;
    std::error_code ec;
    for (const auto &e : fs::directory_iterator("/sys/class/drm", ec)) {
        const std::string n = e.path().filename().string();
        const size_t dash = n.find('-');
        if (n.rfind("card", 0) != 0 || dash == std::string::npos) continue;
        std::string st;
        if (readFile(e.path().string() + "/status", st) && st.rfind("connected", 0) == 0) out.push_back(n.substr(dash + 1));
    }
    std::sort(out.begin(), out.end());
    return out;
}

void Engine::requestInfo(bool refresh, Reply reply) {
    const Credentials cred = Credentials::load();
    if (!cred.valid()) { reply(buildInfo(cred)); return; }
    if (!refresh && m_haveAreas && nowMs() - m_areasAtMs < 60'000) { reply(buildInfo(cred)); return; }
    m_infoWaiters.push_back(std::move(reply));
    if (m_infoFetching) return;
    m_infoFetching = true;
    struct Result { std::vector<AreaInfo> areas; std::string err, name; };
    auto r = std::make_shared<Result>();
    const bool needName = m_bridgeName.empty();
    m_worker.post([this, r, needName] {
        std::string e;
        if (!m_bridge.load(&e)) { r->err = e; return; }
        r->areas = m_bridge.areas(&e);
        r->err = e;
        if (needName && !r->areas.empty()) r->name = m_bridge.name();
    }, [this, r] {
        m_infoFetching = false;
        const Credentials cred = Credentials::load();
        m_areas = r->areas;
        m_areaError = m_areas.empty() ? (r->err.empty() ? "No entertainment areas. Create one in the Hue app (Settings → Entertainment areas)." : r->err) : std::string();
        if (!r->name.empty()) m_bridgeName = r->name;
        m_haveAreas = !m_areas.empty();
        m_areasAtMs = nowMs();
        auto waiters = std::move(m_infoWaiters);
        m_infoWaiters.clear();
        const std::string text = buildInfo(cred);
        for (auto &w : waiters) w(text);
    });
}

std::string Engine::buildInfo(const Credentials &cred) {
    json o;
    o["paired"] = cred.valid();
    o["bridgeIp"] = cred.bridgeIp;
    o["settings"] = {{"area", m_cfg.area}, {"output", m_cfg.output}, {"intensity", m_cfg.intensity}, {"brightness", m_cfg.brightness},
                     {"colorSpace", m_cfg.colorSpace}, {"referenceWhite", m_cfg.referenceWhite}, {"mediaOnly", m_cfg.mediaOnly},
                     {"autoStart", m_cfg.autoStart}};
    o["outputs"] = outputNames();
    if (!cred.valid()) return o.dump();
    o["bridgeName"] = m_bridgeName;
    o["areaError"] = m_areaError;
    json areas = json::array();
    for (const auto &a : m_areas) {
        json ao{{"id", a.id}, {"name", a.name}};
        const json custom = m_cfg.zones.contains(a.id) ? m_cfg.zones[a.id] : json::object();
        json chans = json::array();
        for (size_t i = 0; i < a.channels.size(); ++i) {
            const auto &c = a.channels[i];
            json co{{"id", c.id}, {"name", a.info[i].name}, {"x", c.x}, {"y", c.y}, {"z", c.z},
                    {"auto", rectJson(hs::screenRectForPosition(c.x, c.y, c.z))}};
            const std::string key = std::to_string(c.id);
            if (custom.is_object() && custom.contains(key) && custom[key].is_array() && custom[key].size() == 4) co["zone"] = custom[key];
            chans.push_back(co);
        }
        ao["channels"] = chans;
        areas.push_back(ao);
    }
    o["areas"] = areas;
    return o.dump();
}

std::string Engine::statusLine() const {
    switch (m_state) {
    case State::Idle: return "Ready";
    case State::Waiting: return "Switched on. Waiting for a video or game to play; your lights stay as normal until then.";
    case State::Starting: return m_drops > 0 ? "Reconnecting to the bridge…" : "Connecting…";
    case State::Streaming:
        return m_area.name + " · " + m_capture.outputName() + (m_capture.isPq() ? " (HDR)" : "") + " · " + std::to_string(m_sendFps) +
               " updates/s · screen " + std::to_string(m_capFps) + "/s";
    case State::Stopping: return "Stopping…";
    case State::Error: return m_error;
    }
    return {};
}

std::string Engine::liveJson(bool withPicture) {
    json o;
    const bool streaming = m_state == State::Streaming;
    o["state"] = stateName();
    o["error"] = m_error;
    o["status"] = statusLine();
    o["captureFps"] = m_capFps;
    o["sendFps"] = m_sendFps;
    o["drops"] = m_drops;
    o["mediaPlaying"] = m_media.playing();
    o["output"] = streaming ? m_capture.outputName() : std::string();
    o["hdr"] = streaming && m_capture.isPq();
    o["area"] = streaming ? m_area.name : std::string();
    json pr{{"state", m_pairState}, {"error", m_pairError}};
    if (m_pairState == "waiting") pr["secondsLeft"] = std::max(0, 90 - int((nowMs() - m_pairStartMs) / 1000));
    o["pairing"] = pr;
    json colors = json::array();
    for (const auto &c : m_lastOut) colors.push_back(json::array({int(c[0]), int(std::lround(c[1])), int(std::lround(c[2])), int(std::lround(c[3]))}));
    o["colors"] = colors;
    o["content"] = rectJson(m_contentFrac);   // the picture without black bars: left, right, top, bottom
    if (withPicture && streaming && m_capture.image().width > 0) {
        // a 96 px wide copy of the captured screen for the lamp map in the settings window (nearest neighbour)
        const hs::Image &img = m_capture.image();
        const int w = std::min(96, img.width), h = std::max(1, img.height * w / img.width);
        std::string px;
        px.reserve(size_t(w) * h * 3);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const int sx = x * img.width / w, sy = y * img.height / h;
                for (int c = 0; c < 3; ++c) px += char(img.at(sx, sy, c));
            }
        o["picture"] = {{"w", w}, {"h", h}, {"rgb", base64(px)}};
    }
    return o.dump();
}
