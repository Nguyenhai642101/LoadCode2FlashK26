#include "FlashController.h"
#include "DriverHelper.h"
#include "FlashPackage.h"
#include "OpenOcdClient.h"
#include "SystemGuard.h"
#include "mailbox.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QThread>

FlashController::FlashController(QObject *parent)
    : QObject(parent)
{
}

QString FlashController::stepTitle(FlashStep step)
{
    switch (step) {
    case FlashStep::ConnectJtag:       return QStringLiteral("Connect JTAG");
    case FlashStep::EnterJtagMode:     return QStringLiteral("Force JTAG Boot Mode");
    case FlashStep::LoadAndRunFsbl:    return QStringLiteral("Load & Run FSBL");
    case FlashStep::LoadFlasherHelper: return QStringLiteral("Load QSPI Flasher & Probe Flash");
    case FlashStep::EraseQspi:         return QStringLiteral("Erase QSPI Flash (Offset 0x200000)");
    case FlashStep::ProgramBootBin:    return QStringLiteral("Program BOOT.bin to QSPI");
    case FlashStep::VerifyCrc32:       return QStringLiteral("Verify Flash CRC32");
    case FlashStep::ResetToQspi:       return QStringLiteral("Restore QSPI32 Mode & Reset");
    }
    return QStringLiteral("Unknown Step");
}

QString FlashController::describeFlasherError(uint32_t errorCode)
{
    switch (errorCode) {
    case K26_ERR_NONE:             return QStringLiteral("No error");
    case K26_ERR_UNKNOWN_CMD:      return QStringLiteral("Unknown mailbox command");
    case K26_ERR_BAD_JEDEC:        return QStringLiteral("Unable to detect QSPI flash (bad JEDEC ID: check FSBL MIO/QSPI init)");
    case K26_ERR_OUT_OF_RANGE:     return QStringLiteral("Address/length out of QSPI flash bounds");
    case K26_ERR_UNALIGNED_ERASE:  return QStringLiteral("Erase offset is not 64 KB aligned");
    case K26_ERR_RAM_CRC_MISMATCH: return QStringLiteral("JTAG RAM chunk CRC32 mismatch (signal integrity error — try lowering JTAG clock)");
    case K26_ERR_ERASE_TIMEOUT:    return QStringLiteral("QSPI sector erase timed out");
    case K26_ERR_ERASE_FSR_FAIL:   return QStringLiteral("QSPI erase failed (Micron Flag Status Register error / write-protected)");
    case K26_ERR_PROG_TIMEOUT:     return QStringLiteral("QSPI page program timed out");
    case K26_ERR_PROG_FSR_FAIL:    return QStringLiteral("QSPI program failed (Micron Flag Status Register error / write-protected)");
    case K26_ERR_GQSPI_TIMEOUT:    return QStringLiteral("ZynqMP GQSPI hardware FIFO timed out");
    case K26_ERR_NOT_INITIALIZED:  return QStringLiteral("QSPI flasher not initialized");
    case K26_ERR_BP_UNLOCK_FAIL:   return QStringLiteral("Failed to unlock QSPI Block Protection bits (flash may be hardware WP# protected)");
    default:                       return QStringLiteral("Flasher error code 0x%1").arg(errorCode, 8, 16, QLatin1Char('0'));
    }
}

QString FlashController::describeJedecId(uint32_t jedecId, uint32_t sizeBytes)
{
    const uint8_t mfg = static_cast<uint8_t>((jedecId >> 16) & 0xFFU);
    QString vendor;
    switch (mfg) {
    case 0x20: vendor = QStringLiteral("Micron (MT25QU/MT25QL)"); break;
    case 0xC2: vendor = QStringLiteral("Macronix"); break;
    case 0xEF: vendor = QStringLiteral("Winbond"); break;
    case 0x01: vendor = QStringLiteral("Infineon/Spansion"); break;
    case 0x9D: vendor = QStringLiteral("ISSI"); break;
    case 0xC8: vendor = QStringLiteral("GigaDevice"); break;
    default:   vendor = QStringLiteral("Unknown Vendor"); break;
    }
    const QString jedecHex = QString::number(jedecId, 16).rightJustified(6, QLatin1Char('0')).toUpper();
    return QStringLiteral("%1 | JEDEC 0x%2 | %3 MB")
        .arg(vendor, jedecHex)
        .arg(sizeBytes / (1024U * 1024U));
}

QString FlashController::describeBootModePor(uint32_t bootPorReg)
{
    const uint32_t mode = bootPorReg & 0xFU;
    switch (mode) {
    case 0x0U: return QStringLiteral("JTAG (0x0)");
    case 0x1U: return QStringLiteral("QSPI24 (0x1)");
    case 0x2U: return QStringLiteral("QSPI32 (0x2)");
    case 0x3U: return QStringLiteral("SD0 (0x3)");
    case 0x5U: return QStringLiteral("SD1 (0x5)");
    case 0x6U: return QStringLiteral("eMMC (0x6)");
    case 0x7U: return QStringLiteral("USB (0x7)");
    case 0xEU: return QStringLiteral("SD1-LS (0xE)");
    default:   return QStringLiteral("Mode 0x%1").arg(QString::number(mode, 16).toUpper());
    }
}

