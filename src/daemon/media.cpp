// SPDX-License-Identifier: GPL-3.0-or-later
#include "media.h"
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {
constexpr uint64_t kDebounceUs = 400'000, kOffUs = 8'000'000, kRespawnUs = 5'000'000;
constexpr const char *kPlayerPrefix = "org.mpris.MediaPlayer2.";
constexpr const char *kPlayerIface = "org.mpris.MediaPlayer2.Player";
}  // namespace

void MediaWatch::armTimer(sd_event_source **slot, uint64_t usec, sd_event_time_handler_t cb) {
    if (*slot) return;   // already pending
    uint64_t now = 0;
    sd_event_now(m_ev, CLOCK_MONOTONIC, &now);
    sd_event_add_time(m_ev, slot, CLOCK_MONOTONIC, now + usec, 50'000, cb, this);
}

void MediaWatch::start(bool assumePlaying) {
    if (m_active) return;
    m_active = true;
    m_playing = assumePlaying;
    m_mpris.clear();
    m_audio = false;
    sd_bus_add_match(m_bus, &m_slotProps,
                     "type='signal',path='/org/mpris/MediaPlayer2',interface='org.freedesktop.DBus.Properties',"
                     "member='PropertiesChanged',arg0='org.mpris.MediaPlayer2.Player'", onProps, this);
    sd_bus_add_match(m_bus, &m_slotName,
                     "type='signal',sender='org.freedesktop.DBus',interface='org.freedesktop.DBus',"
                     "member='NameOwnerChanged',arg0namespace='org.mpris.MediaPlayer2'", onNameOwner, this);
    sd_bus_call_method_async(m_bus, nullptr, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                             "ListNames", onListNames, this, nullptr);
    spawnPactl();
    queryAudio();
    evaluate();
}

void MediaWatch::stop() {
    if (!m_active) return;
    m_active = false;
    m_slotProps = sd_bus_slot_unref(m_slotProps);
    m_slotName = sd_bus_slot_unref(m_slotName);
    killPactl();
    m_debounce = sd_event_source_unref(m_debounce);
    m_offTimer = sd_event_source_unref(m_offTimer);
    m_respawn = sd_event_source_unref(m_respawn);
    m_mpris.clear();
    if (m_playing) { m_playing = false; if (onChanged) onChanged(false); }
}

bool MediaWatch::anyMpris() const {
    for (const auto &[n, p] : m_mpris) if (p) return true;
    return false;
}

void MediaWatch::evaluate() {
    if (!m_active) return;
    const bool now = m_audio || anyMpris();
    if (now) {
        m_offTimer = sd_event_source_unref(m_offTimer);
        if (!m_playing) { m_playing = true; if (onChanged) onChanged(true); }
    } else if (m_playing) {
        armTimer(&m_offTimer, kOffUs, onOffTimer);   // stays "playing" for 8 s of quiet
    }
}

int MediaWatch::onOffTimer(sd_event_source *, uint64_t, void *u) {
    auto *s = static_cast<MediaWatch *>(u);
    s->m_offTimer = sd_event_source_unref(s->m_offTimer);
    if (s->m_active && !(s->m_audio || s->anyMpris()) && s->m_playing) {
        s->m_playing = false;
        if (s->onChanged) s->onChanged(false);
    }
    return 0;
}

// ---------------------------------------------------------------- MPRIS
static void readStatus(sd_bus_message *m, const char *sender, std::map<std::string, bool> &out) {
    // m is positioned at a variant "s" holding the PlaybackStatus
    if (sd_bus_message_enter_container(m, 'v', "s") < 0) return;
    const char *v = nullptr;
    if (sd_bus_message_read(m, "s", &v) >= 0 && v && sender) out[sender] = std::strcmp(v, "Playing") == 0;
    sd_bus_message_exit_container(m);
}

int MediaWatch::onProps(sd_bus_message *m, void *u, sd_bus_error *) {
    auto *s = static_cast<MediaWatch *>(u);
    const char *sender = sd_bus_message_get_sender(m), *iface = nullptr;
    if (sd_bus_message_read(m, "s", &iface) < 0 || !iface || std::strcmp(iface, kPlayerIface) != 0) return 0;
    if (sd_bus_message_enter_container(m, 'a', "{sv}") < 0) return 0;
    while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
        const char *key = nullptr;
        sd_bus_message_read(m, "s", &key);
        if (key && std::strcmp(key, "PlaybackStatus") == 0) readStatus(m, sender, s->m_mpris);
        else sd_bus_message_skip(m, "v");
        sd_bus_message_exit_container(m);
    }
    sd_bus_message_exit_container(m);
    s->evaluate();
    return 0;
}

int MediaWatch::onNameOwner(sd_bus_message *m, void *u, sd_bus_error *) {
    auto *s = static_cast<MediaWatch *>(u);
    const char *name = nullptr, *oldOwner = nullptr, *newOwner = nullptr;
    if (sd_bus_message_read(m, "sss", &name, &oldOwner, &newOwner) < 0) return 0;
    if (name && newOwner && !*newOwner && oldOwner && *oldOwner) { s->m_mpris.erase(oldOwner); s->evaluate(); }
    return 0;
}

