#include "FtdiProfile.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>

QString FtdiProfileConfig::displayName() const
{
    switch (preset) {
    case FtdiPreset::Auto:
        return QStringLiteral("Auto-detect (FT4232H / FT2232H)");
    case FtdiPreset::Kv260Ft4232h:
        return QStringLiteral("Kria KV260/KR260 Onboard FT4232H (0403:6011 Ch A)");
    case FtdiPreset::GenericFt2232h:
        return QStringLiteral("Generic Carrier FT2232H (0403:6010 Ch A)");
    case FtdiPreset::CustomCfg:
        return QStringLiteral("Custom OpenOCD Interface (.cfg)");
    }
    return QStringLiteral("Auto-detect");
}

QString FtdiProfileConfig::resolveInterfaceCfgPath(const QString &scriptsDir, uint16_t detectedPid) const
{
    switch (preset) {
    case FtdiPreset::Auto:
        if (detectedPid == 0x6010U) {
            return QDir(scriptsDir).filePath(QStringLiteral("interface_ft2232h.cfg"));
        }
        return QDir(scriptsDir).filePath(QStringLiteral("interface_kv260_ft4232h.cfg"));
    case FtdiPreset::Kv260Ft4232h:
        return QDir(scriptsDir).filePath(QStringLiteral("interface_kv260_ft4232h.cfg"));
    case FtdiPreset::GenericFt2232h:
        return QDir(scriptsDir).filePath(QStringLiteral("interface_ft2232h.cfg"));
    case FtdiPreset::CustomCfg:
        return customCfgPath;
    }
    return {};
}

uint16_t FtdiProfileConfig::expectedVid() const
{
    return 0x0403U;
}

uint16_t FtdiProfileConfig::expectedPid() const
{
    if (preset == FtdiPreset::GenericFt2232h) {
        return 0x6010U;
    }
    if (preset == FtdiPreset::Kv260Ft4232h) {
        return 0x6011U;
    }
    return 0U; /* Auto-detect any supported FTDI JTAG PID */
}

static QString findExistingPath(const QStringList &candidates)
{
    for (const QString &c : candidates) {
        if (QFileInfo::exists(c)) {
            return QDir::cleanPath(c);
        }
    }
    return candidates.isEmpty() ? QString() : QDir::cleanPath(candidates.first());
}

QString AppPaths::openOcdExecutable()
{
    const QString appDir = QCoreApplication::applicationDirPath();
    const QString direct = findExistingPath({
        appDir + QStringLiteral("/openocd/bin/openocd.exe"),
        appDir + QStringLiteral("/../openocd/bin/openocd.exe")
    });
    if (QFileInfo::exists(direct)) {
        return direct;
    }

    // Dev-tree fallback inside .tools/openocd/xpack-openocd-*/bin/openocd.exe
    const QStringList toolRoots = {
        appDir + QStringLiteral("/../.tools/openocd"),
        appDir + QStringLiteral("/../../.tools/openocd")
    };
    for (const QString &root : toolRoots) {
        QDir d(root);
        if (!d.exists()) {
            continue;
        }
        const QStringList subDirs = d.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
        for (const QString &sub : subDirs) {
            const QString candidate = d.filePath(sub + QStringLiteral("/bin/openocd.exe"));
            if (QFileInfo::exists(candidate)) {
                return QDir::cleanPath(candidate);
            }
        }
    }
    return direct;
}

QString AppPaths::openOcdScriptsDir()
{
    const QString appDir = QCoreApplication::applicationDirPath();
    return findExistingPath({
        appDir + QStringLiteral("/openocd/scripts"),
        appDir + QStringLiteral("/../openocd/scripts"),
        appDir + QStringLiteral("/../../openocd/scripts")
    });
}

QString AppPaths::bundledOpenOcdShareScriptsDir()
{
    const QString appDir = QCoreApplication::applicationDirPath();
    return findExistingPath({
        appDir + QStringLiteral("/openocd/share/openocd/scripts"),
        appDir + QStringLiteral("/openocd/openocd/scripts")
    });
}

QString AppPaths::wdiSimpleExecutable()
{
    const QString appDir = QCoreApplication::applicationDirPath();
    return findExistingPath({
        appDir + QStringLiteral("/tools/wdi-simple.exe"),
        appDir + QStringLiteral("/../tools/wdi-simple.exe"),
        appDir + QStringLiteral("/../.tools/wdi-simple/wdi-simple.exe"),
        appDir + QStringLiteral("/../../.tools/wdi-simple/wdi-simple.exe")
    });
}

QString AppPaths::zadigExecutable()
{
    const QString appDir = QCoreApplication::applicationDirPath();
    return findExistingPath({
        appDir + QStringLiteral("/tools/zadig.exe"),
        appDir + QStringLiteral("/../tools/zadig.exe"),
        appDir + QStringLiteral("/../.tools/zadig/zadig.exe"),
        appDir + QStringLiteral("/../../.tools/zadig/zadig.exe")
    });
}

QString AppPaths::userGuidePath()
{
    const QString appDir = QCoreApplication::applicationDirPath();
    return findExistingPath({
        appDir + QStringLiteral("/docs/USER_GUIDE.md"),
        appDir + QStringLiteral("/../docs/USER_GUIDE.md"),
        appDir + QStringLiteral("/../../docs/USER_GUIDE.md")
    });
}
