// SPDX-License-Identifier: GPL-3.0-or-later
// The sync engine: bridge session, screen capture (16 Hz analysis), colour model, DTLS output (60 Hz while the
// colours move, 10 Hz when the picture is still), media gate, pairing, and the facts the settings window needs.
// Single threaded on the sd-event loop; everything that blocks runs on the Worker thread.
#pragma once
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include <systemd/sd-event.h>
#include "../capture/capture.h"
#include "../config.h"
#include "../hue/bridge.h"
#include "../hue/net.h"
#include "../model/huesync_model.h"
#include "media.h"
#include "worker.h"

class Engine {
public:
    // Waiting: switched on, but "only while a video or game plays" and nothing plays: lamps untouched
    enum class State { Idle, Waiting, Starting, Streaming, Stopping, Error };
    using Reply = std::function<void(const std::string &)>;

    Engine(sd_event *ev, sd_bus *bus);
    ~Engine();
    std::function<void()> onStateChanged;

    State state() const { return m_state; }
    std::string stateName() const;
    const std::string &lastError() const { return m_error; }
    const Config &config() const { return m_cfg; }
    // true while the process has a reason to stay alive (otherwise the daemon exits after a quiet spell)
    bool busy() const;

    void start();
    void stop();
    void toggle();
    void setArea(const std::string &name);
    void setIntensity(double v);
    void setBrightness(double v);
    void setOutput(const std::string &name);
    void setColorSpace(const std::string &cs);
    void setReferenceWhite(double nits);
    void setMediaOnly(bool on);
    void setAutoStart(bool on);
    void setZones(const std::string &areaId, const std::string &json);   // "{}" = back to automatic zones
    void identify(int channelId);
    void pair(const std::string &bridgeIp);
    void cancelPair();
    void forget();
    // bridge, areas with lamps and zones, settings, outputs (answered when the bridge has answered)
    void requestInfo(bool refresh, Reply reply);
    std::string liveJson(bool withPicture);   // state, status line, fps, lamp colours, thumbnail, pairing
    void shutdown();                          // synchronous: stops streaming, restores the lamps, saves settings

private:
    struct Session;
    void setState(State s, const std::string &error = {});
    void fail(const std::string &why);
    void beginSession();
    void resumeAfterDrop(uint64_t sid);
    void installSession(Session &s);
    void onStreamFailed(const std::string &why);
    void onFrame();
    void sendTick();
    void onMediaChanged(bool playing);
    void teardown(bool restoreLamps);
    void restartIfActive();
    void saveLater();
    void rebuildZones();
    void onPairTick();
    void armSend(uint64_t afterUs);
    void startTimers();
    void stopTimers();
    std::string buildInfo(const Credentials &cred);
    std::string statusLine() const;
    static std::vector<std::string> outputNames();

    sd_event *m_ev;
    sd_bus *m_bus;
    Config m_cfg;
    State m_state = State::Idle;
    std::string m_error;
    bool m_wanted = false;
    uint64_t m_sid = 0;   // bumped whenever a running or pending session is abandoned: late answers are dropped

    WlCapture m_capture;
    MediaWatch m_media;
    std::unique_ptr<DtlsStream> m_stream;
    sd_event_source *m_capTimer = nullptr, *m_sendTimer = nullptr, *m_saveTimer = nullptr, *m_pairTimer = nullptr,
                    *m_captureIo = nullptr, *m_streamIo = nullptr, *m_workerIo = nullptr;

    AreaInfo m_area;
    std::string m_appId;
    std::vector<json> m_snapshot;
    std::vector<hs::Channel> m_channels;
    std::map<int, hs::Rect> m_custom;
    hs::LabSmoother m_smoother;
    hs::BlackBarDetector m_bars;
    hs::Preset m_preset = hs::kPresets[1];
    bool m_haveFrame = false;
    int64_t m_t0Ms = 0, m_lastTickNs = 0;
    uint8_t m_seq = 0;
    std::string m_lastPayload;
    int m_quietTicks = 0;
    // numbers for the settings window
    int m_capCount = 0, m_sendCount = 0, m_capFps = 0, m_sendFps = 0, m_drops = 0;
    int64_t m_statStartMs = 0;
    std::vector<int64_t> m_dropTimes;
    std::vector<std::array<double, 4>> m_lastOut;
    hs::Rect m_contentFrac{0, 1, 0, 1};
    int m_identifyChannel = -1;
    int64_t m_identifyUntilMs = 0;
    // bridge facts, cached
    std::vector<AreaInfo> m_areas;
    std::string m_bridgeName, m_areaError;
    int64_t m_areasAtMs = 0;
    bool m_haveAreas = false, m_infoFetching = false;
    std::vector<Reply> m_infoWaiters;
    // pairing
    std::string m_pairState = "idle", m_pairError, m_pairIp;
    int64_t m_pairStartMs = 0;
    bool m_pairBusy = false;

    Bridge m_bridge;   // used on the worker thread only
    Worker m_worker;   // keep last: its thread is joined first when the engine is destroyed
};
