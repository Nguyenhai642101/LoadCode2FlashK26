#pragma once

#include "FtdiProfile.h"
#include <QString>

struct AppConfig {
    QString flashPackagePath;
    FtdiProfileConfig ftdi;
    QString uartPortName;
    int uartBaudRate = 115200;
    bool autoOpenUartAfterFlash = true;
};

class AppSettings {
public:
    static AppConfig load();
    static void save(const AppConfig &cfg);
};
