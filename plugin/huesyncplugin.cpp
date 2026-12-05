// SPDX-License-Identifier: GPL-3.0-or-later
#include "huesyncplugin.h"
#include "settingswidget.h"
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusInterface>
#include <QDialog>
#include <QVBoxLayout>
#include <QPainter>
#include <QPainterPath>

namespace {
const QString kService = QStringLiteral("org.huesync.Daemon");
const QString kPath = QStringLiteral("/org/huesync/Daemon");
const QString kIface = QStringLiteral("org.huesync.Daemon1");
bool daemonRunning() { return QDBusConnection::sessionBus().interface()->isServiceRegistered(kService); }
// Calling a method auto-starts the daemon (D-Bus activation file org.huesync.Daemon.service)
QDBusInterface daemon() { return QDBusInterface(kService, kPath, kIface, QDBusConnection::sessionBus()); }
}  // namespace

HueSyncPlugin::HueSyncPlugin(const ILXQtPanelPluginStartupInfo &info)
    : QObject(), ILXQtPanelPlugin(info), m_watcher(kService, QDBusConnection::sessionBus(),
                                                   QDBusServiceWatcher::WatchForRegistration | QDBusServiceWatcher::WatchForUnregistration) {
    m_button.setAutoRaise(true);
    m_button.setObjectName(QStringLiteral("HueSync"));
    connect(&m_button, &QToolButton::clicked, this, &HueSyncPlugin::toggle);
    QDBusConnection::sessionBus().connect(kService, kPath, kIface, QStringLiteral("StateChanged"), this, SLOT(refresh()));
    connect(&m_watcher, &QDBusServiceWatcher::serviceRegistered, this, &HueSyncPlugin::refresh);
    connect(&m_watcher, &QDBusServiceWatcher::serviceUnregistered, this, &HueSyncPlugin::refresh);
    refresh();
}

void HueSyncPlugin::toggle() {
    QDBusInterface d = daemon();
    d.asyncCall(QStringLiteral("Toggle"));
}

void HueSyncPlugin::refresh() {
    m_state = QStringLiteral("idle");
    m_error.clear();
    if (daemonRunning()) {   // do not start the daemon just to look at its state
        QDBusInterface d = daemon();
        m_state = d.property("State").toString();
        m_error = d.property("LastError").toString();
    }
    render();
}

void HueSyncPlugin::render() {
    const QString key = m_state + QLatin1Char('|') + m_error + QLatin1Char('|') + QString::number(panel() ? panel()->iconSize() : 0);
    if (key == m_shownKey) return;
    m_shownKey = key;
    m_button.setIcon(makeIcon(m_state));
    QString tip = QStringLiteral("Hue Sync: ") + (m_state == "streaming" ? tr("on") : m_state == "starting" ? tr("starting...") :
                  m_state == "error" ? tr("error") : tr("off"));
    if (m_state == "error" && !m_error.isEmpty()) tip += QStringLiteral("\n") + m_error;
    tip += tr("\nClick to switch on/off");
    m_button.setToolTip(tip);
}

// A light bulb painted at the panel's icon size: grey = off, warm yellow = syncing, orange = starting, red = error
QIcon HueSyncPlugin::makeIcon(const QString &state) const {
    const int s = std::max(16, panel() ? panel()->iconSize() : 22);
    QPixmap pm(s, s);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    QColor fill = m_button.palette().color(QPalette::WindowText);
    fill.setAlpha(110);
    if (state == "streaming") fill = QColor(255, 196, 40);
    else if (state == "starting") fill = QColor(255, 140, 0);
    else if (state == "error") fill = QColor(220, 50, 47);
    const double u = s / 24.0;
    QPainterPath bulb;
    bulb.addEllipse(QPointF(12 * u, 10 * u), 7.2 * u, 7.2 * u);
    bulb.addRoundedRect(QRectF(9 * u, 14 * u, 6 * u, 4.5 * u), 1.5 * u, 1.5 * u);
    p.setPen(Qt::NoPen);
    p.setBrush(fill);
    p.drawPath(bulb);
    p.setBrush(m_button.palette().color(QPalette::WindowText));
    p.setOpacity(0.75);
    p.drawRoundedRect(QRectF(9 * u, 19 * u, 6 * u, 1.8 * u), 0.9 * u, 0.9 * u);
    p.drawRoundedRect(QRectF(10 * u, 21.5 * u, 4 * u, 1.6 * u), 0.8 * u, 0.8 * u);
    return QIcon(pm);
}

QDialog *HueSyncPlugin::configureDialog() {
    auto *dlg = new QDialog;
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->setWindowTitle(tr("Hue Sync"));
    auto *lay = new QVBoxLayout(dlg);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->addWidget(new SettingsWidget);
    dlg->resize(620, 800);
    return dlg;
}
