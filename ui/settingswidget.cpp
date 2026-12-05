// SPDX-License-Identifier: GPL-3.0-or-later
#include "settingswidget.h"
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFile>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QSlider>
#include <QVBoxLayout>
#include "lampmap.h"
#include "model/huesync_model.h"

namespace {
QLabel *note(const QString &text) {
    auto *l = new QLabel(text);
    l->setWordWrap(true);
    l->setForegroundRole(QPalette::PlaceholderText);
    return l;
}
QRectF rectFrom(const QJsonArray &a) {   // [x0, x1, y0, y1] -> QRectF(x, y, w, h)
    return a.size() == 4 ? QRectF(a[0].toDouble(), a[2].toDouble(), a[1].toDouble() - a[0].toDouble(), a[3].toDouble() - a[2].toDouble()) : QRectF();
}
QString runTool(const QString &prog, const QStringList &args) {
    QProcess p;
    p.start(prog, args);
    if (!p.waitForFinished(500)) { p.kill(); return {}; }
    return QString::fromUtf8(p.readAllStandardOutput());
}
QString intensityName(double v) {
    return v < 0.125 ? QStringLiteral("Extra subtle") : QString::fromLatin1(hs::presetFromSlider(v).name);
}
}  // namespace

SettingsWidget::SettingsWidget(QWidget *parent) : QWidget(parent) {
    build();
    m_liveTimer.setInterval(300);
    connect(&m_liveTimer, &QTimer::timeout, this, &SettingsWidget::pollLive);
    m_checkTimer.setInterval(5000);
    connect(&m_checkTimer, &QTimer::timeout, this, &SettingsWidget::probeBridge);
    m_throttle.setInterval(120);
    m_throttle.setSingleShot(true);
    connect(&m_throttle, &QTimer::timeout, this, [this] {
        for (auto it = m_pending.begin(); it != m_pending.end(); ++it) m_d.call(it.value().first, {it.value().second});
        m_pending.clear();
    });
    connect(&m_avahi, &QProcess::finished, this, [this] {
        // avahi-browse -rpt output: "=;iface;IPv4;name;_hue._tcp;local;host;ADDRESS;port;txt"
        QString ip;
        for (const QString &line : QString::fromUtf8(m_avahi.readAllStandardOutput()).split('\n')) {
            const QStringList f = line.split(';');
            if (f.value(0) == "=" && f.value(2) == "IPv4" && !f.value(7).isEmpty()) { ip = f.value(7); break; }
        }
        m_findBtn->setEnabled(true);
        if (ip.isEmpty()) m_pairStatus->setText(tr("No bridge found automatically. Enter its IP address (Hue app → Settings → Bridges, or your router)."));
        else { m_ip->setText(ip); m_pairStatus->setText(tr("Found a bridge at %1.").arg(ip)); }
    });
    connect(&m_avahi, &QProcess::errorOccurred, this, [this] {
        m_findBtn->setEnabled(true);
        m_pairStatus->setText(tr("Automatic search needs avahi-browse. Enter the bridge's IP address instead."));
    });
    connect(&m_probe, &QTcpSocket::connected, this, [this] { showChecks(int(m_probeClock.elapsed())); m_probe.abort(); });
    connect(&m_probe, &QTcpSocket::errorOccurred, this, [this] { showChecks(-1); });
}