QString FlashController::formatFriendlyErrorHint(const QString &rawError)
{
    const QString lower = rawError.toLower();
    if (lower.contains(QLatin1String("aborted by user"))) {
        return QStringLiteral("Operation was cancelled by the operator.");
    }
    if (lower.contains(QLatin1String("winusb")) || lower.contains(QLatin1String("driver is not installed"))) {
        return QStringLiteral("Hint: Click 'Install JTAG Driver' -> '1-Click Install JTAG Driver (Interface 0)' (one-time setup per PC).");
    }
    if (lower.contains(QLatin1String("not detected")) || lower.contains(QLatin1String("no device found")) ||
        lower.contains(QLatin1String("unable to open ftdi")) || lower.contains(QLatin1String("libusb_open")) ||
        lower.contains(QLatin1String("not responding")) || lower.contains(QLatin1String("all zeroes")) ||
        lower.contains(QLatin1String("all ones"))) {
        return QStringLiteral("Hint: Check that board power is ON, the USB cable is firmly connected (try another USB port), and the JTAG driver is installed.");
    }
    if (lower.contains(QLatin1String("bad jedec")) || lower.contains(QLatin1String("0 bytes capacity"))) {
        return QStringLiteral("Hint: Cannot talk to the QSPI Flash chip. Verify board power is stable and the selected firmware matches K26 SOM.");
    }
    if (lower.contains(QLatin1String("waiting for fsbl")) || lower.contains(QLatin1String("0xffd80044"))) {
        return QStringLiteral("Hint: FSBL failed to initialize the K26 SOM. Power-cycle the board and verify the firmware package matches K26 SOM (Cortex-A53).");
    }
    if (lower.contains(QLatin1String("ram chunk crc32")) || lower.contains(QLatin1String("crc32 mismatch"))) {
        return QStringLiteral("Hint: Data corruption detected (USB/JTAG noise or flash mismatch). Use a shorter USB cable or lower JTAG clock in Tools -> Advanced Settings, then retry.");
    }
    if (lower.contains(QLatin1String("block protection")) || lower.contains(QLatin1String("write-protected")) ||
        lower.contains(QLatin1String("wp#"))) {
        return QStringLiteral("Hint: QSPI Flash is write-protected. Check if the hardware WP# jumper on the carrier board is set.");
    }
    if (lower.contains(QLatin1String(".flash")) || lower.contains(QLatin1String("different password"))) {
        return QStringLiteral("Hint: This file is not a valid K26 .flash package. Please select a valid .flash firmware file.");
    }
    if (lower.contains(QLatin1String("timed out"))) {
        return QStringLiteral("Hint: Board stopped responding. Power-cycle the K26 carrier board, reconnect USB, and try again.");
    }
    return QString();
}

void FlashController::requestAbort()
{
    m_abort.store(true);
}

bool FlashController::checkAborted(QString *outErr) const
{
    if (m_abort.load()) {
        if (outErr) *outErr = QStringLiteral("Operation aborted by user.");
        return true;
    }
    return false;
}

bool FlashController::connectOpenOcdForJob(OpenOcdClient &ocd, const FlashJobConfig &job, QString *outErr)
{
    if (job.useExternalTclEndpoint) {
        return ocd.connectToExisting(job.externalTclHost, job.externalTclPort, 5000, outErr);
    }

    const QString ocdExe = AppPaths::openOcdExecutable();
    const QString scriptsDir = AppPaths::openOcdScriptsDir();
    const QString shareScriptsDir = AppPaths::bundledOpenOcdShareScriptsDir();

    uint16_t detectedPid = 0U;
    if (job.ftdi.preset == FtdiPreset::Auto) {
        const DriverProbeResult probe = DriverHelper::probeFtdiJtagDriver(0U);
        detectedPid = probe.pid;
        if (probe.state == JtagDriverState::NeedsWinUsbDriver) {
            if (outErr) {
                *outErr = QStringLiteral("JTAG IC driver is not installed (WinUSB required for Interface 0). Click 'Install JTAG Driver'.");
            }
            return false;
        }
        if (probe.state == JtagDriverState::BoardNotDetected) {
            if (outErr) {
                *outErr = QStringLiteral("JTAG port not detected. Connect the K26 board USB cable or install the JTAG IC driver.");
            }
            return false;
        }
    }

    const QString ifaceCfg = job.ftdi.resolveInterfaceCfgPath(scriptsDir, detectedPid);
    const QString targetCfg = QDir(scriptsDir).filePath(QStringLiteral("target_k26_zynqmp.cfg"));
    const QString procsTcl = QDir(scriptsDir).filePath(QStringLiteral("k26_procs.tcl"));

    if (!QFileInfo::exists(ocdExe)) {
        if (outErr) *outErr = QStringLiteral("Bundled OpenOCD not found: %1").arg(ocdExe);
        return false;
    }
    if (!QFileInfo::exists(ifaceCfg)) {
        if (outErr) *outErr = QStringLiteral("Interface config not found: %1").arg(ifaceCfg);
        return false;
    }

    QStringList searchDirs{scriptsDir};
    if (QFileInfo::exists(shareScriptsDir)) {
        searchDirs << shareScriptsDir;
    }

    QString err;
    if (!ocd.startAndConnect(ocdExe, searchDirs, ifaceCfg, targetCfg, procsTcl,
                             job.ftdi.adapterSpeedKhz, 0, 10000, &err)) {
        if (job.ftdi.adapterSpeedKhz > 2000 && !checkAborted(&err)) {
            emit logMessage(QStringLiteral("[WARN] JTAG connect failed at %1 kHz (%2). Retrying at 2000 kHz...")
                                .arg(job.ftdi.adapterSpeedKhz).arg(err), true);
            if (!ocd.startAndConnect(ocdExe, searchDirs, ifaceCfg, targetCfg, procsTcl,
                                     2000, 0, 10000, &err)) {
                if (outErr) *outErr = err;
                return false;
            }
        } else {
            if (outErr) *outErr = err;
            return false;
        }
    }
    return true;
}

