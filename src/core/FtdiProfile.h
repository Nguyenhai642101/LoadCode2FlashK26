#pragma once

#include <QString>
#include <cstdint>

enum class FtdiPreset {
    Auto = 0,
    Kv260Ft4232h = 1,
    GenericFt2232h = 2,
    CustomCfg = 3
};

struct FtdiProfileConfig {
    FtdiPreset preset = FtdiPreset::Auto;
    QString customCfgPath;
    int adapterSpeedKhz = 10000;

    QString displayName() const;
    QString resolveInterfaceCfgPath(const QString &scriptsDir, uint16_t detectedPid = 0) const;
    uint16_t expectedVid() const;
    uint16_t expectedPid() const;
};

class AppPaths {
public:
    static QString openOcdExecutable();
    static QString openOcdScriptsDir();
    static QString bundledOpenOcdShareScriptsDir();
    static QString wdiSimpleExecutable();
    static QString zadigExecutable();
    static QString userGuidePath();
};
