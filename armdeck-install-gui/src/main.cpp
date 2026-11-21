#include "wizard.h"

#include <QApplication>
#include <QFileInfo>
#include <QFontDatabase>
#include <QIcon>
#include <QTimer>
#include <QWidget>

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("armdeck-install-gui"));
    app.setApplicationDisplayName(QStringLiteral("安装到内置存储"));
    app.setDesktopFileName(QStringLiteral("armdeck-install-gui"));

    // Pick a font that really covers Chinese.  TaijiCJK.ttf is the Taiji
    // display face and does not expose full CJK coverage to Qt, so prefer the
    // image's Source Han / Noto CJK families and fall back to the system font.
    const QStringList families = QFontDatabase::families();
    const QStringList preferred = {
        QStringLiteral("Source Han Sans CN"),
        QStringLiteral("Noto Sans CJK SC"),
        QStringLiteral("Noto Sans CJK"),
        QStringLiteral("WenQuanYi Zen Hei"),
    };
    for (const QString &name : preferred) {
        if (!families.contains(name)) continue;
        QFont f(name);
        f.setPointSize(11);
        app.setFont(f);
        break;
    }

    Wizard w;
    w.show();
    const QByteArray shot = qgetenv("ARMDECK_INSTALL_GUI_SHOT");
    if (!shot.isEmpty()) {
        QTimer::singleShot(1500, [&w, shot]() {
            w.grab().save(QString::fromLocal8Bit(shot));
            QCoreApplication::quit();
        });
    }
    return app.exec();
}