bool FlashController::extractEmbeddedFlasher(const QString &overridePath,
                                             QString *outTempPath, QString *outErr)
{
    if (!overridePath.isEmpty()) {
        if (!QFileInfo::exists(overridePath)) {
            if (outErr) *outErr = QStringLiteral("Flasher ELF override not found: %1").arg(overridePath);
            return false;
        }
        *outTempPath = overridePath;
        return true;
    }

    QFile resFile(QStringLiteral(":/firmware/k26_qspi_flasher.elf"));
    if (!resFile.open(QIODevice::ReadOnly)) {
        if (outErr) *outErr = QStringLiteral("Embedded k26_qspi_flasher.elf resource is missing.");
        return false;
    }
    QFile outFile(*outTempPath);
    if (!outFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (outErr) *outErr = QStringLiteral("Cannot write temporary flasher ELF: %1").arg(outFile.errorString());
        return false;
    }
    outFile.write(resFile.readAll());
    outFile.close();
    return true;
}

bool FlashController::runMailboxCommand(OpenOcdClient &ocd, uint32_t cmd,
                                        uint32_t offset, uint32_t length,
                                        uint32_t bufAddr, uint32_t expectedCrc,
                                        int basePercent, int spanPercent,
                                        const QString &phaseLabel,
                                        int pollIntervalMs, int timeoutMs,
                                        uint32_t *outResultCrc, QString *outErr,
                                        uint32_t *outErrorCode)
{
    if (outErrorCode) {
        *outErrorCode = K26_ERR_NONE;
    }

    if (!ocd.writeU32(K26_MAILBOX_ADDR + K26_MB_OFF_FLASH_OFFSET, offset, outErr) ||
        !ocd.writeU32(K26_MAILBOX_ADDR + K26_MB_OFF_LENGTH, length, outErr) ||
        !ocd.writeU32(K26_MAILBOX_ADDR + K26_MB_OFF_BUF_ADDR, bufAddr, outErr) ||
        !ocd.writeU32(K26_MAILBOX_ADDR + K26_MB_OFF_EXPECTED_CRC32, expectedCrc, outErr) ||
        !ocd.writeU32(K26_MAILBOX_ADDR + K26_MB_OFF_PROGRESS_BYTES, 0U, outErr) ||
        !ocd.writeU32(K26_MAILBOX_ADDR + K26_MB_OFF_COMMAND, cmd, outErr) ||
        !ocd.writeU32(K26_MAILBOX_ADDR + K26_MB_OFF_DOORBELL, 1U, outErr)) {
        return false;
    }

    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        if (checkAborted(outErr)) {
            return false;
        }

        uint32_t doorbell = 1U;
        if (!ocd.readU32(K26_MAILBOX_ADDR + K26_MB_OFF_DOORBELL, &doorbell, outErr)) {
            return false;
        }

        uint32_t prog = 0U;
        if (length > 0U && spanPercent > 0) {
            if (ocd.readU32(K26_MAILBOX_ADDR + K26_MB_OFF_PROGRESS_BYTES, &prog, nullptr)) {
                const double frac = qBound(0.0, static_cast<double>(prog) / static_cast<double>(length), 1.0);
                const int pct = basePercent + static_cast<int>(frac * spanPercent);
                const double sec = qMax(0.1, timer.elapsed() / 1000.0);
                const double kbps = (prog / 1024.0) / sec;
                const int eta = (kbps > 1.0 && prog < length)
                                    ? static_cast<int>(((length - prog) / 1024.0) / kbps)
                                    : -1;
                emit progressUpdated(pct, phaseLabel, kbps, eta);
            }
        }

        if (doorbell == 0U) {
            uint32_t st = K26_ST_ERROR;
            uint32_t errCode = 0U;
            if (!ocd.readU32(K26_MAILBOX_ADDR + K26_MB_OFF_STATUS, &st, outErr) ||
                !ocd.readU32(K26_MAILBOX_ADDR + K26_MB_OFF_ERROR_CODE, &errCode, outErr)) {
                return false;
            }
            if (outResultCrc) {
                ocd.readU32(K26_MAILBOX_ADDR + K26_MB_OFF_RESULT_CRC32, outResultCrc, nullptr);
            }
            if (st != K26_ST_OK) {
                if (outErrorCode) {
                    *outErrorCode = errCode;
                }
                if (outErr) {
                    *outErr = describeFlasherError(errCode);
                }
                return false;
            }
            return true;
        }

        QThread::msleep(static_cast<unsigned long>(qMax(10, pollIntervalMs)));
    }

    if (outErr) {
        *outErr = QStringLiteral("Timed out waiting for QSPI flasher during: %1").arg(phaseLabel);
    }
    return false;
}

