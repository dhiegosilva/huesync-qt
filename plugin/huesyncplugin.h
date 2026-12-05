// SPDX-License-Identifier: GPL-3.0-or-later
// LXQt panel plugin: one button that switches the Hue screen sync (huesyncd) on and off.
// All real work happens in the separate huesyncd process (session D-Bus org.huesync.Daemon), so a
// problem in capture or streaming can never take the panel down.
#pragma once
#include <QDBusServiceWatcher>
#include <QObject>
#include <QToolButton>
#include <lxqt/ilxqtpanelplugin.h>

class HueSyncPlugin : public QObject, public ILXQtPanelPlugin {
    Q_OBJECT
public:
    explicit HueSyncPlugin(const ILXQtPanelPluginStartupInfo &info);
    QString themeId() const override { return QStringLiteral("HueSync"); }
    QWidget *widget() override { return &m_button; }
    Flags flags() const override { return PreferRightAlignment | HaveConfigDialog; }
    QDialog *configureDialog() override;
    void realign() override { refresh(); }
    void settingsChanged() override { refresh(); }

private slots:
    void toggle();
    void refresh();

private:
    QIcon makeIcon(const QString &state) const;
    QToolButton m_button;
    QDBusServiceWatcher m_watcher;
    QString m_state = QStringLiteral("idle"), m_error;
};

class HueSyncPluginLibrary : public QObject, public ILXQtPanelPluginLibrary {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "lxqt.org/Panel/PluginInterface/3.0")
    Q_INTERFACES(ILXQtPanelPluginLibrary)
public:
    ILXQtPanelPlugin *instance(const ILXQtPanelPluginStartupInfo &info) const override { return new HueSyncPlugin(info); }
};