void SettingsWidget::build() {
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    outer->addWidget(scroll);
    auto *page = new QWidget;
    scroll->setWidget(page);
    auto *root = new QVBoxLayout(page);

    auto *title = new QLabel(tr("Hue Sync"));
    QFont tf = title->font();
    tf.setPointSizeF(tf.pointSizeF() * 1.6);
    tf.setBold(true);
    title->setFont(tf);
    m_subtitle = note(tr("Ambient light for your screen"));
    root->addWidget(title);
    root->addWidget(m_subtitle);

    // ---- pairing (until a bridge is paired)
    m_pairCard = new QGroupBox(tr("Connect to your Hue Bridge"));
    auto *pv = new QVBoxLayout(m_pairCard);
    pv->addWidget(note(tr("Enter the bridge's IP address, press Pair, then push the round link button on top of the bridge.")));
    auto *pr = new QHBoxLayout;
    m_ip = new QLineEdit;
    m_ip->setPlaceholderText(QStringLiteral("192.168.0.x"));
    m_findBtn = new QPushButton(tr("Find bridge"));
    m_pairBtn = new QPushButton(tr("Pair"));
    pr->addWidget(m_ip, 1);
    pr->addWidget(m_findBtn);
    pr->addWidget(m_pairBtn);
    pv->addLayout(pr);
    m_pairStatus = note(QString());
    pv->addWidget(m_pairStatus);
    root->addWidget(m_pairCard);
    connect(m_findBtn, &QPushButton::clicked, this, &SettingsWidget::findBridge);
    connect(m_pairBtn, &QPushButton::clicked, this, [this] {
        if (m_live.value("pairing").toObject().value("state").toString() == "waiting") m_d.call("CancelPair");
        else m_d.call("Pair", {m_ip->text().trimmed()});
    });

    m_mainBox = new QWidget;
    auto *mv = new QVBoxLayout(m_mainBox);
    mv->setContentsMargins(0, 0, 0, 0);
    root->addWidget(m_mainBox);

    // ---- sync: lamp map + start
    auto *sync = new QGroupBox(tr("Sync"));
    auto *sv = new QVBoxLayout(sync);
    m_map = new LampMap;
    sv->addWidget(m_map);
    sv->addWidget(note(tr("Each numbered light follows the part of the picture with the same number. Click a lamp to see which one it is.")));
    auto *eb = new QHBoxLayout;
    m_editBtn = new QPushButton(tr("Edit zones"));
    m_autoBtn = new QPushButton(tr("Automatic zones"));
    m_autoBtn->hide();
    eb->addStretch();
    eb->addWidget(m_editBtn);
    eb->addWidget(m_autoBtn);
    eb->addStretch();
    sv->addLayout(eb);
    m_status = new QLabel;
    m_status->setWordWrap(true);
    m_status->setAlignment(Qt::AlignCenter);
    sv->addWidget(m_status);
    m_start = new QPushButton(tr("Start sync"));
    m_start->setMinimumHeight(44);
    QFont bf = m_start->font();
    bf.setBold(true);
    bf.setPointSizeF(bf.pointSizeF() * 1.2);
    m_start->setFont(bf);
    sv->addWidget(m_start);
    mv->addWidget(sync);
    connect(m_start, &QPushButton::clicked, this, [this] { m_d.call("Toggle"); });
    connect(m_map, &LampMap::lampClicked, this, [this](int id) { m_d.call("Identify", {id}); });
    connect(m_editBtn, &QPushButton::clicked, this, [this] {
        const bool on = !m_map->editing();
        m_map->setEditing(on);
        m_editBtn->setText(on ? tr("Done") : tr("Edit zones"));
        m_autoBtn->setVisible(on);
    });
    auto currentAreaId = [this] {
        const QString name = m_info.value("settings").toObject().value("area").toString();
        const QJsonArray areas = m_info.value("areas").toArray();
        for (const auto &a : areas) if (a.toObject().value("name").toString() == name) return a.toObject().value("id").toString();
        return areas.isEmpty() ? QString() : areas.first().toObject().value("id").toString();
    };
    connect(m_map, &LampMap::zonesEdited, this, [this, currentAreaId](const QMap<int, QRectF> &zones) {
        QJsonObject o;
        for (auto it = zones.begin(); it != zones.end(); ++it)
            o[QString::number(it.key())] = QJsonArray{it.value().left(), it.value().right(), it.value().top(), it.value().bottom()};
        m_d.call("SetZones", {currentAreaId(), QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact))});
    });
    connect(m_autoBtn, &QPushButton::clicked, this, [this, currentAreaId] {
        m_d.call("SetZones", {currentAreaId(), QStringLiteral("{}")});
        QTimer::singleShot(150, this, [this] { refreshInfo(false); });
    });

    // ---- entertainment area
    auto *areaCard = new QGroupBox(tr("Entertainment area"));
    m_areaBox = new QVBoxLayout(areaCard);
    m_areaGroup = new QButtonGroup(this);
    mv->addWidget(areaCard);

    // ---- light
    auto *light = new QGroupBox(tr("Light"));
    auto *lf = new QFormLayout(light);
    m_brightness = new QSlider(Qt::Horizontal);
    m_brightness->setRange(1, 100);
    m_brightnessLabel = new QLabel;
    m_brightnessLabel->setMinimumWidth(80);
    auto *br = new QHBoxLayout;
    br->addWidget(m_brightness, 1);
    br->addWidget(m_brightnessLabel);
    lf->addRow(tr("Brightness"), br);
    m_intensity = new QSlider(Qt::Horizontal);
    m_intensity->setRange(0, 100);
    m_intensityLabel = new QLabel;
    m_intensityLabel->setMinimumWidth(80);
    auto *ir = new QHBoxLayout;
    ir->addWidget(m_intensity, 1);
    ir->addWidget(m_intensityLabel);
    lf->addRow(tr("Intensity"), ir);
    lf->addRow(note(tr("Left: calm, gradual colour changes. Right: fast and punchy.")));
    mv->addWidget(light);
    connect(m_brightness, &QSlider::valueChanged, this, [this](int v) {
        m_brightnessLabel->setText(QStringLiteral("%1 %").arg(v));
        if (!m_loading) sendLater("brightness", "SetBrightness", v / 100.0);
    });
    connect(m_intensity, &QSlider::valueChanged, this, [this](int v) {
        m_intensityLabel->setText(intensityName(v / 100.0));
        if (!m_loading) sendLater("intensity", "SetIntensity", v / 100.0);
    });

    // ---- options
    auto *opt = new QGroupBox(tr("Options"));
    auto *ov = new QVBoxLayout(opt);
    m_mediaOnly = new QCheckBox(tr("Only while a video or game plays"));
    ov->addWidget(m_mediaOnly);
    ov->addWidget(note(tr("Your normal light stays on while nothing plays. Detects media players (MPRIS, e.g. browsers, VLC, mpv) and any playing audio.")));
    m_autoStart = new QCheckBox(tr("Start sync when I log in"));
    ov->addWidget(m_autoStart);
    auto *sf = new QFormLayout;
    m_output = new QComboBox;
    m_colorSpace = new QComboBox;
    m_colorSpace->addItem(tr("Automatic"), "auto");
    m_colorSpace->addItem(tr("SDR (sRGB)"), "srgb");
    m_colorSpace->addItem(tr("HDR (PQ / HDR10)"), "pq");
    m_refWhite = new QDoubleSpinBox;
    m_refWhite->setRange(80, 1000);
    m_refWhite->setSuffix(tr(" nits"));
    m_refWhite->setDecimals(0);
    sf->addRow(tr("Screen to follow"), m_output);
    sf->addRow(tr("Screen colours"), m_colorSpace);
    sf->addRow(tr("HDR reference white"), m_refWhite);
    ov->addLayout(sf);
    ov->addWidget(note(tr("HDR screens: colours are converted from HDR10 to what the lamps can show. 203 nits is the standard reference white; raise it if the lamps look too bright.")));
    mv->addWidget(opt);
    connect(m_mediaOnly, &QCheckBox::toggled, this, [this](bool on) { if (!m_loading) m_d.call("SetMediaOnly", {on}); });
    connect(m_autoStart, &QCheckBox::toggled, this, [this](bool on) { if (!m_loading) m_d.call("SetAutoStart", {on}); });
    connect(m_output, &QComboBox::activated, this, [this](int) { if (!m_loading) m_d.call("SetOutput", {m_output->currentData().toString()}); });
    connect(m_colorSpace, &QComboBox::activated, this, [this](int) { if (!m_loading) m_d.call("SetColorSpace", {m_colorSpace->currentData().toString()}); });
    connect(m_refWhite, &QDoubleSpinBox::editingFinished, this, [this] { if (!m_loading) m_d.call("SetReferenceWhite", {m_refWhite->value()}); });

    // ---- connection
    auto *conn = new QGroupBox(tr("Connection"));
    m_checkBox = new QVBoxLayout(conn);
    mv->addWidget(conn);

    // ---- more
    auto *more = new QGroupBox(tr("More"));
    auto *mo = new QVBoxLayout(more);
    m_moreLabel = new QLabel;
    mo->addWidget(m_moreLabel);
    auto *forget = new QPushButton(tr("Forget bridge"));
    mo->addWidget(forget, 0, Qt::AlignLeft);
    mv->addWidget(more);
    connect(forget, &QPushButton::clicked, this, [this] { m_d.call("Forget"); QTimer::singleShot(300, this, [this] { refreshInfo(true); }); });
    root->addStretch();
    m_mainBox->hide();
}

