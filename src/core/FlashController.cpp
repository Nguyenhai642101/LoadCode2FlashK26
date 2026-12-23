#include "FlashController.h"
#include "DriverHelper.h"
#include "Fat32BootImageBuilder.h"
#include "FlashPackage.h"
#include "OpenOcdClient.h"
#include "SystemGuard.h"
#include "mailbox.h"
#include "mailbox_emmc.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QThread>

namespace {

QString formatHex32(uint32_t value)
{
    return QStringLiteral("0x%1").arg(QString::number(value, 16).rightJustified(8, QLatin1Char('0')).toUpper());
}

QString formatEmmcVendor(uint8_t mid)
{
    switch (mid) {
    case 0x11: return QStringLiteral("Toshiba/Kioxia");
    case 0x13: return QStringLiteral("Micron");
    case 0x15: return QStringLiteral("Samsung");
    case 0x45: return QStringLiteral("SanDisk/WD");
    case 0x70: return QStringLiteral("Kingston");
    case 0x90: return QStringLiteral("SK Hynix");
    case 0xFE: return QStringLiteral("Micron");
    default:   return QStringLiteral("eMMC (MID 0x%1)").arg(QString::number(mid, 16).rightJustified(2, QLatin1Char('0')).toUpper());
    }
}

QString sanitizeAsciiChar(uint8_t ch)
{
    return (ch >= 0x20U && ch <= 0x7EU) ? QString(QChar(static_cast<char>(ch))) : QString();
}

} // namespace

FlashController::FlashController(QObject *parent)
    : QObject(parent)
{
}

