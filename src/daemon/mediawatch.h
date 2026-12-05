// SPDX-License-Identifier: GPL-3.0-or-later
// "Is something playing?" for the "only while a video or game plays" option.
// A media player that says Playing over MPRIS (browsers, VLC, mpv, Spotify...) or any audio stream that is
// not corked in PipeWire/PulseAudio (games, players without MPRIS; system "event" sounds are ignored).
// Switching on is quick (~2 s), switching off waits 8 s so a short pause does not flicker the lamps.
#pragma once
#include <QObject>
#include <QProcess>
#include <QTimer>

class MediaWatch : public QObject {
    Q_OBJECT
public:
    explicit MediaWatch(QObject *parent = nullptr);
    // begin polling; assumePlaying: it is switched on while the lamps already run, so the first quiet 8 s turn it off
    void start(bool assumePlaying = false);
    void stop();
    bool playing() const { return m_playing; }

signals:
    void playingChanged(bool playing);

private:
    void poll();
    bool mprisPlaying() const;
    void audioDone();
    QTimer m_timer;
    QProcess m_pactl;
    bool m_audio = false, m_playing = false;
    int m_idlePolls = 0;
};