void SettingsWidget::sendLater(const QString &key, const QString &method, const QVariant &value) {
    m_pending[key] = {method, value};
    m_throttle.start();
}

void SettingsWidget::showEvent(QShowEvent *e) {
    QWidget::showEvent(e);
    refreshInfo(true);
    m_liveTimer.start();
    m_checkTimer.start();
    probeBridge();
}

void SettingsWidget::hideEvent(QHideEvent *e) {
    QWidget::hideEvent(e);
    m_liveTimer.stop();
    m_checkTimer.stop();
}

// ------------------------------------------------------------------ data from the daemon
void SettingsWidget::refreshInfo(bool force) {
    if (m_infoBusy) return;
    m_infoBusy = true;
    m_d.callJson("Info", {force}, [this](const QJsonObject &o) {
        m_infoBusy = false;
        if (!o.isEmpty()) applyInfo(o);
        else m_subtitle->setText(tr("Cannot reach the Hue Sync daemon (huesyncd)."));
    });
}

void SettingsWidget::applyInfo(const QJsonObject &info) {
    const QString oldIp = m_info.value("bridgeIp").toString();
    m_info = info;
    if (info.value("bridgeIp").toString() != oldIp) QTimer::singleShot(0, this, &SettingsWidget::probeBridge);
    const bool paired = info.value("paired").toBool();
    m_pairCard->setVisible(!paired);
    m_mainBox->setVisible(paired);
    m_subtitle->setText(paired ? info.value("bridgeName").toString(tr("Hue Bridge")) : tr("Ambient light for your screen"));
    if (!paired) {
        // while pairing, the daemon's Live() drives the card (applyLive)
        return;
    }
    m_loading = true;
    const QJsonObject s = info.value("settings").toObject();
    m_brightness->setValue(int(s.value("brightness").toDouble() * 100 + 0.5));
    m_intensity->setValue(int(s.value("intensity").toDouble() * 100 + 0.5));
    m_mediaOnly->setChecked(s.value("mediaOnly").toBool());
    m_autoStart->setChecked(s.value("autoStart").toBool());
    m_output->clear();
    m_output->addItem(tr("Automatic (first external screen)"), QString());
    for (const auto &o : info.value("outputs").toArray()) m_output->addItem(o.toString(), o.toString());
    const int oi = m_output->findData(s.value("output").toString());
    m_output->setCurrentIndex(oi < 0 ? 0 : oi);
    m_colorSpace->setCurrentIndex(std::max(0, m_colorSpace->findData(s.value("colorSpace").toString())));
    m_refWhite->setValue(s.value("referenceWhite").toDouble(203));
    m_moreLabel->setText(tr("Connected to %1 (%2)").arg(info.value("bridgeName").toString(tr("Hue Bridge")), info.value("bridgeIp").toString()));
    m_loading = false;
    fillAreas();
    fillLamps();
}

