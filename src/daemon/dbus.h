// SPDX-License-Identifier: GPL-3.0-or-later
// D-Bus interface org.huesync.Daemon1 on the session bus (service org.huesync.Daemon, path /org/huesync/Daemon)
#pragma once
#include <QDBusAbstractAdaptor>
#include "engine.h"

class DaemonAdaptor : public QDBusAbstractAdaptor {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.huesync.Daemon1")
    Q_PROPERTY(QString State READ state)
    Q_PROPERTY(QString LastError READ lastError)
    Q_PROPERTY(QString Area READ area)
    Q_PROPERTY(QString Output READ output)
    Q_PROPERTY(double Intensity READ intensity)
    Q_PROPERTY(double Brightness READ brightness)
public:
    explicit DaemonAdaptor(Engine *e) : QDBusAbstractAdaptor(e), m_e(e) {
        connect(e, &Engine::stateChanged, this, &DaemonAdaptor::StateChanged);
    }
    QString state() const { return m_e->stateName(); }
    QString lastError() const { return m_e->lastError(); }
    QString area() const { return m_e->config().area; }
    QString output() const { return m_e->config().output; }
    double intensity() const { return m_e->config().intensity; }
    double brightness() const { return m_e->config().brightness; }
public slots:
    void Start() { m_e->start(); }
    void Stop() { m_e->stop(); }
    void Toggle() { m_e->toggle(); }
    void SetArea(const QString &n) { m_e->setArea(n); }
    void SetOutput(const QString &n) { m_e->setOutput(n); }
    void SetIntensity(double v) { m_e->setIntensity(v); }
    void SetBrightness(double v) { m_e->setBrightness(v); }
    QStringList Areas() { return m_e->areaNames(); }
    // JSON for the settings window (see Engine::infoJson / liveJson)
    QString Info(bool refresh) { return m_e->infoJson(refresh); }
    QString Live(bool withPicture) { return m_e->liveJson(withPicture); }
    void SetColorSpace(const QString &cs) { m_e->setColorSpace(cs); }
    void SetReferenceWhite(double nits) { m_e->setReferenceWhite(nits); }
    void SetMediaOnly(bool on) { m_e->setMediaOnly(on); }
    void SetAutoStart(bool on) { m_e->setAutoStart(on); }
    void SetZones(const QString &areaId, const QString &json) { m_e->setZones(areaId, json); }
    void Identify(int channelId) { m_e->identify(channelId); }
    void Pair(const QString &bridgeIp) { m_e->pair(bridgeIp); }
    void CancelPair() { m_e->cancelPair(); }
    void Forget() { m_e->forget(); }
signals:
    void StateChanged();
private:
    Engine *m_e;
};
