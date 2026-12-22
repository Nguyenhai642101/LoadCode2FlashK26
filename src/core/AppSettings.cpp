#include "AppSettings.h"

#include <QDir>
#include <QSettings>
#include <QStandardPaths>

namespace {
QSettings makeSettings()
{
    const QString cfgDir = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    QDir().mkpath(cfgDir);
    return QSettings(cfgDir + QStringLiteral("/settings.ini"), QSettings::IniFormat);
}
} // namespace

AppConfig AppSettings::load()
{
    QSettings s = makeSettings();
    AppConfig cfg;
    cfg.flashPackagePath = s.value(QStringLiteral("firmware/flashPackagePath")).toString();

    const int presetInt = s.value(QStringLiteral("jtag/ftdiPreset"), static_cast<int>(FtdiPreset::Auto)).toInt();
    if (presetInt >= 0 && presetInt <= 3) {
        cfg.ftdi.preset = static_cast<FtdiPreset>(presetInt);
    } else {
        cfg.ftdi.preset = FtdiPreset::Auto;
    }
    cfg.ftdi.customCfgPath = s.value(QStringLiteral("jtag/customCfgPath")).toString();
    cfg.ftdi.adapterSpeedKhz = s.value(QStringLiteral("jtag/adapterSpeedKhz"), 10000).toInt();
    if (cfg.ftdi.adapterSpeedKhz < 100 || cfg.ftdi.adapterSpeedKhz > 30000) {
        cfg.ftdi.adapterSpeedKhz = 10000;
    }

    cfg.uartPortName = s.value(QStringLiteral("uart/portName")).toString();
    cfg.uartBaudRate = s.value(QStringLiteral("uart/baudRate"), 115200).toInt();
    if (cfg.uartBaudRate <= 0) {
        cfg.uartBaudRate = 115200;
    }
    cfg.autoOpenUartAfterFlash = s.value(QStringLiteral("uart/autoOpenAfterFlash"), true).toBool();
    return cfg;
}

void AppSettings::save(const AppConfig &cfg)
{
    QSettings s = makeSettings();
    s.setValue(QStringLiteral("firmware/flashPackagePath"), cfg.flashPackagePath);

    s.setValue(QStringLiteral("jtag/ftdiPreset"), static_cast<int>(cfg.ftdi.preset));
    s.setValue(QStringLiteral("jtag/customCfgPath"), cfg.ftdi.customCfgPath);
    s.setValue(QStringLiteral("jtag/adapterSpeedKhz"), cfg.ftdi.adapterSpeedKhz);

    s.setValue(QStringLiteral("uart/portName"), cfg.uartPortName);
    s.setValue(QStringLiteral("uart/baudRate"), cfg.uartBaudRate);
    s.setValue(QStringLiteral("uart/autoOpenAfterFlash"), cfg.autoOpenUartAfterFlash);
    s.sync();
}
