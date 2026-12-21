#include "main_window.hpp"

#include <QApplication>
#include <QIcon>
#include <QTimer>

#include <clocale>
#include <iostream>
#include <string_view>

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
    app.setDesktopFileName("gearup-linux");
    app.setWindowIcon(QIcon::fromTheme("gearup-linux"));

    gearup::gui::MainWindow win;
    if (smoke_test) {
        win.show();
        QTimer::singleShot(50, &app, &QApplication::quit);
        int rc = app.exec();
        std::cout << "[gui-smoke] OK (exit=" << rc << ")\n";
        return rc;
    }

    win.show();
    return app.exec();
}