int MediaWatch::onGetStatus(sd_bus_message *m, void *u, sd_bus_error *) {
    auto *s = static_cast<MediaWatch *>(u);
    if (sd_bus_message_is_method_error(m, nullptr)) return 0;
    readStatus(m, sd_bus_message_get_sender(m), s->m_mpris);
    s->evaluate();
    return 0;
}

int MediaWatch::onListNames(sd_bus_message *m, void *u, sd_bus_error *) {
    auto *s = static_cast<MediaWatch *>(u);
    if (!s->m_active) return 0;
    if (sd_bus_message_is_method_error(m, nullptr)) return 0;
    if (sd_bus_message_enter_container(m, 'a', "s") < 0) return 0;
    const char *n = nullptr;
    while (sd_bus_message_read(m, "s", &n) > 0) {
        if (!n || std::strncmp(n, kPlayerPrefix, std::strlen(kPlayerPrefix)) != 0) continue;
        sd_bus_call_method_async(s->m_bus, nullptr, n, "/org/mpris/MediaPlayer2", "org.freedesktop.DBus.Properties", "Get",
                                 onGetStatus, s, "ss", kPlayerIface, "PlaybackStatus");
    }
    sd_bus_message_exit_container(m);
    return 0;
}

// ---------------------------------------------------------------- audio streams through pactl
void MediaWatch::spawnPactl() {
    if (m_pid > 0) return;
    int p[2];
    if (::pipe2(p, O_CLOEXEC) < 0) return;
    const pid_t pid = ::fork();
    if (pid < 0) { ::close(p[0]); ::close(p[1]); return; }
    if (pid == 0) {
        sigset_t none;   // the daemon blocks SIGTERM/SIGINT for its signalfd; the mask survives exec, so clear it
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, nullptr);
        ::dup2(p[1], 1);
        const int null = ::open("/dev/null", O_WRONLY);
        if (null >= 0) ::dup2(null, 2);
        ::execlp("pactl", "pactl", "subscribe", static_cast<char *>(nullptr));
        ::_exit(127);
    }
    ::close(p[1]);
    m_pid = pid;
    m_pipe = p[0];
    ::fcntl(m_pipe, F_SETFL, ::fcntl(m_pipe, F_GETFL) | O_NONBLOCK);
    sd_event_add_io(m_ev, &m_srcPactl, m_pipe, EPOLLIN, onPactlReadable, this);
}

void MediaWatch::killPactl() {
    m_srcPactl = sd_event_source_unref(m_srcPactl);
    if (m_pipe >= 0) { ::close(m_pipe); m_pipe = -1; }
    if (m_pid > 0) {
        // never block the main loop on a child that does not go away: ask, wait a little, then insist
        ::kill(m_pid, SIGTERM);
        bool gone = false;
        for (int i = 0; i < 20 && !gone; ++i) {
            gone = ::waitpid(m_pid, nullptr, WNOHANG) == m_pid;
            if (!gone) ::usleep(10'000);
        }
        if (!gone) { ::kill(m_pid, SIGKILL); ::waitpid(m_pid, nullptr, 0); }
        m_pid = -1;
    }
}

int MediaWatch::onPactlReadable(sd_event_source *, int fd, uint32_t, void *u) {
    auto *s = static_cast<MediaWatch *>(u);
    char buf[2048];
    bool relevant = false;
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof buf - 1);
        if (n > 0) { buf[n] = 0; if (std::strstr(buf, "sink-input")) relevant = true; continue; }
        if (n == 0) {   // pactl ended (audio server restarted): try again in a while
            s->killPactl();
            if (s->m_active) s->armTimer(&s->m_respawn, kRespawnUs, onRespawn);
            return 0;
        }
        break;   // EAGAIN
    }
    if (relevant) s->armTimer(&s->m_debounce, kDebounceUs, onDebounce);
    return 0;
}

int MediaWatch::onRespawn(sd_event_source *, uint64_t, void *u) {
    auto *s = static_cast<MediaWatch *>(u);
    s->m_respawn = sd_event_source_unref(s->m_respawn);
    if (s->m_active) { s->spawnPactl(); s->queryAudio(); s->evaluate(); }
    return 0;
}

int MediaWatch::onDebounce(sd_event_source *, uint64_t, void *u) {
    auto *s = static_cast<MediaWatch *>(u);
    s->m_debounce = sd_event_source_unref(s->m_debounce);
    if (s->m_active) { s->queryAudio(); s->evaluate(); }
    return 0;
}

// a sink input counts when it is not corked, not muted and not an event sound (notifications)
void MediaWatch::queryAudio() {
    m_audio = false;
    FILE *f = ::popen("pactl list sink-inputs 2>/dev/null", "r");
    if (!f) return;
    std::string out;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
    ::pclose(f);
    size_t pos = 0;
    while (pos < out.size()) {
        const size_t next = out.find("Sink Input #", pos + 1);
        const std::string block = out.substr(pos, next == std::string::npos ? std::string::npos : next - pos);
        pos = next == std::string::npos ? out.size() : next;
        if (block.find("Corked: no") == std::string::npos) continue;
        if (block.find("media.role = \"event\"") != std::string::npos) continue;
        if (block.find("Mute: yes") != std::string::npos) continue;
        m_audio = true;
        break;
    }
}
