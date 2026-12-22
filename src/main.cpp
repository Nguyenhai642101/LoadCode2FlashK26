#include "ui/MainWindow.h"
#include "core/FlashController.h"
#include "core/FlashHistoryLogger.h"
#include "core/SingleInstanceGuard.h"

#include <QApplication>
#include <QFont>
#include <QIcon>
#include <QMetaType>
#include <QPalette>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("K26 QSPI Flasher"));
    app.setApplicationVersion(QStringLiteral("1.0.0"));
    app.setOrganizationName(QStringLiteral("K26Flasher"));
    app.setStyle(QStringLiteral("Fusion"));
    app.setFont(QFont(QStringLiteral("Segoe UI"), 9));
    app.setWindowIcon(QIcon(QStringLiteral(":/icons/app.ico")));

    /* Prevent running two K26Flasher windows simultaneously (avoids COM & JTAG USB conflicts) */
    SingleInstanceGuard singleInstance;
    if (!singleInstance.tryLock()) {
        return 0;
    }

    /* Authentic VS Code Dark+ palette (consistent across Windows Light & Dark Mode) */
    QPalette pal;
    pal.setColor(QPalette::Window, QColor(0x1E, 0x1E, 0x1E));
    pal.setColor(QPalette::WindowText, QColor(0xD4, 0xD4, 0xD4));
    pal.setColor(QPalette::Base, QColor(0x25, 0x25, 0x26));
    pal.setColor(QPalette::AlternateBase, QColor(0x2D, 0x2D, 0x30));
    pal.setColor(QPalette::ToolTipBase, QColor(0x25, 0x25, 0x26));
    pal.setColor(QPalette::ToolTipText, QColor(0xCC, 0xCC, 0xCC));
    pal.setColor(QPalette::Text, QColor(0xD4, 0xD4, 0xD4));
    pal.setColor(QPalette::Button, QColor(0x3C, 0x3C, 0x3C));
    pal.setColor(QPalette::ButtonText, QColor(0xCC, 0xCC, 0xCC));
    pal.setColor(QPalette::BrightText, QColor(0xFF, 0xFF, 0xFF));
    pal.setColor(QPalette::Link, QColor(0x37, 0x94, 0xFF));
    pal.setColor(QPalette::Highlight, QColor(0x09, 0x47, 0x71));
    pal.setColor(QPalette::HighlightedText, QColor(0xFF, 0xFF, 0xFF));
    pal.setColor(QPalette::PlaceholderText, QColor(0xA8, 0xA8, 0xA8));
    pal.setColor(QPalette::Disabled, QPalette::Text, QColor(0x8C, 0x8C, 0x8C));
    pal.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(0x8C, 0x8C, 0x8C));
    pal.setColor(QPalette::Disabled, QPalette::WindowText, QColor(0x8C, 0x8C, 0x8C));
    app.setPalette(pal);

    qRegisterMetaType<FlashJobConfig>("FlashJobConfig");
    qRegisterMetaType<FlashHistoryEntry>("FlashHistoryEntry");

    MainWindow win;
    QObject::connect(&singleInstance, &SingleInstanceGuard::secondInstanceActivated, &win, [&win]() {
        if (win.isMinimized()) {
            win.showNormal();
        }
        win.show();
        win.raise();
        win.activateWindow();
#ifdef Q_OS_WIN
        SetForegroundWindow(reinterpret_cast<HWND>(win.winId()));
#endif
    });

    win.show();
    return app.exec();
}
