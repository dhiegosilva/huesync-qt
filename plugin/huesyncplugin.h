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
    // The panel calls these on every layout pass. Changing the button's icon or tooltip triggers another
    // layout pass, so they must only redraw when something really changed (and never query D-Bus),
    // otherwise realign() -> setIcon() -> realign() spins the panel at 100 % CPU.
    void realign() override { render(); }
    void settingsChanged() override { render(); }

private slots:
    void toggle();
    void refresh();   // asks the daemon for its state, then render()

private:
    void render();
    QIcon makeIcon(const QString &state) const;
    QToolButton m_button;
    QDBusServiceWatcher m_watcher;
    QString m_state = QStringLiteral("idle"), m_error;
    QString m_shownKey;   // state, error and icon size of what the button currently shows
};

class HueSyncPluginLibrary : public QObject, public ILXQtPanelPluginLibrary {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "lxqt.org/Panel/PluginInterface/3.0")
    Q_INTERFACES(ILXQtPanelPluginLibrary)
public:
    ILXQtPanelPlugin *instance(const ILXQtPanelPluginStartupInfo &info) const override { return new HueSyncPlugin(info); }
};
