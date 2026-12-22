#pragma once

#include <QString>
#include <QStringList>
#include <cstdint>

enum class JtagDriverState {
    ReadyWinUsb,
    NeedsWinUsbDriver,
    BoardNotDetected,
    UnsupportedPlatform
};

struct DriverProbeResult {
    JtagDriverState state = JtagDriverState::BoardNotDetected;
    uint16_t vid = 0;
    uint16_t pid = 0;
    QString deviceDescription;
    QString instanceId;
    QString currentService;
    QString summaryText;
};

class DriverHelper {
public:
    static DriverProbeResult probeFtdiJtagDriver(uint16_t preferredPid = 0);
    static uint16_t normalizeSupportedFtdiPid(uint16_t detectedPid);
    static QStringList buildWdiSimpleArgs(uint16_t pid,
                                          const QString &destDir,
                                          const QString &deviceName = QString());
    static bool installWinUsbInterface0Elevated(uint16_t pid, QString *outMessage = nullptr);
    static bool ensureZadigConfig(const QString &zadigExePath, QString *outError = nullptr);
    static bool launchZadigElevated(QString *outError = nullptr);
};
