#include "main_window.hpp"

#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QIcon>
#include <QTimer>

#include <clocale>
#include <iostream>
#include <string_view>

namespace {

QIcon load_app_icon() {
    QIcon themed = QIcon::fromTheme("gearup-linux");
    if (!themed.isNull()) return themed;

    const QString appDir = QCoreApplication::applicationDirPath();
    const QStringList candidates = {
        QDir(appDir).filePath("../assets/gearup-linux.svg"),
        QDir(appDir).filePath("../share/icons/hicolor/scalable/apps/gearup-linux.svg"),
        QDir::home().filePath(".local/share/icons/hicolor/scalable/apps/gearup-linux.svg"),
        QString("/usr/local/share/icons/hicolor/scalable/apps/gearup-linux.svg"),
    };
    for (const QString& c : candidates) {
        if (QFileInfo::exists(c)) {
            QIcon icon(c);
            if (!icon.isNull()) return icon;
        }
    }
    return QIcon::fromTheme("network-wired");
}

}  // namespace

int main(int argc, char** argv) {
    bool smoke_test = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--smoke-test") {
            smoke_test = true;
        }
    }

    QApplication app(argc, argv);
    // Keep C numeric formatting so C-locale parsers never break under comma-decimal locales (e.g. ru_RU.UTF-8).
    std::setlocale(LC_NUMERIC, "C");
    app.setApplicationName("gearup-linux");
    app.setApplicationDisplayName("GearUP Linux");
    app.setOrganizationName("gearup-linux");
    app.setDesktopFileName("gearup-linux");
    app.setWindowIcon(load_app_icon());

    gearup::gui::MainWindow win(smoke_test);
    if (smoke_test) {
        win.show();
        QTimer::singleShot(60, &app, &QApplication::quit);
        int rc = app.exec();
        std::cout << "[gui-smoke] OK (exit=" << rc << ")\n";
        return rc;
    }

    win.show();
    return app.exec();
}