void FlashController::testJtagConnection(const FlashJobConfig &job)
{
    m_abort.store(false);
    emit logMessage(QStringLiteral("=== Hardware Diagnostic: Test JTAG Connection ==="), false);

    OpenOcdClient ocd;
    ocd.setAbortFlag(&m_abort);
    connect(&ocd, &OpenOcdClient::logLine, this, &FlashController::logMessage);

    QString err;
    if (!connectOpenOcdForJob(ocd, job, &err)) {
        const QString hint = formatFriendlyErrorHint(err);
        emit logMessage(QStringLiteral("[JTAG Test] FAIL: %1").arg(err), true);
        if (!hint.isEmpty()) emit logMessage(QStringLiteral("[HINT] %1").arg(hint), false);
        emit jtagTestFinished(false, QString(), hint.isEmpty() ? err : (err + QStringLiteral("\n\n") + hint));
        return;
    }

    QString resp;
    if (!ocd.execute(QStringLiteral("k26_probe_jtag"), &resp, 10000, &err)) {
        ocd.disconnectAndStop();
        const QString hint = formatFriendlyErrorHint(err);
        emit logMessage(QStringLiteral("[JTAG Test] FAIL: %1").arg(err), true);
        if (!hint.isEmpty()) emit logMessage(QStringLiteral("[HINT] %1").arg(hint), false);
        emit jtagTestFinished(false, QString(), hint.isEmpty() ? err : (err + QStringLiteral("\n\n") + hint));
        return;
    }

    ocd.disconnectAndStop();

    QRegularExpression idRe(QStringLiteral("idcode=(0x[0-9a-fA-F]+)"));
    QRegularExpression porRe(QStringLiteral("boot_por=(0x[0-9a-fA-F]+)"));
    const auto idMatch = idRe.match(resp);
    const auto porMatch = porRe.match(resp);

    QString idcodeHex = QStringLiteral("Unknown");
    if (idMatch.hasMatch()) {
        bool okId = false;
        const uint32_t rawId = idMatch.captured(1).toUInt(&okId, 16);
        idcodeHex = okId
            ? QStringLiteral("0x%1").arg(QString::number(rawId, 16).rightJustified(8, QLatin1Char('0')).toUpper())
            : idMatch.captured(1).toUpper();
    }

    QString bootModeText = QStringLiteral("Unknown");
    if (porMatch.hasMatch()) {
        bool okPor = false;
        const uint32_t porVal = porMatch.captured(1).toUInt(&okPor, 16);
        if (okPor) {
            bootModeText = describeBootModePor(porVal);
        }
    }

    const QString detail = QStringLiteral(
        "XCK26 / Zynq UltraScale+ MPSoC detected! IDCODE: %1 | Strap Boot Mode: %2")
        .arg(idcodeHex, bootModeText);
    emit logMessage(QStringLiteral("[JTAG Test] PASS: %1").arg(detail), false);
    emit jtagTestFinished(true, idcodeHex, detail);
}

