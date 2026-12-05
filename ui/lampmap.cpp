// SPDX-License-Identifier: GPL-3.0-or-later
#include "lampmap.h"
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QRadialGradient>
#include <QToolTip>
#include <algorithm>
#include <cmath>

LampMap::LampMap(QWidget *parent) : QWidget(parent) {
    setMinimumHeight(300);
    setMouseTracking(true);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

void LampMap::setLamps(const QList<MapLamp> &lamps) {
    m_lamps = lamps;
    if (!lamp(m_selected)) m_selected = m_lamps.isEmpty() ? -1 : m_lamps.first().id;
    update();
}

void LampMap::setEditing(bool on) {
    m_editing = on;
    m_corner = -1;
    setCursor(Qt::ArrowCursor);
    if (on && !m_lamps.isEmpty()) { m_selected = m_lamps.first().id; m_pickedAt.invalidate(); picked(m_selected); }
    update();
}

const MapLamp *LampMap::lamp(int id) const { for (const auto &l : m_lamps) if (l.id == id) return &l; return nullptr; }
MapLamp *LampMap::lamp(int id) { for (auto &l : m_lamps) if (l.id == id) return &l; return nullptr; }

void LampMap::picked(int id) {   // not on every move of a drag
    if (m_pickedAt.isValid() && m_pickedAt.elapsed() < 600) return;
    m_pickedAt.start();
    emit lampClicked(id);
}

std::array<double, 4> LampMap::zoneOf(const MapLamp &l) const {
    const QRectF z = l.custom ? l.zone : l.autoZone;
    return {z.left(), z.right(), z.top(), z.bottom()};
}

// TV 16:9 at the top centre, the room below it (editing: only the TV, large)
LampMap::Geometry LampMap::geometry() const {
    const double d = dp(), w = width(), h = height();
    const double tw = m_editing ? std::min(w - 24 * d, (h - 34 * d) * 16 / 9) : std::min(w * 0.52, h * 0.8);
    const double th = tw * 9 / 16;
    Geometry g;
    g.tv = QRectF((w - tw) / 2, 4 * d, tw, th);
    g.screen = g.tv.adjusted(3 * d, 3 * d, -3 * d, -3 * d);
    g.content = QRectF(g.screen.left() + m_content.left() * g.screen.width(), g.screen.top() + m_content.top() * g.screen.height(),
                       m_content.width() * g.screen.width(), m_content.height() * g.screen.height());
    return g;
}

QRectF LampMap::zonePx(const MapLamp &l, const Geometry &g) const {
    const auto a = zoneOf(l);
    return QRectF(QPointF(g.content.left() + a[0] * g.content.width(), g.content.top() + a[2] * g.content.height()),
                  QPointF(g.content.left() + a[1] * g.content.width(), g.content.top() + a[3] * g.content.height()));
}

namespace {
// show the hue even when the lamp is dim, like a light icon
QColor brighten(const QColor &c) {
    const int m = std::max({c.red(), c.green(), c.blue(), 1});
    const double f = 255.0 / m;
    return QColor(std::min(255, int(c.red() * f)), std::min(255, int(c.green() * f)), std::min(255, int(c.blue() * f)));
}
}  // namespace

void LampMap::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform | QPainter::TextAntialiasing);
    const double d = dp(), w = width(), h = height();
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(0x1b, 0x1a, 0x24));
    p.drawRoundedRect(rect(), 8, 8);

    const bool live = !m_lamps.isEmpty() && std::all_of(m_lamps.begin(), m_lamps.end(), [this](const MapLamp &l) { return m_colors.contains(l.id); });
    const Geometry g = geometry();
    const double pad = 26 * d, top = g.tv.bottom() + 14 * d;
    auto lampX = [&](double x) { return pad + (std::clamp(x, -1.0, 1.0) + 1) / 2 * (w - 2 * pad); };
    auto lampY = [&](double y) { return top + (1 - std::clamp(y, -1.0, 1.0)) / 2 * (h - top - pad * 1.3); };
    const int n = m_lamps.size();
    auto colorOf = [&](const MapLamp &l) { return live ? brighten(m_colors.value(l.id)) : QColor(0x8a, 0x88, 0x9a); };

    // 1. the light: every lamp's glow, adding up like real light
    if (live && !m_editing) {
        p.save();
        p.setCompositionMode(QPainter::CompositionMode_Plus);
        const double radius = std::min(w, h) * 0.30;
        for (const auto &l : m_lamps) {
            QColor c = m_colors.value(l.id);
            QRadialGradient gr(lampX(l.x), lampY(l.y), radius);
            gr.setColorAt(0, QColor(c.red(), c.green(), c.blue(), 0xC0));
            gr.setColorAt(0.45, QColor(c.red(), c.green(), c.blue(), 0x40));
            gr.setColorAt(1, QColor(c.red(), c.green(), c.blue(), 0));
            p.setBrush(gr);
            p.drawEllipse(QPointF(lampX(l.x), lampY(l.y)), radius, radius);
        }
        p.restore();
    }

    // 2. the sofa where you sit, the screen with the live picture
    if (!m_editing) {
        p.setBrush(QColor(255, 255, 255, 0x22));
        p.drawRoundedRect(QRectF(w * 0.36, lampY(-0.35), w * 0.28, 12 * d), 6 * d, 6 * d);
    }
    p.setBrush(QColor(0x0b, 0x0a, 0x10));
    p.setPen(QPen(QColor(0x55, 0x53, 0x6a), 1.2 * d));
    p.drawRoundedRect(g.tv, 5 * d, 5 * d);
    p.setPen(Qt::NoPen);
    if (live && !m_picture.isNull()) p.drawImage(g.screen, m_picture);
    else p.fillRect(g.screen, QColor(0x16, 0x15, 0x1d));

    // 3. numbers left to right (then front to back), so they read like the room
    QList<int> order;
    for (int i = 0; i < n; ++i) order << i;
    std::sort(order.begin(), order.end(), [&](int a, int b) {
        return m_lamps[a].x != m_lamps[b].x ? m_lamps[a].x < m_lamps[b].x : m_lamps[a].y > m_lamps[b].y;
    });
    QList<int> num(n);
    for (int k = 0; k < n; ++k) num[order[k]] = k + 1;

    // 4. every lamp's part of the picture: tint, outline, number tag
    QList<QRectF> rects(n);
    for (int k = 0; k < n; ++k) {
        const MapLamp &l = m_lamps[order[k]];
        const QColor col = colorOf(l);
        QRectF z = zonePx(l, g);
        const bool sel = m_editing && l.id == m_selected;
        const double inset = (sel ? 3.2 * d : 1.6 * d) / 2 + k * 1.2 * d;   // overlapping zones stay apart
        z.adjust(inset, inset, -inset, -inset);
        rects[order[k]] = z;
        p.setBrush(QColor(col.red(), col.green(), col.blue(), 0x2A));
        p.setPen(QPen(QColor(col.red(), col.green(), col.blue(), 0xE6), sel ? 3.2 * d : 1.6 * d));
        p.drawRect(z);
    }
    // tags on top of all outlines, each in a free corner (or the middle) of its zone
    const double tag = 5.5 * d;
    QFont f = font();
    f.setBold(true);
    f.setPixelSize(int(8 * d + 2));
    p.setFont(f);
    QList<QPointF> placed;
    for (int i : order) {
        const QRectF &z = rects[i];
        const double m = tag + d;
        const QPointF spots[5] = {{z.left() + m, z.top() + m}, {z.right() - m, z.top() + m}, {z.left() + m, z.bottom() - m},
                                  {z.right() - m, z.bottom() - m}, z.center()};
        QPointF pt = spots[0];
        for (const auto &sp : spots)
            if (std::none_of(placed.begin(), placed.end(), [&](const QPointF &q) { return QLineF(sp, q).length() < 2.4 * tag; })) { pt = sp; break; }
        placed << pt;
        p.setPen(Qt::NoPen);
        p.setBrush(colorOf(m_lamps[i]));
        p.drawEllipse(pt, tag, tag);
        p.setPen(QColor(0x14, 0x13, 0x1a));
        p.drawText(QRectF(pt.x() - tag, pt.y() - tag, 2 * tag, 2 * tag), Qt::AlignCenter, QString::number(num[i]));
    }

    if (m_editing) {
        if (const MapLamp *l = lamp(m_selected)) {
            const QRectF z = zonePx(*l, g);
            p.setPen(Qt::NoPen);
            p.setBrush(Qt::white);
            for (const QPointF &pt : {z.topLeft(), z.topRight(), z.bottomLeft(), z.bottomRight()}) p.drawEllipse(pt, 5 * d, 5 * d);
            QFont cf = font();
            cf.setPixelSize(int(12 * d));
            p.setFont(cf);
            p.setPen(QColor(0xc9, 0xc7, 0xd6));
            const int i = int(l - m_lamps.constData());
            p.drawText(QRectF(0, h - 22 * d, w, 18 * d), Qt::AlignCenter,
                       tr("%1 · %2 · %3").arg(num[i]).arg(l->name.isEmpty() ? tr("Light") : l->name, l->custom ? tr("your zone") : tr("automatic")));
        }
        return;
    }

    // 5. lines, lamps with their number, names
    QFont nf = font();
    nf.setBold(true);
    nf.setPixelSize(int(10 * d + 1));
    QFont lf = font();
    lf.setPixelSize(int(10.5 * d + 1));
    for (int i = 0; i < n; ++i) {
        const MapLamp &l = m_lamps[i];
        const QColor col = colorOf(l);
        const double x = lampX(l.x), y = lampY(l.y);
        QPen lp(QColor(col.red(), col.green(), col.blue(), 0x70), 1.2 * d, Qt::CustomDashLine);
        lp.setDashPattern({4, 4});
        p.setPen(lp);
        p.drawLine(QPointF(x, y), QPointF(rects[i].center().x(), rects[i].bottom()));
        p.setPen(QPen(QColor(255, 255, 255, 0x66), 1.5 * d));
        p.setBrush(col);
        p.drawEllipse(QPointF(x, y), 9 * d, 9 * d);
        p.setFont(nf);
        p.setPen(QColor(0x14, 0x13, 0x1a));
        p.drawText(QRectF(x - 9 * d, y - 9 * d, 18 * d, 18 * d), Qt::AlignCenter, QString::number(num[i]));
        if (!l.name.isEmpty()) {
            p.setFont(lf);
            p.setPen(QColor(0xc9, 0xc7, 0xd6));
            QString shown = l.name;
            if (p.fontMetrics().horizontalAdvance(shown) > w * 0.3) shown = shown.left(18) + QStringLiteral("…");
            p.drawText(QRectF(x - w * 0.2, y + 9 * d + 2, w * 0.4, 16 * d), Qt::AlignHCenter | Qt::AlignTop, shown);
        }
    }
    if (m_lamps.isEmpty()) {
        p.setPen(QColor(0xc9, 0xc7, 0xd6));
        p.drawText(rect(), Qt::AlignCenter, tr("No lamps"));
    }
}

