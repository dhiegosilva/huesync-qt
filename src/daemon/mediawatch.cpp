// SPDX-License-Identifier: GPL-3.0-or-later
#include "mediawatch.h"
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusInterface>

namespace { constexpr int kPollMs = 2000, kIdlePollsToStop = 4; }

MediaWatch::MediaWatch(QObject *parent) : QObject(parent) {
    m_timer.setInterval(kPollMs);
    connect(&m_timer, &QTimer::timeout, this, &MediaWatch::poll);
    connect(&m_pactl, &QProcess::finished, this, &MediaWatch::audioDone);
    connect(&m_pactl, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) audioDone();   // no pactl: MPRIS only
    });
}

void MediaWatch::start(bool assumePlaying) {
    if (m_timer.isActive()) return;
    m_playing = assumePlaying;
    m_idlePolls = 0;
    poll();
    m_timer.start();
}

void MediaWatch::stop() {
    m_timer.stop();
    if (m_pactl.state() != QProcess::NotRunning) m_pactl.kill();
    m_idlePolls = 0;
    if (m_playing) { m_playing = false; emit playingChanged(false); }
}

bool MediaWatch::mprisPlaying() const {
    auto bus = QDBusConnection::sessionBus();
    const QStringList names = bus.interface()->registeredServiceNames();
    for (const QString &n : names) {
        if (!n.startsWith(QLatin1String("org.mpris.MediaPlayer2."))) continue;
        QDBusInterface p(n, QStringLiteral("/org/mpris/MediaPlayer2"), QStringLiteral("org.mpris.MediaPlayer2.Player"), bus);
        p.setTimeout(400);
        if (p.property("PlaybackStatus").toString() == QLatin1String("Playing")) return true;
    }
    return false;
}

void MediaWatch::poll() {
    if (m_pactl.state() == QProcess::NotRunning) m_pactl.start(QStringLiteral("pactl"), {QStringLiteral("list"), QStringLiteral("sink-inputs")});
    // the verdict is made when the audio query is back (audioDone), MPRIS is cheap enough to ask now
}

void MediaWatch::audioDone() {
    const QString out = QString::fromUtf8(m_pactl.readAllStandardOutput());
    m_audio = false;
    for (const QString &block : out.split(QStringLiteral("Sink Input #"), Qt::SkipEmptyParts)) {
        if (!block.contains(QLatin1String("Corked: no"))) continue;
        if (block.contains(QLatin1String("media.role = \"event\""))) continue;   // notification sounds
        if (block.contains(QLatin1String("Mute: yes"))) continue;
        m_audio = true;
        break;
    }
    const bool now = m_audio || mprisPlaying();
    if (now) {
        m_idlePolls = 0;
        if (!m_playing) { m_playing = true; emit playingChanged(true); }
    } else if (m_playing && ++m_idlePolls >= kIdlePollsToStop) {
        m_playing = false;
        emit playingChanged(false);
    }
}
