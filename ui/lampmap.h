// SPDX-License-Identifier: GPL-3.0-or-later
// The lamp map, a port of the Android app's LampMapView: the room seen from above with the screen at the top
// (live picture), every lamp at its real position in the room (x left/right, y front/back) with a glow in its
// live colour, a number, its name, and a dashed line to the part of the picture it follows (the zone, outlined
// and tinted in the lamp's colour). Numbers run left to right. Edit mode: only the screen, large; drag a zone
// to move it, drag a corner to resize it.
#pragma once
#include <QHash>
#include <QImage>
#include <QMap>
#include <QElapsedTimer>
#include <QWidget>

struct MapLamp {
    int id = 0;
    QString name;
    double x = 0, y = 0, z = 0;   // position in the entertainment area, -1..1
    QRectF autoZone;              // the automatic zone, fractions of the picture: left, top, width, height
    QRectF zone;                  // the user's own zone (valid when custom)
    bool custom = false;
};

class LampMap : public QWidget {
    Q_OBJECT
public:
    explicit LampMap(QWidget *parent = nullptr);
    void setLamps(const QList<MapLamp> &lamps);
    void setColors(const QHash<int, QColor> &colors) { m_colors = colors; update(); }
    // content: the part of the picture without black bars, fractions (left, top, width, height)
    void setPicture(const QImage &img, const QRectF &content = QRectF(0, 0, 1, 1)) { m_picture = img; m_content = content; update(); }
    void setEditing(bool on);
    bool editing() const { return m_editing; }
    QSize sizeHint() const override { return {560, 300}; }

signals:
    void lampClicked(int id);                            // a lamp or its zone was picked: make it show itself
    void zonesEdited(const QMap<int, QRectF> &custom);   // every custom zone (fractions of the picture), after a change

protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;

private:
    struct Geometry { QRectF tv, screen, content; };
    Geometry geometry() const;
    std::array<double, 4> zoneOf(const MapLamp &l) const;   // left, right, top, bottom
    QRectF zonePx(const MapLamp &l, const Geometry &g) const;
    const MapLamp *lamp(int id) const;
    MapLamp *lamp(int id);
    void picked(int id);
    double dp() const { return std::max(1.0, fontMetrics().height() / 16.0); }

    QList<MapLamp> m_lamps;
    QHash<int, QColor> m_colors;
    QImage m_picture;
    QRectF m_content{0, 0, 1, 1};
    bool m_editing = false;
    int m_selected = -1;
    int m_corner = -1;   // 0 left-top, 1 right-top, 2 left-bottom, 3 right-bottom, 4 move, -1 none
    QPointF m_start;
    std::array<double, 4> m_startZone{};
    bool m_changed = false;
    QElapsedTimer m_pickedAt;
};
