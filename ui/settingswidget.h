// SPDX-License-Identifier: GPL-3.0-or-later
// The Hue Sync settings window: start/stop, lamp map with zone editing, entertainment area, light, options,
// connection checks, bridge pairing. Pure D-Bus client of huesyncd; used by the LXQt panel plugin and by the
// stand-alone `huesync-settings` program.
#pragma once
#include <QElapsedTimer>
#include <QJsonObject>
#include <QProcess>
#include <QTcpSocket>
#include <QTimer>
#include <QWidget>
#include "daemonclient.h"

class QButtonGroup;
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QGroupBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSlider;
class QVBoxLayout;
class LampMap;

class SettingsWidget : public QWidget {
    Q_OBJECT
public:
    explicit SettingsWidget(QWidget *parent = nullptr);
    QSize sizeHint() const override { return {600, 820}; }

protected:
    void showEvent(QShowEvent *) override;
    void hideEvent(QHideEvent *) override;

private:
    void build();
    void refreshInfo(bool force);
    void applyInfo(const QJsonObject &info);
    void pollLive();
    void applyLive(const QJsonObject &live);
    void fillAreas();
    void fillLamps();
    void probeBridge();
    void showChecks(int bridgeMs);
    void findBridge();
    void sendLater(const QString &key, const QString &method, const QVariant &value);

    DaemonClient m_d;
    QTimer m_liveTimer, m_checkTimer, m_throttle;
    QJsonObject m_info, m_live;
    bool m_infoBusy = false, m_liveBusy = false, m_havePicture = false;
    QString m_infoKey;
    QMap<QString, QPair<QString, QVariant>> m_pending;   // debounced slider values
    QProcess m_avahi;
    QTcpSocket m_probe;
    QElapsedTimer m_probeClock;

    // widgets
    QLabel *m_subtitle = nullptr, *m_status = nullptr, *m_pairStatus = nullptr, *m_intensityLabel = nullptr,
           *m_brightnessLabel = nullptr, *m_moreLabel = nullptr;
    QGroupBox *m_pairCard = nullptr;
    QWidget *m_mainBox = nullptr;
    QLineEdit *m_ip = nullptr;
    QPushButton *m_pairBtn = nullptr, *m_findBtn = nullptr, *m_start = nullptr, *m_editBtn = nullptr, *m_autoBtn = nullptr;
    LampMap *m_map = nullptr;
    QVBoxLayout *m_areaBox = nullptr, *m_checkBox = nullptr;
    QButtonGroup *m_areaGroup = nullptr;
    QSlider *m_brightness = nullptr, *m_intensity = nullptr;
    QCheckBox *m_mediaOnly = nullptr, *m_autoStart = nullptr;
    QComboBox *m_output = nullptr, *m_colorSpace = nullptr;
    QDoubleSpinBox *m_refWhite = nullptr;
    bool m_loading = false;
};
