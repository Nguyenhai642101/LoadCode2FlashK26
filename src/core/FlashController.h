#pragma once

#include "FtdiProfile.h"
#include "FirmwareValidator.h"
#include "FlashHistoryLogger.h"
#include "FlashPackage.h"

#include <QByteArray>
#include <QObject>
#include <QString>
#include <atomic>
#include <cstdint>

enum class FlashStep {
    ConnectJtag = 0,
    EnterJtagMode = 1,
    LoadAndRunFsbl = 2,
    LoadFlasherHelper = 3,
    EraseQspi = 4,
    ProgramBootBin = 5,
    VerifyCrc32 = 6,
    ResetToQspi = 7
};

constexpr int kFlashStepCount = 8;

enum class StepStatus {
    Pending,
    Running,
    Done,
    Failed,
    Skipped
};

enum class FlashOperationMode {
    FullFlash = 0,
    VerifyOnly = 1,
    EraseOnly = 2
};

enum class DetectedBootMode {
    Unknown = 0,
    Qspi = 1,
    Emmc = 2,
    Unsupported = 3
};

struct FlashJobConfig {
    FlashOperationMode mode = FlashOperationMode::FullFlash;
    FlashTargetMedia packageTarget = FlashTargetMedia::Qspi;

    /* Either flashPackagePath (.flash encrypted archive) OR bootBinPath + fsblElfPath (test/internal) */
    QString flashPackagePath;
    QByteArray flashPackagePasswordOverride;
    QString displayFirmwareName;

    QString bootBinPath;
    QString fsblElfPath;
    uint32_t bootBinCrc32 = 0;
    qint64 bootBinSize = 0;
    uint64_t fsblEntryAddr = 0xFFFC0000ULL;

    FtdiProfileConfig ftdi;
    uint32_t flashOffset = 0x00200000U; /* QSPI default 0x200000 (KV260 Image A / K26 QSPI offset) */
    uint32_t eraseLengthBytes = 0U;     /* QSPI EraseOnly: 0 = erase from flashOffset to end of flash */
    uint32_t eraseLengthSectors = 0U;   /* eMMC EraseOnly: 0 = full User Data Area, else 512B sectors */
    bool enforceBootModeMatch = true;   /* Verify hardware BOOT_MODE_POR matches packageTarget at Step 1 */

    /* Optional overrides for testing against a mock OpenOCD Tcl server */
    bool useExternalTclEndpoint = false;
    QString externalTclHost = QStringLiteral("127.0.0.1");
    quint16 externalTclPort = 6666;
    QString flasherElfOverride;
    QString emmcFlasherElfOverride;
    int fsblTimeoutMs = 15000;
    int pollIntervalMs = 100;
};

class OpenOcdClient;

class FlashController : public QObject {
    Q_OBJECT
public:
    explicit FlashController(QObject *parent = nullptr);
    ~FlashController() override = default;

    static constexpr int kMaxChunkCrcRetries = 2;
    static constexpr uint32_t kDefaultFlashOffset = 0x00200000U;

    static QString stepTitle(FlashStep step, FlashTargetMedia target = FlashTargetMedia::Qspi);
    static QString describeFlasherError(uint32_t errorCode);
    static QString describeEmmcFlasherError(uint32_t errorCode);
    static QString describeJedecId(uint32_t jedecId, uint32_t sizeBytes);
    static QString describeEmmcInfo(uint32_t cidInfo, uint32_t sectorCount, uint32_t extInfo);
    static DetectedBootMode parseBootModePor(uint32_t bootPorReg);
    static QString describeBootModePor(uint32_t bootPorReg);
    static bool isValidXilinxIdcode(uint32_t idcode);
    static bool isBoardPowerOffError(const QString &errorText);
    static QString formatFriendlyErrorHint(const QString &rawError);

    void requestAbort();
    bool isAbortRequested() const { return m_abort.load(); }

    /* Exposed strictly for automated security tests verifying temp dir wipe after completion */
    QString lastPackageTempDirForAudit() const { return m_lastPackageTempDir; }

public slots:
    void startFlashing(const FlashJobConfig &job);
    void testJtagConnection(const FlashJobConfig &job);
    void probeBootModeOnConnect(const FlashJobConfig &job);

signals:
    void stepUpdated(int stepIndex, int statusInt, const QString &detail);
    void progressUpdated(int percent, const QString &phaseText, double speedKBps, int etaSec);
    void logMessage(const QString &message, bool isError);
    void flashHistoryReady(const FlashHistoryEntry &entry);
    void flashFinished(bool success, const QString &summary);
    void jtagTestFinished(bool success, const QString &idcodeHex, const QString &detail);
    void connectProbeFinished(bool success, bool boardPowerOff, const QString &idcodeHex,
                              uint32_t bootPorReg, const QString &detail);
    void detectedBootModeUpdated(int detectedModeInt, uint32_t bootPorReg, const QString &idcodeHex);
    void boardPowerOffDetected(const QString &reason);

private:
    std::atomic<bool> m_abort{false};
    QString m_lastPackageTempDir;

    bool checkAborted(QString *outErr) const;
    bool connectOpenOcdForJob(OpenOcdClient &ocd, const FlashJobConfig &job, QString *outErr);
    bool probeJtagSilicon(OpenOcdClient &ocd, QString *outIdcodeHex, uint32_t *outBootPor,
                          bool *outBoardPowerOff, QString *outErr);
    bool extractEmbeddedFlasher(FlashTargetMedia target, const QString &overridePath,
                                QString *outTempPath, QString *outErr);
    bool runMailboxCommand(OpenOcdClient &ocd, bool isEmmc, uint32_t cmd,
                           uint32_t offsetOrLba, uint32_t length,
                           uint32_t bufAddr, uint32_t expectedCrc,
                           int basePercent, int spanPercent,
                           const QString &phaseLabel,
                           int pollIntervalMs, int timeoutMs,
                           uint32_t *outResultCrc, QString *outErr,
                           uint32_t *outErrorCode = nullptr);
    bool programEmmcBuffer(OpenOcdClient &ocd, const QByteArray &data,
                           uint32_t startLba, uint32_t stagingAddr, uint32_t chunkSize,
                           const QString &chunkFilePath, int pollIntervalMs,
                           int basePercent, int spanPercent, const QString &label,
                           QString *outErr);
};