void SettingsWidget::fillAreas() {
    const QJsonArray areas = m_info.value("areas").toArray();
    QString cur = m_info.value("settings").toObject().value("area").toString();
    if (cur.isEmpty() && !areas.isEmpty()) cur = areas.first().toObject().value("name").toString();
    QString key = m_info.value("areaError").toString() + "|" + cur;
    for (const auto &a : areas) key += a.toObject().value("name").toString() + QString::number(a.toObject().value("channels").toArray().size());
    if (key == m_infoKey) return;
    m_infoKey = key;
    while (QLayoutItem *it = m_areaBox->takeAt(0)) { delete it->widget(); delete it; }
    for (auto *b : m_areaGroup->buttons()) m_areaGroup->removeButton(b);
    if (areas.isEmpty()) {
        m_areaBox->addWidget(note(m_info.value("areaError").toString(tr("Loading…"))));
        auto *retry = new QPushButton(tr("Retry"));
        connect(retry, &QPushButton::clicked, this, [this] { refreshInfo(true); });
        m_areaBox->addWidget(retry, 0, Qt::AlignLeft);
        return;
    }
    for (const auto &a : areas) {
        const QJsonObject ao = a.toObject();
        const QString name = ao.value("name").toString();
        auto *rb = new QRadioButton(tr("%1  ·  %n light(s)", nullptr, ao.value("channels").toArray().size()).arg(name));
        rb->setChecked(name == cur);
        m_areaGroup->addButton(rb);
        m_areaBox->addWidget(rb);
        connect(rb, &QRadioButton::clicked, this, [this, name] {
            QJsonObject s = m_info.value("settings").toObject();
            s["area"] = name;
            m_info["settings"] = s;
            m_d.call("SetArea", {name});
            fillLamps();
        });
    }
}

