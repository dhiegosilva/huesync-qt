// SPDX-License-Identifier: GPL-3.0-or-later
// Development aid: renders the lamp map with made-up colours and a gradient picture to PNGs (no lamps, no screen).
#include <QApplication>
#include <QPainter>
#include "lampmap.h"

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    if (argc < 2) return 1;
    LampMap m;
    // "Bedroom Bed"-like area, positions as the bridge reports them
    m.setLamps({{0, "Bedroom Wall Spot Center", -0.56, -0.16, 0.34, QRectF(0, 0, 0.5, 1), {}, false},
                {1, "Bedroom Wall Spot", -0.44, 0.45, 0.41, QRectF(0, 0, 0.3, 0.375), {}, false},
                {2, "Bedroom Light", -0.03, 0.13, 1, QRectF(0.35, 0, 0.3, 0.2), {}, false},
                {3, "Hallway Lamp", 0.9, -0.3, 0.2, QRectF(0.5, 0, 0.5, 1), QRectF(0.6, 0.6, 0.3, 0.3), true}});
    m.setColors({{0, QColor(200, 70, 30)}, {1, QColor(90, 200, 40)}, {2, QColor(200, 70, 160)}, {3, QColor(60, 100, 230)}});
    QImage img(96, 54, QImage::Format_RGB888);
    QPainter p(&img);
    QLinearGradient g(0, 0, 96, 54);
    g.setColorAt(0, QColor(80, 200, 40)); g.setColorAt(0.5, QColor(150, 60, 40)); g.setColorAt(1, QColor(40, 80, 220));
    p.fillRect(img.rect(), g);
    p.end();
    m.setPicture(img);
    m.resize(580, 300);
    m.grab().save(QString::fromLocal8Bit(argv[1]) + "/map.png");
    m.setEditing(true);
    m.resize(580, 300);
    m.grab().save(QString::fromLocal8Bit(argv[1]) + "/map-edit.png");
    return 0;
}
