// SPDX-License-Identifier: GPL-3.0-or-later
// "Is something playing?" for the "sync only while a video or game plays" option. Entirely event driven:
//  - MPRIS players announce PlaybackStatus changes on the session bus (match rules, no polling),
//  - audio streams of PipeWire/PulseAudio: one long-lived `pactl subscribe` child wakes us on changes, and only
//    then `pactl list sink-inputs` is asked (debounced). Nothing runs while the watcher is stopped.
// A short pause (< 8 s) does not count as "stopped playing".
#pragma once
#include <functional>
#include <map>
#include <string>
#include <systemd/sd-bus.h>
#include <systemd/sd-event.h>
#include <sys/types.h>

class MediaWatch {
public:
    MediaWatch(sd_event *ev, sd_bus *bus) : m_ev(ev), m_bus(bus) {}
    ~MediaWatch() { stop(); }
    std::function<void(bool)> onChanged;

    void start(bool assumePlaying);
    void stop();
    bool playing() const { return m_playing; }

private:
    static int onProps(sd_bus_message *m, void *u, sd_bus_error *);
    static int onNameOwner(sd_bus_message *m, void *u, sd_bus_error *);
    static int onListNames(sd_bus_message *m, void *u, sd_bus_error *);
    static int onGetStatus(sd_bus_message *m, void *u, sd_bus_error *);
    static int onPactlReadable(sd_event_source *, int fd, uint32_t, void *u);
    static int onDebounce(sd_event_source *, uint64_t, void *u);
    static int onOffTimer(sd_event_source *, uint64_t, void *u);
    static int onRespawn(sd_event_source *, uint64_t, void *u);
    void spawnPactl();
    void killPactl();
    void queryAudio();
    void evaluate();
    bool anyMpris() const;
    void armTimer(sd_event_source **slot, uint64_t usec, sd_event_time_handler_t cb);

    sd_event *m_ev;
    sd_bus *m_bus;
    bool m_active = false, m_playing = false, m_audio = false;
    std::map<std::string, bool> m_mpris;   // unique bus name -> playing
    sd_bus_slot *m_slotProps = nullptr, *m_slotName = nullptr;
    sd_event_source *m_srcPactl = nullptr, *m_debounce = nullptr, *m_offTimer = nullptr, *m_respawn = nullptr;
    pid_t m_pid = -1;
    int m_pipe = -1;
};
