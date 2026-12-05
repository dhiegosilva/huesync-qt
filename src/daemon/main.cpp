// SPDX-License-Identifier: GPL-3.0-or-later
// huesyncd: the Hue screen sync daemon. D-Bus activated (org.huesync.Daemon on the session bus); exits by itself
// when sync is off and nobody talks to it, so it costs nothing while you are not using it.
#include <csignal>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <systemd/sd-bus.h>
#include <systemd/sd-event.h>
#include "engine.h"

namespace {
constexpr uint64_t kIdleUs = 30'000'000, kIdleAfterErrorUs = 600'000'000;
const char *kPath = "/org/huesync/Daemon", *kIface = "org.huesync.Daemon1";

struct App {
    sd_event *ev = nullptr;
    sd_bus *bus = nullptr;
    Engine *engine = nullptr;
    sd_event_source *idle = nullptr;
    uint64_t lastActivityUs = 0;

    void touch() {
        sd_event_now(ev, CLOCK_MONOTONIC, &lastActivityUs);
        armIdle(lastActivityUs + kIdleUs);
    }
    void armIdle(uint64_t at) {
        if (idle) { sd_event_source_set_time(idle, at); sd_event_source_set_enabled(idle, SD_EVENT_ONESHOT); return; }
        sd_event_add_time(ev, &idle, CLOCK_MONOTONIC, at, 1'000'000, [](sd_event_source *, uint64_t now, void *u) {
            auto *a = static_cast<App *>(u);
            const uint64_t limit = a->engine->state() == Engine::State::Error ? kIdleAfterErrorUs : kIdleUs;
            if (a->engine->busy() || now < a->lastActivityUs + limit) a->armIdle(std::max(now, a->lastActivityUs) + (a->engine->busy() ? kIdleUs : limit));
            else sd_event_exit(a->ev, 0);
            return 0;
        }, this);
    }
};

App g;

// ---- helpers for the vtable
#define HANDLER(name) static int name(sd_bus_message *m, void *, sd_bus_error *)
HANDLER(mStart) { g.touch(); g.engine->start(); return sd_bus_reply_method_return(m, nullptr); }
HANDLER(mStop) { g.touch(); g.engine->stop(); return sd_bus_reply_method_return(m, nullptr); }
HANDLER(mToggle) { g.touch(); g.engine->toggle(); return sd_bus_reply_method_return(m, nullptr); }
HANDLER(mCancelPair) { g.touch(); g.engine->cancelPair(); return sd_bus_reply_method_return(m, nullptr); }
HANDLER(mForget) { g.touch(); g.engine->forget(); return sd_bus_reply_method_return(m, nullptr); }

template <typename F> int withString(sd_bus_message *m, F f) {
    g.touch();
    const char *s = nullptr;
    int r = sd_bus_message_read(m, "s", &s);
    if (r < 0) return r;
    f(std::string(s ? s : ""));
    return sd_bus_reply_method_return(m, nullptr);
}
template <typename F> int withDouble(sd_bus_message *m, F f) {
    g.touch();
    double d = 0;
    int r = sd_bus_message_read(m, "d", &d);
    if (r < 0) return r;
    f(d);
    return sd_bus_reply_method_return(m, nullptr);
}
template <typename F> int withBool(sd_bus_message *m, F f) {
    g.touch();
    int b = 0;
    int r = sd_bus_message_read(m, "b", &b);
    if (r < 0) return r;
    f(b != 0);
    return sd_bus_reply_method_return(m, nullptr);
}
HANDLER(mSetArea) { return withString(m, [](const std::string &s) { g.engine->setArea(s); }); }
HANDLER(mSetOutput) { return withString(m, [](const std::string &s) { g.engine->setOutput(s); }); }
HANDLER(mSetColorSpace) { return withString(m, [](const std::string &s) { g.engine->setColorSpace(s); }); }
HANDLER(mPair) { return withString(m, [](const std::string &s) { g.engine->pair(s); }); }
HANDLER(mSetIntensity) { return withDouble(m, [](double d) { g.engine->setIntensity(d); }); }
HANDLER(mSetBrightness) { return withDouble(m, [](double d) { g.engine->setBrightness(d); }); }
HANDLER(mSetReferenceWhite) { return withDouble(m, [](double d) { g.engine->setReferenceWhite(d); }); }
HANDLER(mSetMediaOnly) { return withBool(m, [](bool b) { g.engine->setMediaOnly(b); }); }
HANDLER(mSetAutoStart) { return withBool(m, [](bool b) { g.engine->setAutoStart(b); }); }
HANDLER(mSetZones) {
    g.touch();
    const char *a = nullptr, *z = nullptr;
    int r = sd_bus_message_read(m, "ss", &a, &z);
    if (r < 0) return r;
    g.engine->setZones(a ? a : "", z ? z : "{}");
    return sd_bus_reply_method_return(m, nullptr);
}
HANDLER(mIdentify) {
    g.touch();
    int32_t c = 0;
    int r = sd_bus_message_read(m, "i", &c);
    if (r < 0) return r;
    g.engine->identify(c);
    return sd_bus_reply_method_return(m, nullptr);
}
HANDLER(mLive) {
    g.touch();
    int b = 0;
    int r = sd_bus_message_read(m, "b", &b);
    if (r < 0) return r;
    return sd_bus_reply_method_return(m, "s", g.engine->liveJson(b != 0).c_str());
}
// Info and Areas are answered when the bridge has answered: the reply is sent later, the method call stays pending
HANDLER(mInfo) {
    g.touch();
    int b = 0;
    int r = sd_bus_message_read(m, "b", &b);
    if (r < 0) return r;
    sd_bus_message_ref(m);
    g.engine->requestInfo(b != 0, [m](const std::string &text) {
        sd_bus_reply_method_return(m, "s", text.c_str());
        sd_bus_message_unref(m);
    });
    return 1;
}
HANDLER(mAreas) {
    g.touch();
    sd_bus_message_ref(m);
    g.engine->requestInfo(false, [m](const std::string &text) {
        std::vector<std::string> names;
        const json j = json::parse(text, nullptr, false);
        if (j.is_object() && j.contains("areas")) for (const auto &a : j["areas"]) names.push_back(a.value("name", std::string()));
        sd_bus_message *reply = nullptr;
        if (sd_bus_message_new_method_return(m, &reply) >= 0) {
            sd_bus_message_open_container(reply, 'a', "s");
            for (const auto &n : names) sd_bus_message_append(reply, "s", n.c_str());
            sd_bus_message_close_container(reply);
            sd_bus_send(nullptr, reply, nullptr);
            sd_bus_message_unref(reply);
        }
        sd_bus_message_unref(m);
    });
    return 1;
}

#define STRPROP(fn, expr) static int fn(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *, sd_bus_error *) { return sd_bus_message_append(reply, "s", (expr).c_str()); }
#define DBLPROP(fn, expr) static int fn(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *, sd_bus_error *) { return sd_bus_message_append(reply, "d", double(expr)); }
STRPROP(pState, g.engine->stateName())
STRPROP(pError, g.engine->lastError())
STRPROP(pArea, g.engine->config().area)
STRPROP(pOutput, g.engine->config().output)
DBLPROP(pIntensity, g.engine->config().intensity)
DBLPROP(pBrightness, g.engine->config().brightness)

const sd_bus_vtable kVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_PROPERTY("State", "s", pState, 0, 0),
    SD_BUS_PROPERTY("LastError", "s", pError, 0, 0),
    SD_BUS_PROPERTY("Area", "s", pArea, 0, 0),
    SD_BUS_PROPERTY("Output", "s", pOutput, 0, 0),
    SD_BUS_PROPERTY("Intensity", "d", pIntensity, 0, 0),
    SD_BUS_PROPERTY("Brightness", "d", pBrightness, 0, 0),
    SD_BUS_METHOD("Start", "", "", mStart, 0),
    SD_BUS_METHOD("Stop", "", "", mStop, 0),
    SD_BUS_METHOD("Toggle", "", "", mToggle, 0),
    SD_BUS_METHOD("SetArea", "s", "", mSetArea, 0),
    SD_BUS_METHOD("SetOutput", "s", "", mSetOutput, 0),
    SD_BUS_METHOD("SetIntensity", "d", "", mSetIntensity, 0),
    SD_BUS_METHOD("SetBrightness", "d", "", mSetBrightness, 0),
    SD_BUS_METHOD("Areas", "", "as", mAreas, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Info", "b", "s", mInfo, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Live", "b", "s", mLive, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SetColorSpace", "s", "", mSetColorSpace, 0),
    SD_BUS_METHOD("SetReferenceWhite", "d", "", mSetReferenceWhite, 0),
    SD_BUS_METHOD("SetMediaOnly", "b", "", mSetMediaOnly, 0),
    SD_BUS_METHOD("SetAutoStart", "b", "", mSetAutoStart, 0),
    SD_BUS_METHOD("SetZones", "ss", "", mSetZones, 0),
    SD_BUS_METHOD("Identify", "i", "", mIdentify, 0),
    SD_BUS_METHOD("Pair", "s", "", mPair, 0),
    SD_BUS_METHOD("CancelPair", "", "", mCancelPair, 0),
    SD_BUS_METHOD("Forget", "", "", mForget, 0),
    SD_BUS_SIGNAL("StateChanged", "", 0),
    SD_BUS_VTABLE_END};
}  // namespace