void SettingsWidget::fillLamps() {
    QString cur = m_info.value("settings").toObject().value("area").toString();
    QJsonObject area;
    for (const auto &a : m_info.value("areas").toArray())
        if (a.toObject().value("name").toString() == cur || (cur.isEmpty() && area.isEmpty())) area = a.toObject();
    QList<MapLamp> lamps;
    for (const auto &c : area.value("channels").toArray()) {
        const QJsonObject co = c.toObject();
        MapLamp l;
        l.id = co.value("id").toInt();
        l.name = co.value("name").toString(tr("Lamp %1").arg(l.id + 1));
        l.x = co.value("x").toDouble(); l.y = co.value("y").toDouble(); l.z = co.value("z").toDouble();
        l.autoZone = rectFrom(co.value("auto").toArray());
        l.custom = co.contains("zone");
        if (l.custom) l.zone = rectFrom(co.value("zone").toArray());
        lamps << l;
    }
    m_map->setLamps(lamps);
}

void SettingsWidget::pollLive() {
    if (m_liveBusy || !DaemonClient::running()) return;
    m_liveBusy = true;
    m_d.callJson("Live", {m_mainBox->isVisible()}, [this](const QJsonObject &o) {
        m_liveBusy = false;
        if (!o.isEmpty()) applyLive(o);
    });
}

void SettingsWidget::applyLive(const QJsonObject &live) {
    m_live = live;
    const QString state = live.value("state").toString();
    const QJsonObject pr = live.value("pairing").toObject();
    const QString ps = pr.value("state").toString();
    if (!m_info.value("paired").toBool() || ps == "ok") {
        if (ps == "waiting") {
            m_pairBtn->setText(tr("Cancel"));
            m_pairStatus->setText(tr("Push the round link button on the bridge now… (%1 s left)").arg(pr.value("secondsLeft").toInt()));
        } else {
            m_pairBtn->setText(tr("Pair"));
            if (ps == "failed") m_pairStatus->setText(tr("Pairing failed: %1").arg(pr.value("error").toString()));
        }
        if (ps == "ok" && !m_info.value("paired").toBool()) { m_pairStatus->setText(tr("Paired.")); refreshInfo(true); }
    }
    const bool active = state == "streaming" || state == "starting" || state == "waiting";
    m_start->setText(active ? tr("Stop sync") : tr("Start sync"));
    m_status->setText(live.value("status").toString());
    QHash<int, QColor> colors;
    for (const auto &c : live.value("colors").toArray()) {
        const QJsonArray a = c.toArray();
        colors[a[0].toInt()] = QColor(a[1].toInt(), a[2].toInt(), a[3].toInt());
    }
    m_map->setColors(colors);
    const QJsonObject pic = live.value("picture").toObject();
    if (!pic.isEmpty()) {
        const QByteArray rgb = QByteArray::fromBase64(pic.value("rgb").toString().toLatin1());
        const int w = pic.value("w").toInt(), h = pic.value("h").toInt();
        if (w > 0 && h > 0 && rgb.size() >= w * h * 3) {
            QImage img(reinterpret_cast<const uchar *>(rgb.constData()), w, h, w * 3, QImage::Format_RGB888);
            const QJsonArray c = live.value("content").toArray();   // left, right, top, bottom (fractions)
            const QRectF content = c.size() == 4 ? QRectF(QPointF(c[0].toDouble(), c[2].toDouble()), QPointF(c[1].toDouble(), c[3].toDouble())) : QRectF(0, 0, 1, 1);
            m_map->setPicture(img.copy(), content);
            m_havePicture = true;
        }
    } else if (m_havePicture && state != "streaming") {
        m_map->setPicture(QImage());
        m_havePicture = false;
    }
}