QString FlashController::stepTitle(FlashStep step, FlashTargetMedia target)
{
    const bool isEmmc = (target == FlashTargetMedia::Emmc);
    switch (step) {
    case FlashStep::ConnectJtag:       return QStringLiteral("Connect JTAG");
    case FlashStep::EnterJtagMode:     return QStringLiteral("Force JTAG Boot Mode");
    case FlashStep::LoadAndRunFsbl:    return QStringLiteral("Load & Run FSBL");
    case FlashStep::LoadFlasherHelper:
        return isEmmc ? QStringLiteral("Load eMMC Flasher & Probe eMMC")
                      : QStringLiteral("Load QSPI Flasher & Probe Flash");
    case FlashStep::EraseQspi:
        return isEmmc ? QStringLiteral("Prepare / Erase eMMC User Area")
                      : QStringLiteral("Erase QSPI Flash (Offset 0x200000)");
    case FlashStep::ProgramBootBin:
        return isEmmc ? QStringLiteral("Write MBR + FAT32 & BOOT.BIN to eMMC")
                      : QStringLiteral("Program BOOT.bin to QSPI");
    case FlashStep::VerifyCrc32:
        return isEmmc ? QStringLiteral("Verify eMMC FAT32 & BOOT.BIN CRC32")
                      : QStringLiteral("Verify Flash CRC32");
    case FlashStep::ResetToQspi:
        return isEmmc ? QStringLiteral("Restore eMMC18 Mode & Reset")
                      : QStringLiteral("Restore QSPI32 Mode & Reset");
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

QString FlashController::describeEmmcFlasherError(uint32_t errorCode)
{
    switch (errorCode) {
    case K26_EMMC_ERR_NONE:             return QStringLiteral("No error");
    case K26_EMMC_ERR_UNKNOWN_CMD:      return QStringLiteral("Unknown eMMC mailbox command");
    case K26_EMMC_ERR_NOT_INITIALIZED:  return QStringLiteral("eMMC flasher not initialized");
    case K26_EMMC_ERR_OUT_OF_RANGE:     return QStringLiteral("LBA/length out of eMMC User Data Area bounds");
    case K26_EMMC_ERR_RAM_CRC_MISMATCH: return QStringLiteral("JTAG RAM chunk CRC32 mismatch (signal integrity error — try lowering JTAG clock)");
    case K26_EMMC_ERR_SDHCI_RESET_TO:   return QStringLiteral("ZynqMP SD0 (SDHCI) software reset timed out — verify FSBL enables SD0 eMMC MIO 13..22");
    case K26_EMMC_ERR_SDHCI_CLK_TO:     return QStringLiteral("ZynqMP SD0 (SDHCI) internal clock did not stabilize");
    case K26_EMMC_ERR_CMD_TIMEOUT:      return QStringLiteral("eMMC command timed out — verify board has K26C/K26I SOM with onboard eMMC and SD0 FSBL");
    case K26_EMMC_ERR_CMD_CRC:          return QStringLiteral("eMMC command CRC error on SD0 bus");
    case K26_EMMC_ERR_DATA_TIMEOUT:     return QStringLiteral("eMMC data transfer timed out");
    case K26_EMMC_ERR_DATA_CRC:         return QStringLiteral("eMMC data CRC error on SD0 bus");
    case K26_EMMC_ERR_OCR_TIMEOUT:      return QStringLiteral("eMMC power-up OCR (CMD1) timed out");
    case K26_EMMC_ERR_EXT_CSD_FAIL:     return QStringLiteral("Failed to read eMMC EXT_CSD (CMD8) or reported 0 sectors");
    case K26_EMMC_ERR_PART_CFG_FAIL:    return QStringLiteral("Failed to set eMMC EXT_CSD[179] PARTITION_CONFIG to User Data Area (0x00)");
    case K26_EMMC_ERR_BUS_WIDTH_FAIL:   return QStringLiteral("Failed to configure eMMC data bus width");
    case K26_EMMC_ERR_WP_LOCKED:        return QStringLiteral("eMMC User Data Area is write-protected (CSD/USER_WP locked)");
    case K26_EMMC_ERR_CARD_STATUS:      return QStringLiteral("eMMC card status error (CMD13)");
    case K26_EMMC_ERR_ERASE_FAIL:       return QStringLiteral("eMMC erase command (CMD35/36/38) failed");
    default:                            return QStringLiteral("eMMC flasher error code 0x%1").arg(errorCode, 8, 16, QLatin1Char('0'));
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

QString FlashController::describeEmmcInfo(uint32_t cidInfo, uint32_t sectorCount, uint32_t extInfo)
{
    const uint8_t mid = static_cast<uint8_t>((cidInfo >> 24) & 0xFFU);
    const QString pnm = sanitizeAsciiChar(static_cast<uint8_t>((cidInfo >> 16) & 0xFFU)) +
                        sanitizeAsciiChar(static_cast<uint8_t>((cidInfo >> 8) & 0xFFU)) +
                        sanitizeAsciiChar(static_cast<uint8_t>(cidInfo & 0xFFU));
    const double sizeGB = (static_cast<double>(sectorCount) * 512.0) / 1000000000.0;
    const double sizeGiB = (static_cast<double>(sectorCount) * 512.0) / (1024.0 * 1024.0 * 1024.0);
    const uint8_t busWidth = static_cast<uint8_t>((extInfo >> 8) & 0xFFU);
    const uint8_t clkMhz = static_cast<uint8_t>(extInfo & 0xFFU);

    QString label = formatEmmcVendor(mid);
    if (!pnm.isEmpty()) {
        label += QStringLiteral(" %1").arg(pnm);
    }
    return QStringLiteral("%1 | %2 GB (%3 GiB, %4-bit %5 MHz)")
        .arg(label)
        .arg(sizeGB, 0, 'f', 1)
        .arg(sizeGiB, 0, 'f', 1)
        .arg(busWidth > 0U ? busWidth : 8U)
        .arg(clkMhz > 0U ? clkMhz : 25U);
}

DetectedBootMode FlashController::parseBootModePor(uint32_t bootPorReg)
{
    const uint32_t mode = bootPorReg & 0xFU;
    if (mode == 0x1U || mode == 0x2U) {
        return DetectedBootMode::Qspi;
    }
    if (mode == 0x6U) {
        return DetectedBootMode::Emmc;
    }
    return DetectedBootMode::Unsupported;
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

bool FlashController::isValidXilinxIdcode(uint32_t idcode)
{
    if (idcode == 0x00000000U || idcode == 0xFFFFFFFFU) {
        return false;
    }
    if ((idcode & 0x1U) != 1U) {
        return false;
    }
    return ((idcode >> 1) & 0x7FFU) == 0x049U;
}

bool FlashController::isBoardPowerOffError(const QString &errorText)
{
    const QString lower = errorText.toLower();
    return lower.contains(QLatin1String("k26_board_power_off")) ||
           lower.contains(QLatin1String("power_off_invalid_id")) ||
           lower.contains(QLatin1String("board power is off")) ||
           lower.contains(QLatin1String("all zeroes")) ||
           lower.contains(QLatin1String("all ones")) ||
           lower.contains(QLatin1String("error connecting dp")) ||
           lower.contains(QLatin1String("jtag scan chain interrogation failed"));
}

QString FlashController::formatFriendlyErrorHint(const QString &rawError)
{
    const QString lower = rawError.toLower();
    if (lower.contains(QLatin1String("aborted by user"))) {
        return QStringLiteral("Operation was cancelled by the operator.");
    }
    if (lower.contains(QLatin1String("boot mode mismatch")) || lower.contains(QLatin1String("target mismatch"))) {
        return QStringLiteral("Hint: Hardware Boot Mode does not match the selected .flash package target (QSPI vs eMMC). Select the matching .flash package for this board.");
    }
    if (isBoardPowerOffError(rawError)) {
        return QStringLiteral("Hint: USB JTAG cable is OK, but the K26 board is powered OFF (no 12V/rail power). Turn ON board power, wait 1 second, and click Connect again.");
    }
    if (lower.contains(QLatin1String("winusb")) || lower.contains(QLatin1String("driver is not installed"))) {
        return QStringLiteral("Hint: Click 'Install JTAG Driver' -> '1-Click Install JTAG Driver (Interface 0)' (one-time setup per PC).");
    }
    if (lower.contains(QLatin1String("not detected")) || lower.contains(QLatin1String("no device found")) ||
        lower.contains(QLatin1String("unable to open ftdi")) || lower.contains(QLatin1String("libusb_open")) ||
        lower.contains(QLatin1String("not responding"))) {
        return QStringLiteral("Hint: Check that board power is ON, the USB cable is firmly connected (try another USB port), and the JTAG driver is installed.");
    }
    if (lower.contains(QLatin1String("bad jedec")) || lower.contains(QLatin1String("0 bytes capacity"))) {
        return QStringLiteral("Hint: Cannot talk to the QSPI Flash chip. Verify board power is stable and the selected firmware matches K26 SOM.");
    }
    if (lower.contains(QLatin1String("emmc")) &&
        (lower.contains(QLatin1String("sd0")) || lower.contains(QLatin1String("cmd1")) ||
         lower.contains(QLatin1String("ext_csd")) || lower.contains(QLatin1String("command timed out")))) {
        return QStringLiteral("Hint: Cannot talk to K26 onboard eMMC (SD0). Verify this is a Production K26C/K26I SOM and the .flash package includes an SD0-enabled FSBL.");
    }
    if (lower.contains(QLatin1String("waiting for fsbl")) || lower.contains(QLatin1String("0xffd80044"))) {
        return QStringLiteral("Hint: FSBL failed to initialize the K26 SOM. Power-cycle the board and verify the firmware package matches K26 SOM (Cortex-A53).");
    }
    if (lower.contains(QLatin1String("ram chunk crc32")) || lower.contains(QLatin1String("crc32 mismatch"))) {
        return QStringLiteral("Hint: Data corruption detected (USB/JTAG noise or readback mismatch). Use a shorter USB cable or lower JTAG clock in Tools -> Advanced Settings, then retry.");
    }
    if (lower.contains(QLatin1String("block protection")) || lower.contains(QLatin1String("write-protected")) ||
        lower.contains(QLatin1String("wp#"))) {
        return QStringLiteral("Hint: Target flash/eMMC is write-protected. Check hardware WP# / write-protect settings on the board.");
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
        if (job.ftdi.adapterSpeedKhz > 2000 && !checkAborted(&err) && !isBoardPowerOffError(err)) {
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

bool FlashController::probeJtagSilicon(OpenOcdClient &ocd, QString *outIdcodeHex, uint32_t *outBootPor,
                                       bool *outBoardPowerOff, QString *outErr)
{
    if (outIdcodeHex) outIdcodeHex->clear();
    if (outBootPor) *outBootPor = 0U;
    if (outBoardPowerOff) *outBoardPowerOff = false;

    QString resp;
    QString err;
    if (!ocd.execute(QStringLiteral("k26_probe_jtag"), &resp, 10000, &err)) {
        if (isBoardPowerOffError(err)) {
            if (outBoardPowerOff) *outBoardPowerOff = true;
            if (outErr) {
                *outErr = QStringLiteral(
                    "K26_BOARD_POWER_OFF: USB JTAG adapter responded, but K26 SOM board power is OFF (no XCK26 silicon response). Turn ON 12V board power and click Connect again.");
            }
        } else {
            if (outErr) *outErr = err;
        }
        return false;
    }

    QRegularExpression idRe(QStringLiteral("idcode=(0x[0-9a-fA-F]+)"));
    QRegularExpression csuRe(QStringLiteral("csu_id=(0x[0-9a-fA-F]+)"));
    QRegularExpression porRe(QStringLiteral("boot_por=(0x[0-9a-fA-F]+)"));
    const auto idMatch = idRe.match(resp);
    const auto csuMatch = csuRe.match(resp);
    const auto porMatch = porRe.match(resp);

    bool okId = false;
    const uint32_t rawId = idMatch.hasMatch() ? idMatch.captured(1).toUInt(&okId, 16) : 0U;
    bool okCsu = false;
    const uint32_t rawCsu = csuMatch.hasMatch() ? csuMatch.captured(1).toUInt(&okCsu, 16) : rawId;
    if (!okId || !isValidXilinxIdcode(rawId) || (csuMatch.hasMatch() && (!okCsu || !isValidXilinxIdcode(rawCsu)))) {
        if (outBoardPowerOff) *outBoardPowerOff = true;
        if (outErr) {
            *outErr = QStringLiteral(
                "K26_BOARD_POWER_OFF: Invalid XCK26 silicon IDCODE (%1) — board power appears OFF. Turn ON 12V board power and click Connect again.")
                          .arg(formatHex32(rawId));
        }
        return false;
    }

    bool okPor = false;
    const uint32_t porVal = porMatch.hasMatch() ? porMatch.captured(1).toUInt(&okPor, 16) : 0U;
    if (!porMatch.hasMatch() || !okPor) {
        if (outBoardPowerOff) *outBoardPowerOff = true;
        if (outErr) {
            *outErr = QStringLiteral("K26_BOARD_POWER_OFF: Unable to read CRL_APB.BOOT_MODE_POR (0xFF5E0204).");
        }
        return false;
    }

    if (outIdcodeHex) *outIdcodeHex = formatHex32(rawId);
    if (outBootPor) *outBootPor = porVal;
    return true;
}

bool FlashController::extractEmbeddedFlasher(FlashTargetMedia target, const QString &overridePath,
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

    const QString resPath = (target == FlashTargetMedia::Emmc)
                                ? QStringLiteral(":/firmware/k26_emmc_flasher.elf")
                                : QStringLiteral(":/firmware/k26_qspi_flasher.elf");
    QFile resFile(resPath);
    if (!resFile.open(QIODevice::ReadOnly)) {
        if (outErr) *outErr = QStringLiteral("Embedded flasher resource is missing: %1").arg(resPath);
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

bool FlashController::runMailboxCommand(OpenOcdClient &ocd, bool isEmmc, uint32_t cmd,
                                        uint32_t offsetOrLba, uint32_t length,
                                        uint32_t bufAddr, uint32_t expectedCrc,
                                        int basePercent, int spanPercent,
                                        const QString &phaseLabel,
                                        int pollIntervalMs, int timeoutMs,
                                        uint32_t *outResultCrc, QString *outErr,
                                        uint32_t *outErrorCode)
{
    if (outErrorCode) {
        *outErrorCode = 0U;
    }

    if (!ocd.writeU32(K26_MAILBOX_ADDR + K26_MB_OFF_FLASH_OFFSET, offsetOrLba, outErr) ||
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
                    *outErr = isEmmc ? describeEmmcFlasherError(errCode) : describeFlasherError(errCode);
                }
                return false;
            }
            return true;
        }

        QThread::msleep(static_cast<unsigned long>(qMax(10, pollIntervalMs)));
    }

    if (outErr) {
        *outErr = QStringLiteral("Timed out waiting for %1 flasher during: %2")
                      .arg(isEmmc ? QStringLiteral("eMMC") : QStringLiteral("QSPI"), phaseLabel);
    }
    return false;
}

bool FlashController::programEmmcBuffer(OpenOcdClient &ocd, const QByteArray &data,
                                        uint32_t startLba, uint32_t stagingAddr, uint32_t chunkSize,
                                        const QString &chunkFilePath, int pollIntervalMs,
                                        int basePercent, int spanPercent, const QString &label,
                                        QString *outErr)
{
    const QString chunkUnixPath = QDir::fromNativeSeparators(chunkFilePath);
    const uint32_t totalLen = static_cast<uint32_t>(data.size());
    uint32_t written = 0U;

    while (written < totalLen) {
        if (checkAborted(outErr)) {
            return false;
        }
        const uint32_t thisLen = qMin(chunkSize, totalLen - written);
        const QByteArray slice = data.mid(static_cast<int>(written), static_cast<int>(thisLen));
        const uint32_t chunkCrc = FirmwareValidator::computeCrc32(slice);
        const uint32_t lba = startLba + (written / K26_EMMC_BLOCK_SIZE);

        {
            QFile cf(chunkFilePath);
            if (!cf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                if (outErr) *outErr = QStringLiteral("Cannot write temp chunk: %1").arg(cf.errorString());
                return false;
            }
            cf.write(slice);
            cf.close();
        }

        const QString loadCmd = QStringLiteral("k26_load_chunk {%1} 0x%2")
                                    .arg(chunkUnixPath)
                                    .arg(stagingAddr, 8, 16, QLatin1Char('0'));
        const int subBase = basePercent + static_cast<int>((static_cast<double>(written) / totalLen) * spanPercent);
        const int subSpan = qMax(1, static_cast<int>((static_cast<double>(thisLen) / totalLen) * spanPercent));

        bool programmed = false;
        for (int attempt = 0; attempt <= kMaxChunkCrcRetries; ++attempt) {
            if (checkAborted(outErr)) {
                return false;
            }
            QString resp;
            if (!ocd.execute(loadCmd, &resp, 60000, outErr)) {
                return false;
            }

            uint32_t mbErrCode = K26_EMMC_ERR_NONE;
            if (runMailboxCommand(ocd, true, K26_EMMC_CMD_PROGRAM, lba, thisLen,
                                  stagingAddr, chunkCrc, subBase, subSpan, label,
                                  pollIntervalMs, 120000, nullptr, outErr, &mbErrCode)) {
                programmed = true;
                break;
            }

            if (mbErrCode == K26_EMMC_ERR_RAM_CRC_MISMATCH && attempt < kMaxChunkCrcRetries) {
                emit logMessage(
                    QStringLiteral("[WARN] JTAG RAM CRC32 mismatch on eMMC chunk at LBA %1 — retrying chunk (%2/%3)...")
                        .arg(lba)
                        .arg(attempt + 1)
                        .arg(kMaxChunkCrcRetries),
                    true);
                continue;
            }
            return false;
        }
        if (!programmed) {
            return false;
        }
        written += thisLen;
    }
    return true;
}

void FlashController::probeBootModeOnConnect(const FlashJobConfig &job)
{
    m_abort.store(false);
    emit logMessage(QStringLiteral("[Connect] Probing K26 JTAG silicon & hardware Boot Mode..."), false);

    OpenOcdClient ocd;
    ocd.setAbortFlag(&m_abort);
    connect(&ocd, &OpenOcdClient::logLine, this, &FlashController::logMessage);

    QString err;
    if (!connectOpenOcdForJob(ocd, job, &err)) {
        const bool powerOff = isBoardPowerOffError(err);
        const QString hint = formatFriendlyErrorHint(err);
        emit logMessage(QStringLiteral("[Connect] Probe failed: %1").arg(err), true);
        if (!hint.isEmpty()) emit logMessage(QStringLiteral("[HINT] %1").arg(hint), false);
        emit connectProbeFinished(false, powerOff, QString(), 0U,
                                  hint.isEmpty() ? err : (err + QStringLiteral("\n") + hint));
        return;
    }

    QString idcodeHex;
    uint32_t bootPor = 0U;
    bool powerOff = false;
    const bool ok = probeJtagSilicon(ocd, &idcodeHex, &bootPor, &powerOff, &err);
    ocd.disconnectAndStop();

    if (!ok) {
        const QString hint = formatFriendlyErrorHint(err);
        emit logMessage(QStringLiteral("[Connect] %1").arg(err), true);
        if (!hint.isEmpty()) emit logMessage(QStringLiteral("[HINT] %1").arg(hint), false);
        emit connectProbeFinished(false, powerOff, QString(), 0U,
                                  hint.isEmpty() ? err : (err + QStringLiteral("\n") + hint));
        return;
    }

    const QString bootModeText = describeBootModePor(bootPor);
    const QString detail = QStringLiteral("XCK26 IDCODE %1 | Boot Mode: %2").arg(idcodeHex, bootModeText);
    emit logMessage(QStringLiteral("[Connect] OK — %1").arg(detail), false);
    emit connectProbeFinished(true, false, idcodeHex, bootPor, detail);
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
        if (isBoardPowerOffError(err)) {
            emit boardPowerOffDetected(err);
        }
        emit jtagTestFinished(false, QString(), hint.isEmpty() ? err : (err + QStringLiteral("\n\n") + hint));
        return;
    }

    QString idcodeHex;
    uint32_t bootPor = 0U;
    bool powerOff = false;
    const bool ok = probeJtagSilicon(ocd, &idcodeHex, &bootPor, &powerOff, &err);
    ocd.disconnectAndStop();

    if (!ok) {
        const QString hint = formatFriendlyErrorHint(err);
        emit logMessage(QStringLiteral("[JTAG Test] FAIL: %1").arg(err), true);
        if (!hint.isEmpty()) emit logMessage(QStringLiteral("[HINT] %1").arg(hint), false);
        if (powerOff) {
            emit boardPowerOffDetected(err);
        }
        emit jtagTestFinished(false, QString(), hint.isEmpty() ? err : (err + QStringLiteral("\n\n") + hint));
        return;
    }

    const DetectedBootMode hwMode = parseBootModePor(bootPor);
    emit detectedBootModeUpdated(static_cast<int>(hwMode), bootPor, idcodeHex);

    const QString bootModeText = describeBootModePor(bootPor);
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

    SleepPreventGuard sleepGuard(true);
    if (sleepGuard.isActive()) {
        emit logMessage(QStringLiteral("[System] Windows sleep prevention active during flash operation."), false);
    }

    FlashPackageSession packageSession;

    QElapsedTimer totalTimer;
    totalTimer.start();

    for (int i = 0; i < kFlashStepCount; ++i) {
        emit stepUpdated(i, static_cast<int>(StepStatus::Pending), QString());
    }
    emit progressUpdated(0, QStringLiteral("Initializing..."), 0.0, -1);

    FlashTargetMedia effectiveTarget = job.packageTarget;
    QString effectiveBootPath = job.bootBinPath;
    QString effectiveFsblPath = job.fsblElfPath;
    qint64 effectiveBootSize = job.bootBinSize;
    uint32_t effectiveBootCrc = job.bootBinCrc32;
    uint64_t effectiveFsblEntry = job.fsblEntryAddr;
    const QString displayName = !job.displayFirmwareName.isEmpty()
        ? job.displayFirmwareName
        : (!job.flashPackagePath.isEmpty() ? QFileInfo(job.flashPackagePath).fileName()
                                           : QFileInfo(job.bootBinPath).fileName());

    QString detectedDeviceId = QStringLiteral("N/A");
    auto emitFinalResult = [&](bool ok, const QString &summary) {
        packageSession.closeAndWipe();

        FlashHistoryEntry rec;
        rec.timestamp = QDateTime::currentDateTime();
        rec.bootBinName = displayName;
        rec.bootBinSizeBytes = effectiveBootSize;
        rec.bootBinCrc32 = effectiveBootCrc;
        rec.jedecId = detectedDeviceId;
        rec.durationSec = totalTimer.elapsed() / 1000.0;
        rec.success = ok;
        rec.summary = summary;
        emit flashHistoryReady(rec);
        emit flashFinished(ok, summary);
    };

    /* Open encrypted .flash package into isolated RAII temporary directory */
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
        effectiveTarget = packageSession.targetMedia();

        const qint64 maxBootBytes = (effectiveTarget == FlashTargetMedia::Emmc)
                                        ? FirmwareValidator::kMaxEmmcBootBinSizeBytes
                                        : FirmwareValidator::kMaxQspiSizeBytes;
        const BootBinValidation bi = FirmwareValidator::validateBootBin(effectiveBootPath, maxBootBytes);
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

    const bool isEmmc = (effectiveTarget == FlashTargetMedia::Emmc);

    if (job.mode != FlashOperationMode::EraseOnly) {
        if (isEmmc) {
            if (effectiveBootSize <= 0 || effectiveBootSize > FirmwareValidator::kMaxEmmcBootBinSizeBytes) {
                emitFinalResult(false, QStringLiteral("Invalid BOOT.bin size (%1 bytes) for eMMC FAT32 boot partition (250 MB max).")
                                           .arg(effectiveBootSize));
                return;
            }
        } else {
            if (effectiveBootSize <= 0 ||
                static_cast<uint64_t>(job.flashOffset) + static_cast<uint64_t>(effectiveBootSize) >
                    static_cast<uint64_t>(FirmwareValidator::kMaxQspiSizeBytes)) {
                emitFinalResult(false, QStringLiteral("Invalid BOOT.bin size (%1 bytes) for offset 0x%2 (exceeds 64 MB QSPI).")
                                           .arg(effectiveBootSize)
                                           .arg(QString::number(job.flashOffset, 16).toUpper()));
                return;
            }
        }
    }
    if (effectiveFsblPath.isEmpty() || !QFileInfo::exists(effectiveFsblPath)) {
        emitFinalResult(false, QStringLiteral("FSBL file is missing — required to initialize K26 storage controller."));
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
        const QString title = stepTitle(step, effectiveTarget);
        emit stepUpdated(static_cast<int>(step), static_cast<int>(StepStatus::Failed), reason);
        emit logMessage(QStringLiteral("[ERROR] %1: %2").arg(title, reason), true);
        const QString hint = formatFriendlyErrorHint(reason);
        if (!hint.isEmpty()) {
            emit logMessage(QStringLiteral("[HINT] %1").arg(hint), false);
        }
        ocd.disconnectAndStop();
        emitFinalResult(false, QStringLiteral("%1 — %2").arg(title, reason));
    };

    auto beginStep = [&](FlashStep step, int pct, const QString &detail) {
        currentStep = static_cast<int>(step);
        const QString title = stepTitle(step, effectiveTarget);
        emit stepUpdated(currentStep, static_cast<int>(StepStatus::Running), detail);
        emit progressUpdated(pct, title, 0.0, -1);
        emit logMessage(QStringLiteral("=== Step %1/8: %2 ===").arg(currentStep + 1).arg(title), false);
    };

    auto completeStep = [&](FlashStep step, const QString &detail) {
        emit stepUpdated(static_cast<int>(step), static_cast<int>(StepStatus::Done), detail);
    };

    auto skipStep = [&](FlashStep step, const QString &detail) {
        emit stepUpdated(static_cast<int>(step), static_cast<int>(StepStatus::Skipped), detail);
    };

    QString err;

    /* =====================================================================
     * STEP 1: Connect JTAG + Verify XCK26 Power & Hardware Boot Mode (Double Defense)
     * ===================================================================== */
    beginStep(FlashStep::ConnectJtag, 2, QStringLiteral("Connecting JTAG & verifying board power..."));
    if (!connectOpenOcdForJob(ocd, job, &err)) {
        if (isBoardPowerOffError(err)) {
            emit boardPowerOffDetected(err);
        }
        failAt(FlashStep::ConnectJtag, err);
        return;
    }
    if (checkAborted(&err)) { failAt(FlashStep::ConnectJtag, err); return; }

    QString idcodeHex;
    uint32_t bootPor = 0U;
    bool powerOff = false;
    if (!probeJtagSilicon(ocd, &idcodeHex, &bootPor, &powerOff, &err)) {
        if (powerOff) {
            emit boardPowerOffDetected(err);
        }
        failAt(FlashStep::ConnectJtag, err);
        return;
    }

    const DetectedBootMode hwMode = parseBootModePor(bootPor);
    const QString hwModeText = describeBootModePor(bootPor);
    emit detectedBootModeUpdated(static_cast<int>(hwMode), bootPor, idcodeHex);
    emit logMessage(QStringLiteral("[JTAG] Verified XCK26 IDCODE %1 | Hardware Boot Mode: %2 | Package Target: %3")
                        .arg(idcodeHex, hwModeText, flashTargetMediaLabel(effectiveTarget)),
                    false);

    if (job.enforceBootModeMatch) {
        if (hwMode == DetectedBootMode::Unsupported) {
            failAt(FlashStep::ConnectJtag,
                   QStringLiteral("Boot Mode mismatch: detected hardware %1 is not supported (expected QSPI 0x1/0x2 or eMMC 0x6).")
                       .arg(hwModeText));
            return;
        }
        const DetectedBootMode expectedHwMode = isEmmc ? DetectedBootMode::Emmc : DetectedBootMode::Qspi;
        if (hwMode != expectedHwMode) {
            failAt(FlashStep::ConnectJtag,
                   QStringLiteral("Boot Mode mismatch: board hardware is %1, but selected .flash package targets %2. Please select the matching .flash package.")
                       .arg(hwModeText, flashTargetMediaLabel(effectiveTarget)));
            return;
        }
    }

    completeStep(FlashStep::ConnectJtag, QStringLiteral("Connected — %1").arg(hwModeText));

    /* =====================================================================
     * STEP 2: Force JTAG Boot Mode (works on blank & QSPI/eMMC-strapped K26)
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
     * STEP 3: Load & Run FSBL (PSU / DDR / QSPI or SD0 eMMC initialization)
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
    completeStep(FlashStep::LoadAndRunFsbl,
                 isEmmc ? QStringLiteral("PSU/DDR/SD0 eMMC Initialized")
                        : QStringLiteral("PSU/DDR/QSPI Initialized"));

    const uint32_t bootLen = static_cast<uint32_t>(effectiveBootSize);
    const QString sizeLabel = (bootLen >= 1024U * 1024U)
                                  ? QStringLiteral("%1 MB").arg(static_cast<double>(bootLen) / (1024.0 * 1024.0), 0, 'f', 2)
                                  : ((bootLen >= 1024U)
                                         ? QStringLiteral("%1 KB").arg(static_cast<double>(bootLen) / 1024.0, 0, 'f', 1)
                                         : QStringLiteral("%1 bytes").arg(bootLen));

    /* =====================================================================
     * BRANCH A: QSPI NOR FLOW (Existing KV260 / K26 QSPI — Offset 0x200000)
     * ===================================================================== */
    if (!isEmmc) {
        /* STEP 4: Load QSPI Flasher & Probe JEDEC */
        beginStep(FlashStep::LoadFlasherHelper, 22, QStringLiteral("Loading QSPI flasher helper..."));
        QString flasherElfPath = tempDir.filePath(QStringLiteral("k26_qspi_flasher.elf"));
        if (!extractEmbeddedFlasher(FlashTargetMedia::Qspi, job.flasherElfOverride, &flasherElfPath, &err)) {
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

        if (!runMailboxCommand(ocd, false, K26_CMD_INIT, 0, 0, 0, 0, 24, 2,
                               QStringLiteral("Probing QSPI Flash..."),
                               job.pollIntervalMs, 10000, nullptr, &err)) {
            failAt(FlashStep::LoadFlasherHelper, err);
            return;
        }

        uint32_t jedecId = 0U, flashSize = 0U, ddrOk = 0U;
        ocd.readU32(K26_MAILBOX_ADDR + K26_MB_OFF_JEDEC_ID, &jedecId, nullptr);
        ocd.readU32(K26_MAILBOX_ADDR + K26_MB_OFF_FLASH_SIZE, &flashSize, nullptr);
        ocd.readU32(K26_MAILBOX_ADDR + K26_MB_OFF_DDR_OK, &ddrOk, nullptr);
        detectedDeviceId = QStringLiteral("0x%1")
                               .arg(QString::number(jedecId, 16).rightJustified(6, QLatin1Char('0')).toUpper());

        const QString flashDesc = describeJedecId(jedecId, flashSize);
        emit logMessage(QStringLiteral("[Flash] Detected: %1 | Staging RAM: %2")
                            .arg(flashDesc, ddrOk ? QStringLiteral("DDR4 (512 KB chunks)") : QStringLiteral("OCM Fallback (64 KB chunks)")),
                        false);

        if (flashSize == 0U) {
            failAt(FlashStep::LoadFlasherHelper,
                   QStringLiteral("Detected QSPI flash reported 0 bytes capacity (JEDEC %1).")
                       .arg(detectedDeviceId));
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

        /* STEP 5: Erase QSPI */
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
            if (!runMailboxCommand(ocd, false, K26_CMD_ERASE, job.flashOffset, clampedErase, 0, 0,
                                   26, eraseSpan, QStringLiteral("Erasing QSPI Flash..."),
                                   job.pollIntervalMs, 300000, nullptr, &err)) {
                failAt(FlashStep::EraseQspi, err);
                return;
            }
            completeStep(FlashStep::EraseQspi, QStringLiteral("Erased %1 KB").arg(clampedErase / 1024U));
        }

        /* STEP 6: Program BOOT.bin to QSPI */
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
                    if (runMailboxCommand(ocd, false, K26_CMD_PROGRAM, job.flashOffset + written, thisLen,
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

        /* STEP 7: Verify QSPI CRC32 */
        QString verifiedCrcHex;
        if (job.mode == FlashOperationMode::EraseOnly) {
            skipStep(FlashStep::VerifyCrc32, QStringLiteral("Skipped (Erase-Only mode)"));
        } else {
            const int verifyBase = (job.mode == FlashOperationMode::VerifyOnly) ? 30 : 84;
            const int verifySpan = (job.mode == FlashOperationMode::VerifyOnly) ? 66 : 12;
            beginStep(FlashStep::VerifyCrc32, verifyBase, QStringLiteral("Reading QSPI & verifying CRC32..."));
            uint32_t actualCrc = 0U;
            if (!runMailboxCommand(ocd, false, K26_CMD_VERIFY, job.flashOffset, bootLen, 0, 0,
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

        /* STEP 8: Restore QSPI32 Boot Mode (0x2100) */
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
        return;
    }

    /* =====================================================================
     * BRANCH B: ONBOARD eMMC FLOW (Production K26C/K26I SOM, SD0 0xFF160000)
     * ===================================================================== */

    /* STEP 4: Load Bare-Metal eMMC Flasher & Probe eMMC */
    beginStep(FlashStep::LoadFlasherHelper, 22, QStringLiteral("Loading eMMC flasher helper..."));
    QString emmcElfPath = tempDir.filePath(QStringLiteral("k26_emmc_flasher.elf"));
    const QString overrideElf = !job.emmcFlasherElfOverride.isEmpty() ? job.emmcFlasherElfOverride : job.flasherElfOverride;
    if (!extractEmbeddedFlasher(FlashTargetMedia::Emmc, overrideElf, &emmcElfPath, &err)) {
        failAt(FlashStep::LoadFlasherHelper, err);
        return;
    }

    const QString emmcFlasherCmd = QStringLiteral("k26_load_and_run_flasher {%1} 0xfffc0000 0x%2")
                                       .arg(QDir::fromNativeSeparators(emmcElfPath))
                                       .arg(K26_EMMC_MAILBOX_ADDR, 8, 16, QLatin1Char('0'));
    if (!ocd.execute(emmcFlasherCmd, &resp, 15000, &err)) {
        failAt(FlashStep::LoadFlasherHelper, err);
        return;
    }

    QElapsedTimer mbTimer;
    mbTimer.start();
    bool mbReady = false;
    while (mbTimer.elapsed() < 5000) {
        if (checkAborted(&err)) { failAt(FlashStep::LoadFlasherHelper, err); return; }
        uint32_t magic = 0U;
        if (ocd.readU32(K26_EMMC_MAILBOX_ADDR + K26_EMB_OFF_MAGIC, &magic, nullptr) &&
            magic == K26_EMMC_MAILBOX_MAGIC) {
            mbReady = true;
            break;
        }
        QThread::msleep(static_cast<unsigned long>(qMax(20, job.pollIntervalMs)));
    }
    if (!mbReady) {
        failAt(FlashStep::LoadFlasherHelper, QStringLiteral("eMMC flasher did not signal ready (Mailbox magic 'K26E' missing)."));
        return;
    }

    if (!runMailboxCommand(ocd, true, K26_EMMC_CMD_INIT, 0, 0, 0, 0, 24, 2,
                           QStringLiteral("Probing K26 onboard eMMC (SD0)..."),
                           job.pollIntervalMs, 15000, nullptr, &err)) {
        failAt(FlashStep::LoadFlasherHelper, err);
        return;
    }

    uint32_t cidInfo = 0U, sectorCount = 0U, ddrOk = 0U, extInfo = 0U;
    ocd.readU32(K26_EMMC_MAILBOX_ADDR + K26_EMB_OFF_CID_INFO, &cidInfo, nullptr);
    ocd.readU32(K26_EMMC_MAILBOX_ADDR + K26_EMB_OFF_SECTOR_COUNT, &sectorCount, nullptr);
    ocd.readU32(K26_EMMC_MAILBOX_ADDR + K26_EMB_OFF_DDR_OK, &ddrOk, nullptr);
    ocd.readU32(K26_EMMC_MAILBOX_ADDR + K26_EMB_OFF_EXT_INFO, &extInfo, nullptr);

    detectedDeviceId = QStringLiteral("eMMC-0x%1")
                           .arg(QString::number(cidInfo, 16).rightJustified(8, QLatin1Char('0')).toUpper());
    const uint8_t partCfgBefore = static_cast<uint8_t>((extInfo >> 16) & 0xFFU);
    const bool partCfgCleared = ((extInfo >> 24) & 0x1U) != 0U;
    const QString emmcDesc = describeEmmcInfo(cidInfo, sectorCount, extInfo);

    emit logMessage(QStringLiteral("[eMMC] Detected: %1 (%2 sectors) | Staging RAM: %3")
                        .arg(emmcDesc)
                        .arg(sectorCount)
                        .arg(ddrOk ? QStringLiteral("DDR4 (512 KB chunks)") : QStringLiteral("OCM Fallback (64 KB chunks)")),
                    false);
    if (partCfgCleared) {
        emit logMessage(QStringLiteral("[eMMC] EXT_CSD[179] PARTITION_CONFIG cleared from 0x%1 -> 0x00 (User Data Area).")
                            .arg(QString::number(partCfgBefore, 16).rightJustified(2, QLatin1Char('0')).toUpper()),
                        false);
    } else {
        emit logMessage(QStringLiteral("[eMMC] EXT_CSD[179] PARTITION_CONFIG = 0x00 (User Data Area ready)."), false);
    }

    const uint32_t minRequiredSectors = Fat32BootImageBuilder::kPartStartLba + Fat32BootImageBuilder::kPartSectors;
    if (sectorCount < minRequiredSectors) {
        failAt(FlashStep::LoadFlasherHelper,
               QStringLiteral("Detected eMMC capacity (%1 sectors) is smaller than 260 MB FAT32 partition (%2 sectors).")
                   .arg(sectorCount).arg(minRequiredSectors));
        return;
    }
    completeStep(FlashStep::LoadFlasherHelper, emmcDesc);

    /* Build deterministic MBR + FAT32 layout when needed (FullFlash or VerifyOnly) */
    Fat32BootImage fatImg;
    if (job.mode != FlashOperationMode::EraseOnly) {
        if (!Fat32BootImageBuilder::build(static_cast<uint64_t>(effectiveBootSize), &fatImg, &err)) {
            failAt(FlashStep::LoadFlasherHelper, err);
            return;
        }
    }

    /* STEP 5: Prepare / Erase eMMC User Data Area */
    uint32_t erasedSectors = 0U;
    if (job.mode == FlashOperationMode::VerifyOnly) {
        skipStep(FlashStep::EraseQspi, QStringLiteral("Skipped (Verify-Only mode)"));
    } else {
        uint32_t reqSectors = 0U;
        if (job.mode == FlashOperationMode::EraseOnly) {
            reqSectors = (job.eraseLengthSectors == 0U || job.eraseLengthSectors > sectorCount)
                             ? sectorCount
                             : job.eraseLengthSectors;
        } else {
            /* Clean MBR + FAT32 header + BOOT.BIN span (rounded to 1024-sector = 512 KB boundary) */
            const uint32_t span = Fat32BootImageBuilder::kBootBinStartLba + fatImg.bootBinSectors;
            reqSectors = qMin(sectorCount, ((span + 1023U) & ~1023U));
        }
        erasedSectors = reqSectors;
        const double eraseMb = (static_cast<double>(reqSectors) * 512.0) / (1024.0 * 1024.0);
        const QString eraseDesc = (job.mode == FlashOperationMode::EraseOnly && job.eraseLengthSectors == 0U)
                                      ? QStringLiteral("Full User Area (%1 GiB)").arg(eraseMb / 1024.0, 0, 'f', 1)
                                      : QStringLiteral("%1 MB (%2 sectors)").arg(eraseMb, 0, 'f', 1).arg(reqSectors);
        const int eraseSpan = (job.mode == FlashOperationMode::EraseOnly) ? 70 : 14;

        beginStep(FlashStep::EraseQspi, 26, QStringLiteral("Erasing eMMC %1...").arg(eraseDesc));
        if (!runMailboxCommand(ocd, true, K26_EMMC_CMD_ERASE, 0U,
                               (job.mode == FlashOperationMode::EraseOnly && job.eraseLengthSectors == 0U) ? 0U : reqSectors,
                               0, 0, 26, eraseSpan, QStringLiteral("Erasing eMMC User Area..."),
                               job.pollIntervalMs, 300000, nullptr, &err)) {
            failAt(FlashStep::EraseQspi, err);
            return;
        }
        completeStep(FlashStep::EraseQspi, QStringLiteral("Erased %1").arg(eraseDesc));
    }

    /* STEP 6: Write MBR (LBA 0) + FAT32 Header (LBA 2048..3143) + /BOOT.BIN (LBA 3144) */
    if (job.mode != FlashOperationMode::FullFlash) {
        skipStep(FlashStep::ProgramBootBin,
                 job.mode == FlashOperationMode::VerifyOnly
                     ? QStringLiteral("Skipped (Verify-Only mode)")
                     : QStringLiteral("Skipped (Erase-Only mode)"));
    } else {
        beginStep(FlashStep::ProgramBootBin, 40, QStringLiteral("Writing MBR + FAT32 metadata & /BOOT.BIN..."));
        const uint32_t stagingAddr = ddrOk ? K26_EMMC_DDR_STAGING_ADDR : K26_EMMC_OCM_FALLBACK_ADDR;
        const uint32_t chunkSize   = ddrOk ? K26_EMMC_DDR_CHUNK_SIZE   : K26_EMMC_OCM_CHUNK_SIZE;
        const QString chunkFilePath = tempDir.filePath(QStringLiteral("emmc_chunk.bin"));
        const QString chunkUnixPath = QDir::fromNativeSeparators(chunkFilePath);

        emit logMessage(QStringLiteral("[eMMC] FAT32 Layout: MBR @ LBA 0 (512 B) | FAT32 260 MB VBR+FAT1+FAT2+Root @ LBA 2048..3143 (548 KB, 66,424 clusters) | /BOOT.BIN @ LBA 3144 (%1)")
                            .arg(sizeLabel),
                        false);

        /* 6a. Write MBR at LBA 0 */
        if (!programEmmcBuffer(ocd, fatImg.mbrSector, fatImg.mbrLba, stagingAddr, chunkSize,
                               chunkFilePath, job.pollIntervalMs, 40, 2,
                               QStringLiteral("Writing MBR (LBA 0)..."), &err)) {
            failAt(FlashStep::ProgramBootBin, err);
            return;
        }

        /* 6b. Write FAT32 VBR + FSInfo + FAT1 + FAT2 + Root Directory at LBA 2048..3143 */
        if (!programEmmcBuffer(ocd, fatImg.fatHeader, fatImg.fatHeaderStartLba, stagingAddr, chunkSize,
                               chunkFilePath, job.pollIntervalMs, 42, 6,
                               QStringLiteral("Writing FAT32 VBR/FAT/RootDir (LBA 2048..3143)..."), &err)) {
            failAt(FlashStep::ProgramBootBin, err);
            return;
        }

        /* 6c. Stream BOOT.bin contiguously starting at LBA 3144 (Cluster 3) */
        QFile bootFile(effectiveBootPath);
        if (!bootFile.open(QIODevice::ReadOnly)) {
            failAt(FlashStep::ProgramBootBin, QStringLiteral("Unable to open BOOT.bin: %1").arg(bootFile.errorString()));
            return;
        }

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
            const uint32_t targetLba = fatImg.bootBinStartLba + (written / K26_EMMC_BLOCK_SIZE);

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
            const int chunkBasePct = 48 + static_cast<int>((static_cast<double>(written) / bootLen) * 34.0);
            const int chunkSpanPct = qMax(1, static_cast<int>((static_cast<double>(thisLen) / bootLen) * 34.0));

            bool chunkProgrammed = false;
            for (int attempt = 0; attempt <= kMaxChunkCrcRetries; ++attempt) {
                if (checkAborted(&err)) { failAt(FlashStep::ProgramBootBin, err); return; }

                if (!ocd.execute(loadCmd, &resp, 60000, &err)) {
                    failAt(FlashStep::ProgramBootBin, err);
                    return;
                }

                uint32_t mbErrCode = K26_EMMC_ERR_NONE;
                if (runMailboxCommand(ocd, true, K26_EMMC_CMD_PROGRAM, targetLba, thisLen,
                                      stagingAddr, chunkCrc,
                                      chunkBasePct, chunkSpanPct,
                                      QStringLiteral("Programming /BOOT.BIN to eMMC LBA %1 (%2 / %3 KB)...")
                                          .arg(targetLba).arg((written + thisLen) / 1024U).arg(bootLen / 1024U),
                                      job.pollIntervalMs, 120000, nullptr, &err, &mbErrCode)) {
                    chunkProgrammed = true;
                    break;
                }

                if (mbErrCode == K26_EMMC_ERR_RAM_CRC_MISMATCH && attempt < kMaxChunkCrcRetries) {
                    emit logMessage(
                        QStringLiteral("[WARN] JTAG RAM CRC32 mismatch on eMMC chunk at LBA %1 — retrying chunk (%2/%3)...")
                            .arg(targetLba)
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
            const int pct = 48 + static_cast<int>((static_cast<double>(written) / bootLen) * 34.0);
            emit progressUpdated(pct, QStringLiteral("Programming /BOOT.BIN to eMMC (%1 / %2 KB)")
                                          .arg(written / 1024U).arg(bootLen / 1024U),
                                 kbps, eta);
        }
        bootFile.close();
        completeStep(FlashStep::ProgramBootBin, QStringLiteral("MBR+FAT32 + /BOOT.BIN (%1 @ LBA 3144)").arg(sizeLabel));
    }

    /* STEP 7: Full eMMC Readback CRC32 Verification (MBR + FAT32 + /BOOT.BIN) */
    QString verifiedCrcHex;
    if (job.mode == FlashOperationMode::EraseOnly) {
        skipStep(FlashStep::VerifyCrc32, QStringLiteral("Skipped (Erase-Only mode)"));
    } else {
        const int verifyBase = (job.mode == FlashOperationMode::VerifyOnly) ? 30 : 82;
        const int verifySpan = (job.mode == FlashOperationMode::VerifyOnly) ? 66 : 14;
        beginStep(FlashStep::VerifyCrc32, verifyBase, QStringLiteral("Verifying eMMC MBR, FAT32 & /BOOT.BIN CRC32..."));

        /* 7a. Verify MBR (LBA 0) */
        uint32_t mbrActualCrc = 0U;
        if (!runMailboxCommand(ocd, true, K26_EMMC_CMD_VERIFY, fatImg.mbrLba,
                               static_cast<uint32_t>(fatImg.mbrSector.size()), 0, 0,
                               verifyBase, 2, QStringLiteral("Verifying MBR (LBA 0) CRC32..."),
                               job.pollIntervalMs, 60000, &mbrActualCrc, &err)) {
            failAt(FlashStep::VerifyCrc32, err);
            return;
        }
        if (mbrActualCrc != fatImg.mbrCrc32) {
            failAt(FlashStep::VerifyCrc32,
                   QStringLiteral("MBR (LBA 0) CRC32 mismatch! Expected %1, eMMC readback %2")
                       .arg(formatHex32(fatImg.mbrCrc32), formatHex32(mbrActualCrc)));
            return;
        }

        /* 7b. Verify FAT32 Header (LBA 2048..3143) */
        uint32_t fatActualCrc = 0U;
        if (!runMailboxCommand(ocd, true, K26_EMMC_CMD_VERIFY, fatImg.fatHeaderStartLba,
                               static_cast<uint32_t>(fatImg.fatHeader.size()), 0, 0,
                               verifyBase + 2, 3, QStringLiteral("Verifying FAT32 VBR/FAT/RootDir CRC32..."),
                               job.pollIntervalMs, 60000, &fatActualCrc, &err)) {
            failAt(FlashStep::VerifyCrc32, err);
            return;
        }
        if (fatActualCrc != fatImg.fatHeaderCrc32) {
            failAt(FlashStep::VerifyCrc32,
                   QStringLiteral("FAT32 metadata (LBA 2048..3143) CRC32 mismatch! Expected %1, eMMC readback %2")
                       .arg(formatHex32(fatImg.fatHeaderCrc32), formatHex32(fatActualCrc)));
            return;
        }

        /* 7c. Verify /BOOT.BIN (LBA 3144) */
        uint32_t bootActualCrc = 0U;
        if (!runMailboxCommand(ocd, true, K26_EMMC_CMD_VERIFY, fatImg.bootBinStartLba, bootLen, 0, 0,
                               verifyBase + 5, qMax(1, verifySpan - 5),
                               QStringLiteral("Verifying /BOOT.BIN (LBA 3144) CRC32..."),
                               job.pollIntervalMs, 180000, &bootActualCrc, &err)) {
            failAt(FlashStep::VerifyCrc32, err);
            return;
        }
        if (bootActualCrc != effectiveBootCrc) {
            failAt(FlashStep::VerifyCrc32,
                   QStringLiteral("CRC32 mismatch on /BOOT.BIN (LBA 3144)! Expected %1, eMMC readback %2")
                       .arg(formatHex32(effectiveBootCrc), formatHex32(bootActualCrc)));
            return;
        }

        verifiedCrcHex = QString::number(bootActualCrc, 16).rightJustified(8, QLatin1Char('0')).toUpper();
        emit logMessage(QStringLiteral("[Verify] eMMC MBR (0x%1) + FAT32 (0x%2) + /BOOT.BIN (0x%3) CRC32 MATCH!")
                            .arg(QString::number(mbrActualCrc, 16).rightJustified(8, QLatin1Char('0')).toUpper(),
                                 QString::number(fatActualCrc, 16).rightJustified(8, QLatin1Char('0')).toUpper(),
                                 verifiedCrcHex),
                        false);
        completeStep(FlashStep::VerifyCrc32, QStringLiteral("MBR+FAT32+BOOT.BIN CRC32 OK (0x%1)").arg(verifiedCrcHex));
    }

    /* STEP 8: Restore eMMC18 Boot Mode (0x6100) & Soft Reset Board */
    beginStep(FlashStep::ResetToQspi, 96, QStringLiteral("Restoring eMMC18 boot mode (0x6100)..."));
    if (!ocd.execute(QStringLiteral("k26_restore_emmc_boot"), &resp, 10000, &err)) {
        failAt(FlashStep::ResetToQspi, err);
        return;
    }
    ocd.disconnectAndStop();
    emit logMessage(QStringLiteral("[Boot] Restored eMMC18 boot mode (BOOT_MODE_USER = 0x6100) & triggered soft reset."), false);
    completeStep(FlashStep::ResetToQspi, QStringLiteral("Booting from eMMC18 (0x6100)"));

    const double totalSec = totalTimer.elapsed() / 1000.0;
    if (job.mode == FlashOperationMode::VerifyOnly) {
        emit progressUpdated(100, QStringLiteral("eMMC FAT32 + BOOT.BIN CRC32 verification passed!"), 0.0, 0);
        emitFinalResult(true,
                        QStringLiteral("VERIFY-ONLY PASS — eMMC FAT32 + /BOOT.BIN (%1 @ LBA 3144) matches CRC32 0x%2 in %3 s.")
                            .arg(sizeLabel, verifiedCrcHex)
                            .arg(totalSec, 0, 'f', 1));
    } else if (job.mode == FlashOperationMode::EraseOnly) {
        const double erasedMb = (static_cast<double>(erasedSectors) * 512.0) / (1024.0 * 1024.0);
        const QString erasedLabel = (erasedMb >= 1024.0)
                                        ? QStringLiteral("%1 GiB").arg(erasedMb / 1024.0, 0, 'f', 1)
                                        : QStringLiteral("%1 MB").arg(erasedMb, 0, 'f', 1);
        emit progressUpdated(100, QStringLiteral("eMMC erase completed!"), 0.0, 0);
        emitFinalResult(true,
                        QStringLiteral("ERASE-ONLY PASS — Erased %1 of K26 eMMC User Area (CMD38 + MBR/VBR cleared) in %2 s.")
                            .arg(erasedLabel)
                            .arg(totalSec, 0, 'f', 1));
    } else {
        emit progressUpdated(100, QStringLiteral("eMMC flashing completed successfully!"), 0.0, 0);
        emitFinalResult(true,
                        QStringLiteral("SUCCESS — Flashed %1 to K26 eMMC (FAT32 /BOOT.BIN @ LBA 3144), CRC32 verified in %2 s.")
                            .arg(sizeLabel)
                            .arg(totalSec, 0, 'f', 1));
    }
}