int main(int argc, char **argv) {
    const std::string arg1 = argc > 1 ? argv[1] : "";
    if (arg1 == "--pair") {
        if (argc < 3) { std::cerr << "usage: huesyncd --pair <bridge-ip>   (then press the link button on the bridge)\n"; return 1; }
        const char *t = std::getenv("HUESYNC_PAIR_TIMEOUT");
        std::cerr << "Press the round link button on the Hue bridge now (waiting up to 90 s)...\n";
        std::string err;
        if (!Bridge::pair(argv[2], t && std::atoi(t) > 0 ? std::atoi(t) : 90, &err)) { std::cerr << "pairing failed: " << err << "\n"; return 2; }
        std::cerr << "Paired. Credentials saved to " << Config::dir() << "/bridge.json\n";
        return 0;
    }
    sigset_t ss;
    sigemptyset(&ss);
    sigaddset(&ss, SIGTERM);
    sigaddset(&ss, SIGINT);
    sigprocmask(SIG_BLOCK, &ss, nullptr);
    signal(SIGPIPE, SIG_IGN);

    if (sd_event_default(&g.ev) < 0 || sd_bus_open_user(&g.bus) < 0) { std::cerr << "huesyncd: no session bus\n"; return 1; }
    sd_bus_attach_event(g.bus, g.ev, SD_EVENT_PRIORITY_NORMAL);
    Engine engine(g.ev, g.bus);
    g.engine = &engine;
    engine.onStateChanged = [] {
        g.touch();
        sd_bus_emit_signal(g.bus, kPath, kIface, "StateChanged", nullptr);
    };
    if (sd_bus_add_object_vtable(g.bus, nullptr, kPath, kIface, kVtable, nullptr) < 0 ||
        sd_bus_request_name(g.bus, "org.huesync.Daemon", 0) < 0) {
        std::cerr << "huesyncd: cannot own org.huesync.Daemon on the session bus (already running?)\n";
        return 1;
    }
    sd_event_add_signal(g.ev, nullptr, SIGTERM, [](sd_event_source *, const struct signalfd_siginfo *, void *) { sd_event_exit(g.ev, 0); return 0; }, nullptr);
    sd_event_add_signal(g.ev, nullptr, SIGINT, [](sd_event_source *, const struct signalfd_siginfo *, void *) { sd_event_exit(g.ev, 0); return 0; }, nullptr);
    g.touch();
    if (arg1 == "--start") engine.start();
    // at login: give the desktop (compositor, monitor layout) a moment, then switch the sync on
    sd_event_source *autostart = nullptr;
    if (arg1 == "--autostart") {
        uint64_t now = 0;
        sd_event_now(g.ev, CLOCK_MONOTONIC, &now);
        sd_event_add_time(g.ev, &autostart, CLOCK_MONOTONIC, now + 4'000'000, 500'000, [](sd_event_source *, uint64_t, void *) { g.engine->start(); return 0; }, nullptr);
        sd_event_source_set_floating(autostart, 1);
    }
    const int r = sd_event_loop(g.ev);
    engine.shutdown();
    g.idle = sd_event_source_unref(g.idle);
    sd_bus_flush_close_unref(g.bus);
    sd_event_unref(g.ev);
    return r < 0 ? 1 : 0;
}