void LampMap::mousePressEvent(QMouseEvent *e) {
    if (e->button() != Qt::LeftButton || m_lamps.isEmpty()) return;
    const QPointF pt = e->position();
    const Geometry g = geometry();
    const double d = dp();
    if (!m_editing) {
        // a click on a lamp (or its zone) makes that lamp show itself
        const double w = width(), h = height(), pad = 26 * d, top = g.tv.bottom() + 14 * d;
        for (const auto &l : m_lamps) {
            const QPointF c(pad + (std::clamp(l.x, -1.0, 1.0) + 1) / 2 * (w - 2 * pad), top + (1 - std::clamp(l.y, -1.0, 1.0)) / 2 * (h - top - pad * 1.3));
            if (QLineF(pt, c).length() < 13 * d) { m_selected = l.id; m_pickedAt.invalidate(); picked(l.id); update(); return; }
        }
        int best = -1;
        double bestArea = 1e18;
        for (const auto &l : m_lamps) {
            const QRectF z = zonePx(l, g);
            if (z.contains(pt) && z.width() * z.height() < bestArea) { bestArea = z.width() * z.height(); best = l.id; }
        }
        if (best >= 0) { m_selected = best; m_pickedAt.invalidate(); picked(best); update(); }
        return;
    }
    m_corner = -1;
    const MapLamp *sel = lamp(m_selected);
    if (sel) {
        const QRectF z = zonePx(*sel, g);
        const QPointF c[4] = {z.topLeft(), z.topRight(), z.bottomLeft(), z.bottomRight()};
        for (int i = 0; i < 4; ++i) if (QLineF(pt, c[i]).length() < 14 * d) { m_corner = i; break; }
    }
    if (m_corner < 0) {
        // the selected zone first, then the smallest zone under the pointer
        int hit = -1;
        if (sel && zonePx(*sel, g).contains(pt)) hit = sel->id;
        else {
            double bestArea = 1e18;
            for (const auto &l : m_lamps) {
                const QRectF z = zonePx(l, g);
                if (z.contains(pt) && z.width() * z.height() < bestArea) { bestArea = z.width() * z.height(); hit = l.id; }
            }
        }
        if (hit >= 0) { if (hit != m_selected) m_pickedAt.invalidate(); m_selected = hit; m_corner = 4; }
    }
    if (m_corner >= 0) picked(m_selected);
    m_start = pt;
    if (const MapLamp *l = lamp(m_selected)) m_startZone = zoneOf(*l);
    update();
}