// ------------------------------------------------------------------ bridge search
void SettingsWidget::findBridge() {
    m_findBtn->setEnabled(false);
    m_pairStatus->setText(tr("Looking for a bridge…"));
    m_avahi.start(QStringLiteral("avahi-browse"), {QStringLiteral("-rpt"), QStringLiteral("_hue._tcp")});
}

// ------------------------------------------------------------------ connection checks
void SettingsWidget::probeBridge() {
    const QString ip = m_info.value("bridgeIp").toString();
    if (ip.isEmpty()) { showChecks(-2); return; }
    if (m_probe.state() != QAbstractSocket::UnconnectedState) return;
    m_probeClock.start();
    m_probe.connectToHost(ip, 443);
}

void SettingsWidget::showChecks(int bridgeMs) {
    struct Check { int level; QString title, detail, advice; };   // 0 good, 1 could be better, 2 problem
    QList<Check> out;
    const QString ip = m_info.value("bridgeIp").toString();
    if (bridgeMs == -2 && ip.isEmpty()) return;
    if (bridgeMs < 0) out << Check{2, tr("Hue Bridge"), tr("Not reachable at %1").arg(ip), tr("Check that the bridge is powered and that this computer is on the same network.")};
    else if (bridgeMs > 150) out << Check{1, tr("Hue Bridge"), tr("Slow answer · %1 ms").arg(bridgeMs), tr("The network is busy or the signal is weak. A cable or a stronger Wi-Fi signal helps.")};
    else out << Check{0, tr("Hue Bridge"), tr("Reachable · %1 ms").arg(bridgeMs), QString()};

    // how this computer reaches the bridge
    const QString route = runTool("ip", {"-4", "route", "get", ip});
    const QRegularExpressionMatch dm = QRegularExpression(R"(\bdev\s+(\S+))").match(route);
    const QString dev = dm.hasMatch() ? dm.captured(1) : QString();
    static const QRegularExpression vpnName(R"(^(tun|tap|wg|tailscale|ppp|zt|nordlynx|proton|utun|ipsec))");
    const bool viaVpn = !dev.isEmpty() && vpnName.match(dev).hasMatch();
    if (dev.isEmpty()) {
        out << Check{2, tr("Network"), tr("No route to the bridge"), tr("Connect this computer to the same network as the Hue Bridge.")};
    } else if (QFile::exists("/sys/class/net/" + dev + "/wireless")) {
        int dbm = -127;
        QFile f("/proc/net/wireless");
        if (f.open(QIODevice::ReadOnly))
            for (const QString &line : QString::fromUtf8(f.readAll()).split('\n')) {
                const QStringList t = line.simplified().split(' ');
                if (t.value(0) == dev + ":" && t.size() >= 4) dbm = int(t[3].toDouble());
            }
        const QRegularExpressionMatch fm = QRegularExpression(R"(freq:\s*(\d+))").match(runTool("iw", {"dev", dev, "link"}));
        const QString band = fm.hasMatch() ? (fm.captured(1).toInt() >= 4900 ? "5 GHz" : "2.4 GHz") : QString();
        const QString signal = dbm <= -127 || dbm >= 0 ? QString() : dbm >= -60 ? tr("strong signal") : dbm >= -70 ? tr("medium signal") : tr("weak signal");
        QStringList parts{"Wi-Fi"};
        if (!band.isEmpty()) parts << band;
        if (!signal.isEmpty()) parts << QStringLiteral("%1 (%2 dBm)").arg(signal).arg(dbm);
        const QString detail = parts.join(" · ");
        if (dbm > -127 && dbm < -70) out << Check{2, tr("Network"), detail, tr("Move closer to the router or use an Ethernet cable.")};
        else if (dbm > -127 && dbm < -60) out << Check{1, tr("Network"), detail, tr("A stronger signal or Ethernet keeps the stream steadier.")};
        else if (band == "2.4 GHz") out << Check{1, tr("Network"), detail, tr("2.4 GHz Wi-Fi shares the air with the Hue lights (Zigbee). 5 GHz Wi-Fi or Ethernet is steadier.")};
        else out << Check{0, tr("Network"), detail, QString()};
    } else if (viaVpn) {
        out << Check{1, tr("Network"), tr("Through %1").arg(dev), QString()};
    } else {
        out << Check{0, tr("Network"), tr("Ethernet (cable)") + " · " + dev, QString()};
    }

    // a VPN in the way
    bool anyVpn = false;
    QFile ops;
    for (const QString &n : QDir("/sys/class/net").entryList(QDir::Dirs | QDir::NoDotAndDotDot))
        if (vpnName.match(n).hasMatch()) {
            ops.setFileName("/sys/class/net/" + n + "/operstate");
            if (ops.open(QIODevice::ReadOnly) && ops.readAll().trimmed() != "down") anyVpn = true;
            ops.close();
        }
    if (viaVpn) out << Check{1, tr("VPN"), tr("A VPN carries the light stream"), tr("Let the VPN skip local addresses (192.168.x.x), otherwise the stream may break every few minutes.")};
    else out << Check{0, tr("VPN"), anyVpn ? tr("VPN active, the light stream goes around it") : tr("No VPN"), QString()};

    // same network as the bridge: a direct route has no gateway
    if (!dev.isEmpty() && !viaVpn)
        out << (route.contains(" via ") ? Check{1, tr("Same network"), tr("The bridge is in another subnet"), tr("Entertainment streaming works best when the computer and the bridge share one network.")}
                                         : Check{0, tr("Same network"), tr("This computer and the bridge share one network"), QString()});

    // the running stream
    const QString state = m_live.value("state").toString();
    const int drops = m_live.value("drops").toInt(), fps = m_live.value("sendFps").toInt();
    if (state == "streaming" || state == "starting") {
        if (drops > 2) out << Check{2, tr("Stream"), tr("Interrupted %n time(s) since the start, reconnected each time", nullptr, drops), tr("Something on the network cuts the stream: see the points above (VPN, Wi-Fi signal).")};
        else if (drops > 0) out << Check{1, tr("Stream"), tr("Interrupted %n time(s) since the start, reconnected automatically", nullptr, drops), QString()};
        else if (state == "streaming" && fps > 0 && fps < 40) out << Check{1, tr("Stream"), tr("Only %1 updates/s").arg(fps), tr("The computer is busy or the network is slow. A cable or 5 GHz Wi-Fi helps.")};
        else if (state == "streaming") out << Check{0, tr("Stream"), tr("Steady · %1 updates/s").arg(fps), QString()};
    } else if (state == "waiting") {
        out << Check{0, tr("Stream"), tr("Ready, waiting for a video or game"), QString()};
    }

    while (QLayoutItem *it = m_checkBox->takeAt(0)) { delete it->widget(); delete it; }
    static const char *dots[] = {"#2ecc71", "#f1c40f", "#e74c3c"};
    for (const auto &c : out) {
        auto *l = new QLabel(QStringLiteral("<span style='color:%1'>●</span>&nbsp; <b>%2</b> &nbsp;%3%4")
                                 .arg(dots[c.level], c.title.toHtmlEscaped(), c.detail.toHtmlEscaped(),
                                      c.advice.isEmpty() ? QString() : QStringLiteral("<br><small><i>%1</i></small>").arg(c.advice.toHtmlEscaped())));
        l->setWordWrap(true);
        l->setTextFormat(Qt::RichText);
        m_checkBox->addWidget(l);
    }
}