void FlashController::startFlashing(const FlashJobConfig &job)
{
    m_abort.store(false);
    m_lastPackageTempDir.clear();

    /* Prevent Windows automatic sleep/standby for the entire duration of the QSPI operation.
     * RAII destructor restores ES_CONTINUOUS automatically on finish, failure, or abort. */
    SleepPreventGuard sleepGuard(true);
    if (sleepGuard.isActive()) {
        emit logMessage(QStringLiteral("[System] Windows sleep prevention active during QSPI operation."), false);
    }

    /* Scoped RAII package session: if flashing a .flash archive, decrypted temporary files
     * are ALWAYS zero-wiped and removed when this function exits (PASS, FAIL, or ABORT). */
    FlashPackageSession packageSession;

    QElapsedTimer totalTimer;
    totalTimer.start();

    for (int i = 0; i < kFlashStepCount; ++i) {
        emit stepUpdated(i, static_cast<int>(StepStatus::Pending), QString());
    }
    emit progressUpdated(0, QStringLiteral("Initializing..."), 0.0, -1);

    QString effectiveBootPath = job.bootBinPath;
    QString effectiveFsblPath = job.fsblElfPath;
    qint64 effectiveBootSize = job.bootBinSize;
    uint32_t effectiveBootCrc = job.bootBinCrc32;
    uint64_t effectiveFsblEntry = job.fsblEntryAddr;
    const QString displayName = !job.displayFirmwareName.isEmpty()
        ? job.displayFirmwareName
        : (!job.flashPackagePath.isEmpty() ? QFileInfo(job.flashPackagePath).fileName()
                                           : QFileInfo(job.bootBinPath).fileName());

    QString detectedJedecHex = QStringLiteral("N/A");
    auto emitFinalResult = [&](bool ok, const QString &summary) {
        /* Wipe temporary decrypted files BEFORE emitting completion signal */
        packageSession.closeAndWipe();

        FlashHistoryEntry rec;
        rec.timestamp = QDateTime::currentDateTime();
        rec.bootBinName = displayName;
        rec.bootBinSizeBytes = effectiveBootSize;
        rec.bootBinCrc32 = effectiveBootCrc;
        rec.jedecId = detectedJedecHex;
        rec.durationSec = totalTimer.elapsed() / 1000.0;
        rec.success = ok;
        rec.summary = summary;
        emit flashHistoryReady(rec);
        emit flashFinished(ok, summary);
    };

    /* If an encrypted .flash package was selected, securely decrypt into isolated temp dir */
    if (!job.flashPackagePath.isEmpty()) {
        QString pkgErr;
        bool invalidPkg = false;
        emit logMessage(QStringLiteral("[Package] Loading firmware package %1...").arg(displayName), false);
        if (!packageSession.open(job.flashPackagePath, job.flashPackagePasswordOverride, &pkgErr, &invalidPkg)) {
            m_lastPackageTempDir = packageSession.tempDirPath();
            emit logMessage(QStringLiteral("[ERROR] %1").arg(pkgErr), true);
            emitFinalResult(false, pkgErr);
            return;
        }
        m_lastPackageTempDir = packageSession.tempDirPath();
        effectiveBootPath = packageSession.bootBinPath();
        effectiveFsblPath = packageSession.fsblElfPath();

        const BootBinValidation bi = FirmwareValidator::validateBootBin(effectiveBootPath);
        const FsblValidation fi = FirmwareValidator::validateFsblElf(effectiveFsblPath);
        if (!fi.valid) {
            emitFinalResult(false, QStringLiteral("Invalid FSBL inside .flash package: %1").arg(fi.message));
            return;
        }
        effectiveFsblEntry = fi.entryAddress;
        if (job.mode != FlashOperationMode::EraseOnly) {
            if (!bi.valid) {
                emitFinalResult(false, QStringLiteral("Invalid BOOT.bin inside .flash package: %1").arg(bi.message));
                return;
            }
            effectiveBootSize = bi.fileSize;
            effectiveBootCrc = bi.crc32;
        }
    }

    if (job.mode != FlashOperationMode::EraseOnly) {
        if (effectiveBootSize <= 0 ||
            static_cast<uint64_t>(job.flashOffset) + static_cast<uint64_t>(effectiveBootSize) >
                static_cast<uint64_t>(FirmwareValidator::kMaxQspiSizeBytes)) {
            emitFinalResult(false, QStringLiteral("Invalid BOOT.bin size (%1 bytes) for offset 0x%2 (exceeds 64 MB QSPI).")
                                       .arg(effectiveBootSize)
                                       .arg(QString::number(job.flashOffset, 16).toUpper()));
            return;
        }
    }
    if (effectiveFsblPath.isEmpty() || !QFileInfo::exists(effectiveFsblPath)) {
        emitFinalResult(false, QStringLiteral("FSBL file is missing — required to initialize K26 QSPI controller."));
        return;
    }

    OpenOcdClient ocd;
    ocd.setAbortFlag(&m_abort);
    connect(&ocd, &OpenOcdClient::logLine, this, &FlashController::logMessage);

    QTemporaryDir tempDir;
    if (!tempDir.isValid()) {
        emitFinalResult(false, QStringLiteral("Unable to create temporary directory for staging chunks."));
        return;
    }

    int currentStep = 0;
    auto failAt = [&](FlashStep step, const QString &reason) {
        emit stepUpdated(static_cast<int>(step), static_cast<int>(StepStatus::Failed), reason);
        emit logMessage(QStringLiteral("[ERROR] %1: %2").arg(stepTitle(step), reason), true);
        const QString hint = formatFriendlyErrorHint(reason);
        if (!hint.isEmpty()) {
            emit logMessage(QStringLiteral("[HINT] %1").arg(hint), false);
        }
        ocd.disconnectAndStop();
        emitFinalResult(false, QStringLiteral("%1 — %2").arg(stepTitle(step), reason));
    };

    auto beginStep = [&](FlashStep step, int pct, const QString &detail) {
        currentStep = static_cast<int>(step);
        emit stepUpdated(currentStep, static_cast<int>(StepStatus::Running), detail);
        emit progressUpdated(pct, stepTitle(step), 0.0, -1);
        emit logMessage(QStringLiteral("=== Step %1/8: %2 ===").arg(currentStep + 1).arg(stepTitle(step)), false);
    };

    auto completeStep = [&](FlashStep step, const QString &detail) {
        emit stepUpdated(static_cast<int>(step), static_cast<int>(StepStatus::Done), detail);
    };

    auto skipStep = [&](FlashStep step, const QString &detail) {
        emit stepUpdated(static_cast<int>(step), static_cast<int>(StepStatus::Skipped), detail);
    };

    QString err;

    /* =====================================================================
     * STEP 1: Connect JTAG & Start OpenOCD
     * ===================================================================== */
    beginStep(FlashStep::ConnectJtag, 2, QStringLiteral("Connecting JTAG..."));
    if (!connectOpenOcdForJob(ocd, job, &err)) {
        failAt(FlashStep::ConnectJtag, err);
        return;
    }
    if (checkAborted(&err)) { failAt(FlashStep::ConnectJtag, err); return; }
    completeStep(FlashStep::ConnectJtag, QStringLiteral("Connected"));

    /* =====================================================================
     * STEP 2: Force JTAG Boot Mode (works on blank & QSPI32-strapped K26)
     * ===================================================================== */
    beginStep(FlashStep::EnterJtagMode, 8, QStringLiteral("Overriding BOOT_MODE_USER -> JTAG..."));
    QString resp;
    if (!ocd.execute(QStringLiteral("k26_force_jtag_boot"), &resp, 15000, &err)) {
        failAt(FlashStep::EnterJtagMode, err);
        return;
    }
    emit logMessage(QStringLiteral("[JTAG] Boot mode override response: %1").arg(resp), false);
    if (checkAborted(&err)) { failAt(FlashStep::EnterJtagMode, err); return; }
    completeStep(FlashStep::EnterJtagMode, QStringLiteral("JTAG Mode Active"));

    /* =====================================================================
     * STEP 3: Load & Run FSBL (PSU / DDR / GQSPI initialization)
     * ===================================================================== */
    beginStep(FlashStep::LoadAndRunFsbl, 14, QStringLiteral("Loading FSBL..."));
    const QString fsblUnix = QDir::fromNativeSeparators(effectiveFsblPath);
    const QString fsblCmd = QStringLiteral("k26_load_and_run_fsbl {%1} 0x%2")
                                .arg(fsblUnix)
                                .arg(effectiveFsblEntry, 8, 16, QLatin1Char('0'));
    if (!ocd.execute(fsblCmd, &resp, 20000, &err)) {
        failAt(FlashStep::LoadAndRunFsbl, err);
        return;
    }

    emit stepUpdated(static_cast<int>(FlashStep::LoadAndRunFsbl),
                     static_cast<int>(StepStatus::Running),
                     QStringLiteral("Waiting for FSBL..."));
    QElapsedTimer fsblTimer;
    fsblTimer.start();
    bool fsblDone = false;
    while (fsblTimer.elapsed() < job.fsblTimeoutMs) {
        if (checkAborted(&err)) { failAt(FlashStep::LoadAndRunFsbl, err); return; }
        QString pollResp;
        if (!ocd.execute(QStringLiteral("k26_poll_fsbl"), &pollResp, 5000, &err)) {
            failAt(FlashStep::LoadAndRunFsbl, err);
            return;
        }
        bool okParse = false;
        const uint32_t regVal = pollResp.toUInt(&okParse, 0);
        if (okParse && (regVal & 0x1U) != 0U) {
            emit logMessage(QStringLiteral("[FSBL] Completed (PMU_GLOBAL_GLOB_GEN_STORAGE5 = 0x%1) in %2 ms")
                                .arg(regVal, 8, 16, QLatin1Char('0')).arg(fsblTimer.elapsed()), false);
            fsblDone = true;
            break;
        }
        QThread::msleep(static_cast<unsigned long>(qMax(20, job.pollIntervalMs)));
    }
    if (!fsblDone) {
        failAt(FlashStep::LoadAndRunFsbl,
               QStringLiteral("Timed out (%1 ms) waiting for FSBL completion (0xFFD80044 bit 0 stayed 0). Check fsbl.elf matches K26 SOM.")
                   .arg(job.fsblTimeoutMs));
        return;
    }
    completeStep(FlashStep::LoadAndRunFsbl, QStringLiteral("PSU/DDR/QSPI Initialized"));

    /* =====================================================================
     * STEP 4: Load Embedded Bare-Metal QSPI Flasher & Probe QSPI NOR
     * ===================================================================== */
    beginStep(FlashStep::LoadFlasherHelper, 22, QStringLiteral("Loading QSPI flasher helper..."));
    QString flasherElfPath = tempDir.filePath(QStringLiteral("k26_qspi_flasher.elf"));
    if (!extractEmbeddedFlasher(job.flasherElfOverride, &flasherElfPath, &err)) {
        failAt(FlashStep::LoadFlasherHelper, err);
        return;
    }

    const QString flasherCmd = QStringLiteral("k26_load_and_run_flasher {%1} 0xfffc0000 0x%2")
                                   .arg(QDir::fromNativeSeparators(flasherElfPath))
                                   .arg(K26_MAILBOX_ADDR, 8, 16, QLatin1Char('0'));
    if (!ocd.execute(flasherCmd, &resp, 15000, &err)) {
        failAt(FlashStep::LoadFlasherHelper, err);
        return;
    }

    /* Wait for flasher magic "K26F" in OCM Mailbox */
    QElapsedTimer mbTimer;
    mbTimer.start();
    bool mbReady = false;
    while (mbTimer.elapsed() < 5000) {
        if (checkAborted(&err)) { failAt(FlashStep::LoadFlasherHelper, err); return; }
        uint32_t magic = 0U;
        if (ocd.readU32(K26_MAILBOX_ADDR + K26_MB_OFF_MAGIC, &magic, nullptr) && magic == K26_MAILBOX_MAGIC) {
            mbReady = true;
            break;
        }
        QThread::msleep(static_cast<unsigned long>(qMax(20, job.pollIntervalMs)));
    }
    if (!mbReady) {
        failAt(FlashStep::LoadFlasherHelper, QStringLiteral("QSPI flasher did not signal ready (Mailbox magic missing)."));
        return;
    }

    /* Issue CMD_INIT to probe JEDEC ID, unlock Block Protection, and verify DDR staging buffer */
    if (!runMailboxCommand(ocd, K26_CMD_INIT, 0, 0, 0, 0, 24, 2,
                           QStringLiteral("Probing QSPI Flash..."),
                           job.pollIntervalMs, 10000, nullptr, &err)) {
        failAt(FlashStep::LoadFlasherHelper, err);
        return;
    }

    uint32_t jedecId = 0U, flashSize = 0U, ddrOk = 0U;
    ocd.readU32(K26_MAILBOX_ADDR + K26_MB_OFF_JEDEC_ID, &jedecId, nullptr);
    ocd.readU32(K26_MAILBOX_ADDR + K26_MB_OFF_FLASH_SIZE, &flashSize, nullptr);
    ocd.readU32(K26_MAILBOX_ADDR + K26_MB_OFF_DDR_OK, &ddrOk, nullptr);
    detectedJedecHex = QStringLiteral("0x%1")
                           .arg(QString::number(jedecId, 16).rightJustified(6, QLatin1Char('0')).toUpper());

    const QString flashDesc = describeJedecId(jedecId, flashSize);
    emit logMessage(QStringLiteral("[Flash] Detected: %1 | Staging RAM: %2")
                        .arg(flashDesc, ddrOk ? QStringLiteral("DDR4 (512 KB chunks)") : QStringLiteral("OCM Fallback (64 KB chunks)")),
                    false);

    if (flashSize == 0U) {
        failAt(FlashStep::LoadFlasherHelper,
               QStringLiteral("Detected QSPI flash reported 0 bytes capacity (JEDEC %1).")
                   .arg(detectedJedecHex));
        return;
    }
    if (job.mode != FlashOperationMode::EraseOnly &&
        static_cast<uint64_t>(job.flashOffset) + static_cast<uint64_t>(effectiveBootSize) > flashSize) {
        failAt(FlashStep::LoadFlasherHelper,
               QStringLiteral("BOOT.bin (%1 bytes) does not fit in detected QSPI flash (%2 bytes).")
                   .arg(effectiveBootSize).arg(flashSize));
        return;
    }
    completeStep(FlashStep::LoadFlasherHelper, flashDesc);

    const uint32_t bootLen = static_cast<uint32_t>(effectiveBootSize);
    const QString sizeLabel = (bootLen >= 1024U)
                                  ? QStringLiteral("%1 KB").arg(static_cast<double>(bootLen) / 1024.0, 0, 'f', 1)
                                  : QStringLiteral("%1 bytes").arg(bootLen);

    /* =====================================================================
     * STEP 5: Erase QSPI Flash (FullFlash or EraseOnly; Skipped in VerifyOnly)
     * ===================================================================== */
    uint32_t erasedTotalBytes = 0U;
    if (job.mode == FlashOperationMode::VerifyOnly) {
        skipStep(FlashStep::EraseQspi, QStringLiteral("Skipped (Verify-Only mode)"));
    } else {
        uint32_t requestedErase = 0U;
        if (job.mode == FlashOperationMode::EraseOnly) {
            const uint32_t maxAvail = (job.flashOffset < flashSize) ? (flashSize - job.flashOffset) : 0U;
            requestedErase = (job.eraseLengthBytes == 0U || job.eraseLengthBytes > maxAvail)
                                 ? maxAvail
                                 : job.eraseLengthBytes;
        } else {
            requestedErase = bootLen;
        }
        const uint32_t eraseBytes = (requestedErase + K26_QSPI_SECTOR_SIZE - 1U) & ~(K26_QSPI_SECTOR_SIZE - 1U);
        const uint32_t clampedErase = qMin(eraseBytes, flashSize - job.flashOffset);
        erasedTotalBytes = clampedErase;

        const int eraseSpan = (job.mode == FlashOperationMode::EraseOnly) ? 70 : 20;
        beginStep(FlashStep::EraseQspi, 26,
                  QStringLiteral("Erasing %1 KB (%2 sectors)...").arg(clampedErase / 1024U).arg(clampedErase / K26_QSPI_SECTOR_SIZE));
        if (!runMailboxCommand(ocd, K26_CMD_ERASE, job.flashOffset, clampedErase, 0, 0,
                               26, eraseSpan, QStringLiteral("Erasing QSPI Flash..."),
                               job.pollIntervalMs, 300000, nullptr, &err)) {
            failAt(FlashStep::EraseQspi, err);
            return;
        }
        completeStep(FlashStep::EraseQspi, QStringLiteral("Erased %1 KB").arg(clampedErase / 1024U));
    }

    /* =====================================================================
     * STEP 6: Program BOOT.bin (FullFlash only; Skipped in VerifyOnly / EraseOnly)
     * ===================================================================== */
    if (job.mode != FlashOperationMode::FullFlash) {
        skipStep(FlashStep::ProgramBootBin,
                 job.mode == FlashOperationMode::VerifyOnly
                     ? QStringLiteral("Skipped (Verify-Only mode)")
                     : QStringLiteral("Skipped (Erase-Only mode)"));
    } else {
        beginStep(FlashStep::ProgramBootBin, 46, QStringLiteral("Programming BOOT.bin..."));
        QFile bootFile(effectiveBootPath);
        if (!bootFile.open(QIODevice::ReadOnly)) {
            failAt(FlashStep::ProgramBootBin, QStringLiteral("Unable to open BOOT.bin: %1").arg(bootFile.errorString()));
            return;
        }

        const uint32_t stagingAddr = ddrOk ? K26_DDR_STAGING_ADDR : K26_OCM_FALLBACK_ADDR;
        const uint32_t chunkSize   = ddrOk ? K26_DDR_CHUNK_SIZE   : K26_OCM_CHUNK_SIZE;
        const QString chunkFilePath = tempDir.filePath(QStringLiteral("chunk.bin"));
        const QString chunkUnixPath = QDir::fromNativeSeparators(chunkFilePath);

        QElapsedTimer progTimer;
        progTimer.start();
        uint32_t written = 0U;
        while (written < bootLen) {
            if (checkAborted(&err)) { failAt(FlashStep::ProgramBootBin, err); return; }

            const QByteArray chunkData = bootFile.read(chunkSize);
            if (chunkData.isEmpty()) {
                failAt(FlashStep::ProgramBootBin, QStringLiteral("Unexpected EOF reading BOOT.bin at offset %1.").arg(written));
                return;
            }
            const uint32_t thisLen = static_cast<uint32_t>(chunkData.size());
            const uint32_t chunkCrc = FirmwareValidator::computeCrc32(chunkData);

            {
                QFile cf(chunkFilePath);
                if (!cf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                    failAt(FlashStep::ProgramBootBin, QStringLiteral("Cannot write temp chunk: %1").arg(cf.errorString()));
                    return;
                }
                cf.write(chunkData);
                cf.close();
            }

            const QString loadCmd = QStringLiteral("k26_load_chunk {%1} 0x%2")
                                        .arg(chunkUnixPath)
                                        .arg(stagingAddr, 8, 16, QLatin1Char('0'));
            const int chunkBasePct = 46 + static_cast<int>((static_cast<double>(written) / bootLen) * 38.0);
            const int chunkSpanPct = qMax(1, static_cast<int>((static_cast<double>(thisLen) / bootLen) * 38.0));

            bool chunkProgrammed = false;
            for (int attempt = 0; attempt <= kMaxChunkCrcRetries; ++attempt) {
                if (checkAborted(&err)) { failAt(FlashStep::ProgramBootBin, err); return; }

                if (!ocd.execute(loadCmd, &resp, 60000, &err)) {
                    failAt(FlashStep::ProgramBootBin, err);
                    return;
                }

                uint32_t mbErrCode = K26_ERR_NONE;
                if (runMailboxCommand(ocd, K26_CMD_PROGRAM, job.flashOffset + written, thisLen,
                                      stagingAddr, chunkCrc,
                                      chunkBasePct, chunkSpanPct,
                                      QStringLiteral("Programming BOOT.bin (%1 / %2 KB)...")
                                          .arg((written + thisLen) / 1024U).arg(bootLen / 1024U),
                                      job.pollIntervalMs, 120000, nullptr, &err, &mbErrCode)) {
                    chunkProgrammed = true;
                    break;
                }

                if (mbErrCode == K26_ERR_RAM_CRC_MISMATCH && attempt < kMaxChunkCrcRetries) {
                    const QString offHex = QString::number(job.flashOffset + written, 16)
                                               .rightJustified(8, QLatin1Char('0')).toUpper();
                    emit logMessage(
                        QStringLiteral("[WARN] JTAG RAM CRC32 mismatch on chunk at 0x%1 — retrying chunk (%2/%3)...")
                            .arg(offHex)
                            .arg(attempt + 1)
                            .arg(kMaxChunkCrcRetries),
                        true);
                    continue;
                }

                failAt(FlashStep::ProgramBootBin, err);
                return;
            }
            if (!chunkProgrammed) {
                failAt(FlashStep::ProgramBootBin, err);
                return;
            }

            written += thisLen;
            const double sec = qMax(0.1, progTimer.elapsed() / 1000.0);
            const double kbps = (written / 1024.0) / sec;
            const int eta = (kbps > 1.0 && written < bootLen)
                                ? static_cast<int>(((bootLen - written) / 1024.0) / kbps)
                                : 0;
            const int pct = 46 + static_cast<int>((static_cast<double>(written) / bootLen) * 38.0);
            emit progressUpdated(pct, QStringLiteral("Programming BOOT.bin (%1 / %2 KB)")
                                          .arg(written / 1024U).arg(bootLen / 1024U),
                                 kbps, eta);
        }
        bootFile.close();
        completeStep(FlashStep::ProgramBootBin, QStringLiteral("Programmed %1").arg(sizeLabel));
    }

    /* =====================================================================
     * STEP 7: Full QSPI Readback CRC32 Verification (FullFlash & VerifyOnly)
     * ===================================================================== */
    QString verifiedCrcHex;
    if (job.mode == FlashOperationMode::EraseOnly) {
        skipStep(FlashStep::VerifyCrc32, QStringLiteral("Skipped (Erase-Only mode)"));
    } else {
        const int verifyBase = (job.mode == FlashOperationMode::VerifyOnly) ? 30 : 84;
        const int verifySpan = (job.mode == FlashOperationMode::VerifyOnly) ? 66 : 12;
        beginStep(FlashStep::VerifyCrc32, verifyBase, QStringLiteral("Reading QSPI & verifying CRC32..."));
        uint32_t actualCrc = 0U;
        if (!runMailboxCommand(ocd, K26_CMD_VERIFY, job.flashOffset, bootLen, 0, 0,
                               verifyBase, verifySpan, QStringLiteral("Verifying QSPI CRC32..."),
                               job.pollIntervalMs, 120000, &actualCrc, &err)) {
            failAt(FlashStep::VerifyCrc32, err);
            return;
        }

        if (actualCrc != effectiveBootCrc) {
            failAt(FlashStep::VerifyCrc32,
                   QStringLiteral("CRC32 mismatch! Expected 0x%1, Flash readback 0x%2")
                       .arg(QString::number(effectiveBootCrc, 16).rightJustified(8, QLatin1Char('0')).toUpper(),
                            QString::number(actualCrc, 16).rightJustified(8, QLatin1Char('0')).toUpper()));
            return;
        }
        verifiedCrcHex = QString::number(actualCrc, 16).rightJustified(8, QLatin1Char('0')).toUpper();
        emit logMessage(QStringLiteral("[Verify] CRC32 MATCH: 0x%1").arg(verifiedCrcHex), false);
        completeStep(FlashStep::VerifyCrc32, QStringLiteral("CRC32 OK (0x%1)").arg(verifiedCrcHex));
    }

    /* =====================================================================
     * STEP 8: Restore QSPI32 Boot Mode (0x2100) & Soft Reset Board
     * ===================================================================== */
    beginStep(FlashStep::ResetToQspi, 96, QStringLiteral("Restoring QSPI32 boot mode..."));
    if (!ocd.execute(QStringLiteral("k26_restore_qspi_boot"), &resp, 10000, &err)) {
        failAt(FlashStep::ResetToQspi, err);
        return;
    }
    ocd.disconnectAndStop();
    completeStep(FlashStep::ResetToQspi, QStringLiteral("Booting from QSPI32"));

    const double totalSec = totalTimer.elapsed() / 1000.0;
    const QString offsetHex = QStringLiteral("0x%1").arg(QString::number(job.flashOffset, 16).toUpper());
    if (job.mode == FlashOperationMode::VerifyOnly) {
        emit progressUpdated(100, QStringLiteral("Flash CRC32 verification passed!"), 0.0, 0);
        emitFinalResult(true,
                        QStringLiteral("VERIFY-ONLY PASS — QSPI (%1, %2) matches CRC32 0x%3 in %4 s.")
                            .arg(offsetHex, sizeLabel, verifiedCrcHex)
                            .arg(totalSec, 0, 'f', 1));
    } else if (job.mode == FlashOperationMode::EraseOnly) {
        const QString erasedLabel = (erasedTotalBytes >= 1024U * 1024U)
            ? QStringLiteral("%1 MB").arg(static_cast<double>(erasedTotalBytes) / (1024.0 * 1024.0), 0, 'f', 1)
            : QStringLiteral("%1 KB").arg(erasedTotalBytes / 1024U);
        emit progressUpdated(100, QStringLiteral("QSPI erase completed!"), 0.0, 0);
        emitFinalResult(true,
                        QStringLiteral("ERASE-ONLY PASS — Erased %1 at K26 QSPI offset %2 to 0xFF in %3 s.")
                            .arg(erasedLabel, offsetHex)
                            .arg(totalSec, 0, 'f', 1));
    } else {
        emit progressUpdated(100, QStringLiteral("Flashing completed successfully!"), 0.0, 0);
        emitFinalResult(true,
                        QStringLiteral("SUCCESS — Flashed %1 to K26 QSPI (%2), CRC32 verified in %3 s.")
                            .arg(sizeLabel, offsetHex)
                            .arg(totalSec, 0, 'f', 1));
    }
}