void LampMap::mouseMoveEvent(QMouseEvent *e) {
    const QPointF pt = e->position();
    const Geometry g = geometry();
    if (m_corner < 0) {
        const double d = dp();
        Qt::CursorShape cur = Qt::ArrowCursor;
        QString tip;
        if (m_editing) {
            if (const MapLamp *s = lamp(m_selected)) {
                const QRectF z = zonePx(*s, g);
                for (const QPointF &c : {z.topLeft(), z.topRight(), z.bottomLeft(), z.bottomRight()}) if (QLineF(pt, c).length() < 14 * d) cur = Qt::SizeFDiagCursor;
            }
            if (cur == Qt::ArrowCursor) for (const auto &l : m_lamps) if (zonePx(l, g).contains(pt)) { cur = Qt::SizeAllCursor; tip = l.name; }
        } else {
            for (const auto &l : m_lamps) if (zonePx(l, g).contains(pt)) { cur = Qt::PointingHandCursor; tip = l.name; }
        }
        setCursor(cur);
        if (!tip.isEmpty()) QToolTip::showText(e->globalPosition().toPoint(), tip, this); else QToolTip::hideText();
        return;
    }
    MapLamp *l = lamp(m_selected);
    if (!l) return;
    const double dx = (pt.x() - m_start.x()) / g.content.width(), dy = (pt.y() - m_start.y()) / g.content.height();
    std::array<double, 4> z = m_startZone;   // left, right, top, bottom
    constexpr double kMin = 0.06;
    if (m_corner == 4) {
        const double mx = std::clamp(dx, -z[0], 1 - z[1]), my = std::clamp(dy, -z[2], 1 - z[3]);
        z[0] += mx; z[1] += mx; z[2] += my; z[3] += my;
    } else {
        if (m_corner == 0 || m_corner == 2) z[0] = std::clamp(z[0] + dx, 0.0, z[1] - kMin); else z[1] = std::clamp(z[1] + dx, z[0] + kMin, 1.0);
        if (m_corner == 0 || m_corner == 1) z[2] = std::clamp(z[2] + dy, 0.0, z[3] - kMin); else z[3] = std::clamp(z[3] + dy, z[2] + kMin, 1.0);
    }
    l->zone = QRectF(QPointF(z[0], z[2]), QPointF(z[1], z[3]));
    l->custom = true;
    m_changed = true;
    update();
}

void LampMap::mouseReleaseEvent(QMouseEvent *) {
    const bool changed = m_changed;
    m_corner = -1;
    m_changed = false;
    if (!changed) return;
    QMap<int, QRectF> custom;
    for (const auto &l : m_lamps) if (l.custom) custom[l.id] = l.zone;
    emit zonesEdited(custom);
}
