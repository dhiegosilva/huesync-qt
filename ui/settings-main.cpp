// SPDX-License-Identifier: GPL-3.0-or-later
// huesync-settings: the Hue Sync settings window as a normal program (any desktop; also the LXQt plugin's dialog).
#include <QApplication>
#include <QIcon>
#include <QTimer>
#include "settingswidget.h"

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("huesync-settings"));
    QApplication::setDesktopFileName(QStringLiteral("huesync-settings"));
    SettingsWidget w;
    w.setWindowTitle(QObject::tr("Hue Sync"));
    w.setWindowIcon(QIcon::fromTheme(QStringLiteral("video-display")));
    w.resize(w.sizeHint());
    w.show();
    // development aid: HUESYNC_GRAB=/path/out.png saves a picture of the window after 2.5 s and quits
    if (const QByteArray out = qgetenv("HUESYNC_GRAB"); !out.isEmpty()) {
        w.resize(620, 1700);
        QTimer::singleShot(3500, &app, [&w, out] { w.grab().save(QString::fromLocal8Bit(out)); QApplication::quit(); });
    }
    return app.exec();
}
