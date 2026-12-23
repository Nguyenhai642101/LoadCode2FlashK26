#include <QtTest>
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontInfo>
#include <QHash>
#include <QLabel>
#include <QLineEdit>
#include <QPalette>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>

#include "core/AppSettings.h"
#include "core/DriverHelper.h"
#include "core/Fat32BootImageBuilder.h"
#include "core/FirmwareValidator.h"
#include "core/FlashController.h"
#include "core/FlashHistoryLogger.h"
#include "core/FlashPackage.h"
#include "mailbox.h"
#include "mailbox_emmc.h"
#include "ui/DriverSetupDialog.h"
#include "ui/MainWindow.h"
#include "ui/StepChecklistWidget.h"
#include "ui/UartMonitorWidget.h"

namespace {
QByteArray makeValidAarch64Elf()
{
    QByteArray elf(256, '\0');
    elf[0] = 0x7F; elf[1] = 'E'; elf[2] = 'L'; elf[3] = 'F';
    elf[4] = 2; elf[5] = 1; elf[6] = 1;
    elf[18] = static_cast<char>(183);
    const uint64_t entry = 0xFFFC0000ULL;
    for (int i = 0; i < 8; ++i) elf[24 + i] = static_cast<char>((entry >> (i * 8)) & 0xFF);
    return elf;
}

QByteArray makeValidBootBin(int sizeBytes = 1024)
{
    QByteArray bin(sizeBytes, '\0');
    for (int i = 0; i < sizeBytes; ++i) bin[i] = static_cast<char>((i * 37 + 11) & 0xFF);
    bin[0x24] = 'X'; bin[0x25] = 'L'; bin[0x26] = 'N'; bin[0x27] = 'X';
    return bin;
}

void applyVsCodeDarkPalette()
{
    qApp->setStyle(QStringLiteral("Fusion"));
    QPalette pal;
    pal.setColor(QPalette::Window, QColor(0x1E, 0x1E, 0x1E));
    pal.setColor(QPalette::WindowText, QColor(0xD4, 0xD4, 0xD4));
    pal.setColor(QPalette::Base, QColor(0x25, 0x25, 0x26));
    pal.setColor(QPalette::AlternateBase, QColor(0x2D, 0x2D, 0x30));
    pal.setColor(QPalette::Text, QColor(0xD4, 0xD4, 0xD4));
    pal.setColor(QPalette::Button, QColor(0x3C, 0x3C, 0x3C));
    pal.setColor(QPalette::ButtonText, QColor(0xCC, 0xCC, 0xCC));
    pal.setColor(QPalette::Highlight, QColor(0x09, 0x47, 0x71));
    pal.setColor(QPalette::HighlightedText, QColor(0xFF, 0xFF, 0xFF));
    pal.setColor(QPalette::PlaceholderText, QColor(0xA8, 0xA8, 0xA8));
    pal.setColor(QPalette::Disabled, QPalette::Text, QColor(0x8C, 0x8C, 0x8C));
    pal.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(0x8C, 0x8C, 0x8C));
    pal.setColor(QPalette::Disabled, QPalette::WindowText, QColor(0x8C, 0x8C, 0x8C));
    qApp->setPalette(pal);
}

QString findRepoRoot()
{
    QDir d(QCoreApplication::applicationDirPath());
    for (int i = 0; i < 5; ++i) {
        if (QFileInfo::exists(d.filePath(QStringLiteral("scripts/pack_flash.ps1")))) {
            return d.absolutePath();
        }
        if (!d.cdUp()) break;
    }
    return QDir::currentPath();
}

/* Realistic local K26 OpenOCD simulator for full GUI E2E walkthrough at offset 0x200000 */
class GuiSimK26Server : public QObject {
    Q_OBJECT
public:
    explicit GuiSimK26Server(QObject *parent = nullptr)
        : QObject(parent)
        , m_server(new QTcpServer(this))
        , m_qspiFlash(4 * 1024 * 1024, '\xFF')
        , m_emmcStorage(6000 * 512, '\x00')
    {
        /* Sentinel in KV260 Image Selector region 0x0..0x1FFFFF */
        for (int i = 0; i < 4096; ++i) m_qspiFlash[i] = '\x5A';
        connect(m_server, &QTcpServer::newConnection, this, &GuiSimK26Server::onNewConn);
    }

    bool start() { return m_server->listen(QHostAddress::LocalHost, 0); }
    quint16 port() const { return m_server->serverPort(); }
    void setBoardPowerOff(bool off) { m_boardPowerOff = off; }
    void setBootPor(uint32_t por) { m_bootPor = por; }
    void setEmmcMode(bool emmc) { m_emmcMode = emmc; }
    void setFailRamCrcOnce(bool enable) { m_failRamCrcRemaining = enable ? 1 : 0; }
    void setPauseOnSecondProgramChunk(bool pause) { m_pauseSecondChunk = pause; }
    void setPauseOnEmmcBootChunk(bool pause) { m_pauseEmmcBootChunk = pause; }
    void resumePausedChunk()
    {
        if (m_paused) {
            m_paused = false;
            finishPendingProgramChunk();
        }
    }
    bool isPausedAtMidFlash() const { return m_paused; }
    const QByteArray &flashContents() const { return m_qspiFlash; }
    const QByteArray &emmcContents() const { return m_emmcStorage; }
    bool emmcRestored() const { return m_emmcRestored; }

private slots:
    void onNewConn()
    {
        QTcpSocket *sock = m_server->nextPendingConnection();
        connect(sock, &QTcpSocket::readyRead, this, [this, sock]() {
            m_buf.append(sock->readAll());
            int idx = -1;
            while ((idx = m_buf.indexOf('\x1a')) >= 0) {
                const QString cmd = QString::fromUtf8(m_buf.left(idx)).trimmed();
                m_buf.remove(0, idx + 1);
                const QString reply = handleTcl(cmd);
                QByteArray out = reply.toUtf8();
                out.append('\x1a');
                sock->write(out);
                sock->flush();
            }
        });
    }

private:
    QString handleTcl(const QString &cmd)
    {
        if (cmd == QLatin1String("k26_probe_jtag")) {
            if (m_boardPowerOff) {
                return QStringLiteral("ERR: K26_BOARD_POWER_OFF: POWER_OFF_INVALID_ID idcode=0x00000000 csu_id=0x00000000");
            }
            return QStringLiteral("OK idcode=0x14724093 csu_id=0x14724093 boot_por=0x%1")
                .arg(m_bootPor, 8, 16, QLatin1Char('0'));
        }
        if (cmd == QLatin1String("k26_force_jtag_boot")) {
            return QStringLiteral("OK 0x00000100");
        }
        if (cmd.startsWith(QLatin1String("k26_load_and_run_fsbl"))) {
            m_fsblPolls = 0;
            return QStringLiteral("OK");
        }
        if (cmd == QLatin1String("k26_poll_fsbl")) {
            ++m_fsblPolls;
            return (m_fsblPolls >= 2) ? QStringLiteral("0x00000003") : QStringLiteral("0x00000000");
        }
        if (cmd.startsWith(QLatin1String("k26_load_and_run_flasher"))) {
            const bool loadEmmc = m_emmcMode || cmd.contains(QLatin1String("emmc"), Qt::CaseInsensitive);
            m_activeEmmc = loadEmmc;
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_MAGIC] = loadEmmc ? K26_EMMC_MAILBOX_MAGIC : K26_MAILBOX_MAGIC;
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_STATUS] = K26_ST_IDLE;
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_DOORBELL] = 0U;
            return QStringLiteral("OK");
        }
        if (cmd.startsWith(QLatin1String("k26_load_chunk"))) {
            const int openBrace = cmd.indexOf(QLatin1Char('{'));
            const int closeBrace = cmd.indexOf(QLatin1Char('}'));
            if (openBrace >= 0 && closeBrace > openBrace) {
                QFile f(cmd.mid(openBrace + 1, closeBrace - openBrace - 1));
                if (f.open(QIODevice::ReadOnly)) m_stagingRam = f.readAll();
            }
            return QStringLiteral("OK");
        }
        if (cmd == QLatin1String("k26_restore_qspi_boot")) {
            return QStringLiteral("OK");
        }
        if (cmd == QLatin1String("k26_restore_emmc_boot")) {
            m_emmcRestored = true;
            return QStringLiteral("OK");
        }
        if (cmd.startsWith(QLatin1String("k26_write32 "))) {
            const QStringList parts = cmd.split(QLatin1Char(' '), Qt::SkipEmptyParts);
            const uint32_t addr = parts.value(1).toUInt(nullptr, 0);
            const uint32_t val = parts.value(2).toUInt(nullptr, 0);
            m_regs[addr] = val;
            if (addr == K26_MAILBOX_ADDR + K26_MB_OFF_DOORBELL && val == 1U) {
                executeMailboxCommand();
            }
            return QStringLiteral("OK");
        }
        if (cmd.startsWith(QLatin1String("k26_read32 "))) {
            const QStringList parts = cmd.split(QLatin1Char(' '), Qt::SkipEmptyParts);
            const uint32_t addr = parts.value(1).toUInt(nullptr, 0);
            return QStringLiteral("0x%1").arg(m_regs.value(addr, 0U), 8, 16, QLatin1Char('0'));
        }
        return QStringLiteral("OK");
    }

    void finishPendingProgramChunk()
    {
        if (m_activeEmmc) {
            const uint32_t byteOff = m_pendingOff * 512U;
            for (uint32_t i = 0; i < m_pendingLen && (byteOff + i) < static_cast<uint32_t>(m_emmcStorage.size()); ++i) {
                m_emmcStorage[static_cast<int>(byteOff + i)] = m_stagingRam[static_cast<int>(i)];
            }
        } else {
            for (uint32_t i = 0; i < m_pendingLen; ++i) {
                m_qspiFlash[static_cast<int>(m_pendingOff + i)] = m_stagingRam[static_cast<int>(i)];
            }
        }
        m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_PROGRESS_BYTES] = m_pendingLen;
        m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_STATUS] = K26_ST_OK;
        m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_DOORBELL] = 0U;
    }

    void executeMailboxCommand()
    {
        const uint32_t cmd = m_regs.value(K26_MAILBOX_ADDR + K26_MB_OFF_COMMAND, 0U);
        const uint32_t off = m_regs.value(K26_MAILBOX_ADDR + K26_MB_OFF_FLASH_OFFSET, 0U);
        const uint32_t len = m_regs.value(K26_MAILBOX_ADDR + K26_MB_OFF_LENGTH, 0U);
        const uint32_t expCrc = m_regs.value(K26_MAILBOX_ADDR + K26_MB_OFF_EXPECTED_CRC32, 0U);

        m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_ERROR_CODE] = K26_ERR_NONE;
        if (m_activeEmmc) {
            if (cmd == K26_EMMC_CMD_INIT) {
                m_regs[K26_EMMC_MAILBOX_ADDR + K26_EMB_OFF_CID_INFO] =
                    (0x13U << 24) | (static_cast<uint32_t>('S') << 16) | (static_cast<uint32_t>('0') << 8) | static_cast<uint32_t>('J');
                m_regs[K26_EMMC_MAILBOX_ADDR + K26_EMB_OFF_SECTOR_COUNT] = 30777344U; /* 14.7 GiB / 16 GB */
                m_regs[K26_EMMC_MAILBOX_ADDR + K26_EMB_OFF_DDR_OK] = 1U;
                m_regs[K26_EMMC_MAILBOX_ADDR + K26_EMB_OFF_EXT_INFO] = (1U << 24) | (0x48U << 16) | (8U << 8) | 25U;
                m_regs[K26_EMMC_MAILBOX_ADDR + K26_EMB_OFF_STATUS] = K26_EMMC_ST_OK;
                m_regs[K26_EMMC_MAILBOX_ADDR + K26_EMB_OFF_DOORBELL] = 0U;
            } else if (cmd == K26_EMMC_CMD_ERASE) {
                const uint32_t sectors = (len == 0U) ? 6000U : qMin(len, 6000U);
                for (uint32_t s = 0U; s < sectors && (off + s) * 512U < static_cast<uint32_t>(m_emmcStorage.size()); ++s) {
                    std::memset(m_emmcStorage.data() + ((off + s) * 512U), 0x00, 512U);
                }
                m_regs[K26_EMMC_MAILBOX_ADDR + K26_EMB_OFF_PROGRESS_BYTES] = sectors;
                m_regs[K26_EMMC_MAILBOX_ADDR + K26_EMB_OFF_STATUS] = K26_EMMC_ST_OK;
                m_regs[K26_EMMC_MAILBOX_ADDR + K26_EMB_OFF_DOORBELL] = 0U;
            } else if (cmd == K26_EMMC_CMD_PROGRAM) {
                ++m_progAttempts;
                uint32_t ramCrc = FirmwareValidator::computeCrc32(m_stagingRam.left(static_cast<int>(len)));
                if (m_failRamCrcRemaining > 0 && off >= Fat32BootImageBuilder::kBootBinStartLba) {
                    --m_failRamCrcRemaining;
                    ramCrc ^= 0xFFU;
                }
                m_regs[K26_EMMC_MAILBOX_ADDR + K26_EMB_OFF_RESULT_CRC32] = ramCrc;
                if (expCrc != 0U && ramCrc != expCrc) {
                    m_regs[K26_EMMC_MAILBOX_ADDR + K26_EMB_OFF_ERROR_CODE] = K26_EMMC_ERR_RAM_CRC_MISMATCH;
                    m_regs[K26_EMMC_MAILBOX_ADDR + K26_EMB_OFF_STATUS] = K26_EMMC_ST_ERROR;
                    m_regs[K26_EMMC_MAILBOX_ADDR + K26_EMB_OFF_DOORBELL] = 0U;
                } else if (m_pauseEmmcBootChunk && off > Fat32BootImageBuilder::kBootBinStartLba) {
                    m_pendingOff = off;
                    m_pendingLen = len;
                    m_regs[K26_EMMC_MAILBOX_ADDR + K26_EMB_OFF_PROGRESS_BYTES] = len / 2U;
                    m_paused = true;
                } else {
                    m_pendingOff = off;
                    m_pendingLen = len;
                    finishPendingProgramChunk();
                }
            } else if (cmd == K26_EMMC_CMD_VERIFY) {
                const uint32_t byteOff = off * 512U;
                const QByteArray slice = m_emmcStorage.mid(static_cast<int>(byteOff), static_cast<int>(len));
                const uint32_t crc = FirmwareValidator::computeCrc32(slice);
                m_regs[K26_EMMC_MAILBOX_ADDR + K26_EMB_OFF_RESULT_CRC32] = crc;
                m_regs[K26_EMMC_MAILBOX_ADDR + K26_EMB_OFF_PROGRESS_BYTES] = len;
                m_regs[K26_EMMC_MAILBOX_ADDR + K26_EMB_OFF_STATUS] = K26_EMMC_ST_OK;
                m_regs[K26_EMMC_MAILBOX_ADDR + K26_EMB_OFF_DOORBELL] = 0U;
            } else {
                m_regs[K26_EMMC_MAILBOX_ADDR + K26_EMB_OFF_ERROR_CODE] = K26_EMMC_ERR_UNKNOWN_CMD;
                m_regs[K26_EMMC_MAILBOX_ADDR + K26_EMB_OFF_STATUS] = K26_EMMC_ST_ERROR;
                m_regs[K26_EMMC_MAILBOX_ADDR + K26_EMB_OFF_DOORBELL] = 0U;
            }
            return;
        }

        if (cmd == K26_CMD_INIT) {
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_JEDEC_ID] = 0x0020BB20U;
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_FLASH_SIZE] = 64U * 1024U * 1024U;
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_DDR_OK] = 1U;
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_STATUS] = K26_ST_OK;
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_DOORBELL] = 0U;
        } else if (cmd == K26_CMD_ERASE) {
            for (uint32_t i = 0; i < len && (off + i) < static_cast<uint32_t>(m_qspiFlash.size()); ++i) {
                m_qspiFlash[static_cast<int>(off + i)] = '\xFF';
            }
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_PROGRESS_BYTES] = len;
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_STATUS] = K26_ST_OK;
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_DOORBELL] = 0U;
        } else if (cmd == K26_CMD_PROGRAM) {
            ++m_progAttempts;
            uint32_t ramCrc = FirmwareValidator::computeCrc32(m_stagingRam.left(static_cast<int>(len)));
            if (m_failRamCrcRemaining > 0) {
                --m_failRamCrcRemaining;
                ramCrc ^= 0xFFU;
            }
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_RESULT_CRC32] = ramCrc;
            if (expCrc != 0U && ramCrc != expCrc) {
                m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_ERROR_CODE] = K26_ERR_RAM_CRC_MISMATCH;
                m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_STATUS] = K26_ST_ERROR;
                m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_DOORBELL] = 0U;
            } else if (m_pauseSecondChunk && off > 0x00200000U) {
                /* Hold doorbell = 1 briefly with partial progress so mid-flash screenshot can be captured cleanly! */
                m_pendingOff = off;
                m_pendingLen = len;
                m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_PROGRESS_BYTES] = len / 2U;
                m_paused = true;
            } else {
                m_pendingOff = off;
                m_pendingLen = len;
                finishPendingProgramChunk();
            }
        } else if (cmd == K26_CMD_VERIFY) {
            const QByteArray slice = m_qspiFlash.mid(static_cast<int>(off), static_cast<int>(len));
            const uint32_t crc = FirmwareValidator::computeCrc32(slice);
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_RESULT_CRC32] = crc;
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_PROGRESS_BYTES] = len;
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_STATUS] = K26_ST_OK;
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_DOORBELL] = 0U;
        } else {
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_ERROR_CODE] = K26_ERR_UNKNOWN_CMD;
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_STATUS] = K26_ST_ERROR;
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_DOORBELL] = 0U;
        }
    }

    QTcpServer *m_server = nullptr;
    QByteArray m_buf;
    QByteArray m_stagingRam;
    QByteArray m_qspiFlash;
    QByteArray m_emmcStorage;
    QHash<uint32_t, uint32_t> m_regs;
    int m_fsblPolls = 0;
    int m_progAttempts = 0;
    int m_failRamCrcRemaining = 0;
    uint32_t m_bootPor = 0x00000002U;
    bool m_boardPowerOff = false;
    bool m_emmcMode = false;
    bool m_activeEmmc = false;
    bool m_emmcRestored = false;
    bool m_pauseSecondChunk = false;
    bool m_pauseEmmcBootChunk = false;
    bool m_paused = false;
    uint32_t m_pendingOff = 0;
    uint32_t m_pendingLen = 0;
};
} // namespace

class TestUiComponents : public QObject {
    Q_OBJECT
private slots:
    void testUartSanitizeSerialText()
    {
        QByteArray raw;
        raw.append('\0');
        raw.append("\x1b[32mXilinx Zynq MP FSBL\x1b[0m\r\n");
        raw.append("Boot\0OK\r\n", 9);

        const QString clean = UartMonitorWidget::sanitizeSerialText(raw);
        QCOMPARE(clean, QStringLiteral("Xilinx Zynq MP FSBL\nBootOK\n"));
    }

    void testStepChecklistTransitionsAndBoundsSafety()
    {
        QCOMPARE(FlashController::stepTitle(FlashStep::ConnectJtag), QStringLiteral("Connect JTAG"));
        QCOMPARE(FlashController::stepTitle(FlashStep::LoadAndRunFsbl), QStringLiteral("Load & Run FSBL"));
        StepChecklistWidget checklist;
        checklist.updateStep(0, StepStatus::Running, QStringLiteral("Connecting..."));
        checklist.updateStep(0, StepStatus::Done, QStringLiteral("OK"));
        checklist.updateStep(1, StepStatus::Failed, QStringLiteral("Error"));
        checklist.updateStep(-1, StepStatus::Done, QStringLiteral("Ignored"));
        checklist.updateStep(99, StepStatus::Failed, QStringLiteral("Ignored"));
        checklist.resetAll();
        QVERIFY(true);
    }

    void testZadigConfigGeneration()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString fakeExe = dir.filePath(QStringLiteral("zadig.exe"));
        QVERIFY(DriverHelper::ensureZadigConfig(fakeExe));

        QFile ini(dir.filePath(QStringLiteral("zadig.ini")));
        QVERIFY(ini.open(QIODevice::ReadOnly | QIODevice::Text));
        const QString text = QString::fromUtf8(ini.readAll());
        QVERIFY(text.contains(QLatin1String("list_all = true")));
        QVERIFY(text.contains(QLatin1String("default_driver = 0")));
    }

    void testMainWindowSimplifiedFlowAndFirmwareDetection()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        {
            QFile f(dir.filePath(QStringLiteral("BOOT.bin")));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(makeValidBootBin());
        }
        {
            QFile f(dir.filePath(QStringLiteral("fsbl.elf")));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(makeValidAarch64Elf());
        }

        applyVsCodeDarkPalette();
        MainWindow win;

        QVERIFY(win.isTestJtagEnabled());
        win.triggerUsbHotplugRefresh();

        DriverSetupDialog driverDlg(0x6011U, &win);
        QVERIFY(!driverDlg.windowTitle().isEmpty());

        const DriverProbeResult probe = DriverHelper::probeFtdiJtagDriver(0);
        if (probe.state != JtagDriverState::ReadyWinUsb) {
            QVERIFY(win.isDriverAlertVisible());
        }

        const QString pkgPath = dir.filePath(QStringLiteral("K26_Production_v2.4.flash"));
        QString pkgErr;
        QVERIFY2(FlashPackage::createPackageFromFolder(dir.path(), pkgPath, QByteArray(), QStringLiteral("2.4.0"), &pkgErr),
                 qPrintable(pkgErr));

        QVERIFY(win.loadFlashPackage(pkgPath, false));
        QCOMPARE(win.flashPackageDisplayName(), QStringLiteral("K26_Production_v2.4.flash"));
        const QString meta = win.flashPackageMetaText();
        QVERIFY2(meta.contains(QLatin1String("Size:")), qPrintable(meta));
        QVERIFY2(meta.contains(QLatin1String("Modified:")), qPrintable(meta));
        QVERIFY2(meta.contains(QLatin1String("MD5:")), qPrintable(meta));
        QVERIFY2(!meta.contains(QLatin1String("BOOT.bin")) && !meta.contains(QLatin1String("Temp")),
                 "Package UI must not leak temporary paths or raw internal files!");
        QVERIFY(win.isStartFlashEnabled());

        const QString shotPath = qEnvironmentVariable("K26_SCREENSHOT_OUT");
        if (!shotPath.isEmpty()) {
            win.show();
            QTest::qWait(200);
            win.grab().save(shotPath);
            win.hide();
        }

        const QString wrongPkgPath = dir.filePath(QStringLiteral("wrong_key.flash"));
        QVERIFY(FlashPackage::createPackageFromFolder(dir.path(), wrongPkgPath, QByteArray("OtherSecret#1"), QStringLiteral("1.0")));
        QVERIFY(!win.loadFlashPackage(wrongPkgPath, false));
        QVERIFY(!win.isStartFlashEnabled());
        QVERIFY(win.flashPackageDisplayName().isEmpty());

        const QString garbagePath = dir.filePath(QStringLiteral("not_a_flash.flash"));
        {
            QFile gf(garbagePath);
            QVERIFY(gf.open(QIODevice::WriteOnly));
            gf.write("random non-flash bytes 1234567890");
        }
        QVERIFY(!win.loadFlashPackage(garbagePath, false));
        QVERIFY(!win.isStartFlashEnabled());
    }

    void testEndToEndCompressedFlashVisualWalkthrough()
    {
        const QString outDir = qEnvironmentVariable("K26_E2E_VISUAL_DIR");
        if (outDir.isEmpty()) {
            QSKIP("Visual E2E walkthrough only runs when K26_E2E_VISUAL_DIR is set.");
        }
        QDir().mkpath(outDir);

        QTemporaryDir work;
        QVERIFY(work.isValid());
        const QString srcDir = work.filePath(QStringLiteral("fw_src"));
        QDir().mkpath(srcDir);

        /* Create a realistic 768 KB BOOT.bin (2 DDR4 chunks: 512 KB + 256 KB) + AArch64 fsbl.elf */
        const QByteArray bootData = makeValidBootBin(768 * 1024);
        const QByteArray fsblData = makeValidAarch64Elf();
        const QString bootPath = QDir(srcDir).filePath(QStringLiteral("BOOT.bin"));
        const QString fsblPath = QDir(srcDir).filePath(QStringLiteral("fsbl.elf"));
        const QString flasherPath = work.filePath(QStringLiteral("k26_qspi_flasher.elf"));
        {
            QFile f(bootPath); QVERIFY(f.open(QIODevice::WriteOnly)); f.write(bootData);
            QFile g(fsblPath); QVERIFY(g.open(QIODevice::WriteOnly)); g.write(fsblData);
            QFile h(flasherPath); QVERIFY(h.open(QIODevice::WriteOnly)); h.write("FAKE_FLASHER");
        }

        /* Pack compressed + AES-256-GCM encrypted .flash using REAL scripts/pack_flash.ps1 */
        const QString repoRoot = findRepoRoot();
        const QString packScript = QDir(repoRoot).filePath(QStringLiteral("scripts/pack_flash.ps1"));
        const QString validPkgPath = work.filePath(QStringLiteral("K26_KV260_Test_v1.0.flash"));
        {
            QProcess ps;
            ps.start(QStringLiteral("powershell"),
                     {QStringLiteral("-ExecutionPolicy"), QStringLiteral("Bypass"),
                      QStringLiteral("-File"), packScript,
                      QStringLiteral("-InputDir"), srcDir,
                      QStringLiteral("-OutputFile"), validPkgPath,
                      QStringLiteral("-Version"), QStringLiteral("1.0.0")});
            QVERIFY(ps.waitForFinished(30000));
            QCOMPARE(ps.exitCode(), 0);
        }

        /* Also pack a wrong-password .flash to verify rejection visually */
        const QString wrongPkgPath = work.filePath(QStringLiteral("WrongPassword_Test.flash"));
        {
            QProcess ps;
            ps.start(QStringLiteral("powershell"),
                     {QStringLiteral("-ExecutionPolicy"), QStringLiteral("Bypass"),
                      QStringLiteral("-File"), packScript,
                      QStringLiteral("-InputDir"), srcDir,
                      QStringLiteral("-OutputFile"), wrongPkgPath,
                      QStringLiteral("-Version"), QStringLiteral("9.9.9"),
                      QStringLiteral("-Password"), QStringLiteral("WrongSecret#999")});
            QVERIFY(ps.waitForFinished(30000));
            QCOMPARE(ps.exitCode(), 0);
        }

        GuiSimK26Server sim;
        sim.setFailRamCrcOnce(true);           /* Trigger real 1x JTAG chunk CRC auto-retry! */
        sim.setPauseOnSecondProgramChunk(true); /* Pause cleanly at chunk 2 to snap mid-flash UI */
        QVERIFY(sim.start());

        applyVsCodeDarkPalette();
        MainWindow win;
        win.setTestTclEndpoint(sim.port(), flasherPath, 20);
        win.show();
        QTest::qWait(200);

        auto snap = [&](const QString &name) {
            QTest::qWait(150);
            QVERIFY(win.grab().save(QDir(outDir).filePath(name)));
        };

        /* STEP 1: Reject wrong-password .flash package */
        QVERIFY(!win.loadFlashPackage(wrongPkgPath, false));
        QVERIFY(!win.isStartFlashEnabled());
        snap(QStringLiteral("e2e_01_wrong_key_rejected.png"));

        /* STEP 2: Load real compressed & encrypted K26_KV260_Test_v1.0.flash */
        QVERIFY(win.loadFlashPackage(validPkgPath, false));
        QVERIFY(win.isStartFlashEnabled());
        snap(QStringLiteral("e2e_02_package_loaded.png"));

        /* STEP 3: Run Quick Hardware Diagnostic (Test JTAG -> reads XCK26 IDCODE) */
        win.startTestJtagForTest();
        QTRY_VERIFY_WITH_TIMEOUT(!win.isOperationActive(), 5000);
        QVERIFY(win.resultBannerText().contains(QLatin1String("0x14724093")));
        snap(QStringLiteral("e2e_03_test_jtag_pass.png"));

        /* STEP 4: Full 8-step Flash at Offset 0x200000 — capture LIVE mid-flash progress + animated dots! */
        win.startOperationForTest(FlashOperationMode::FullFlash);
        QTRY_VERIFY_WITH_TIMEOUT(sim.isPausedAtMidFlash(), 8000);
        QTest::qWait(80);
        snap(QStringLiteral("e2e_04_flashing_in_progress.png"));
        QTest::qWait(220);
        snap(QStringLiteral("e2e_04b_flashing_dots_anim.png"));

        /* Resume chunk 2 -> complete Steps 6, 7 (Verify CRC32), 8 (Restore QSPI32) -> PASS! */
        sim.resumePausedChunk();
        QTRY_VERIFY_WITH_TIMEOUT(!win.isOperationActive(), 8000);
        QVERIFY2(win.resultBannerText().contains(QLatin1String("PASS")), qPrintable(win.resultBannerText()));
        QVERIFY(win.resultBannerText().contains(QLatin1String("0x200000")));

        /* Verify simulated QSPI memory at 0x200000 matches original 768 KB BOOT.bin byte-for-byte
         * AND KV260 Image Selector region 0x0..0x1FFFFF was NOT touched! */
        QCOMPARE(sim.flashContents().mid(0x00200000, bootData.size()), bootData);
        QCOMPARE(sim.flashContents().left(4096), QByteArray(4096, '\x5A'));

        /* STEP 5: Capture PASS screen with full Flash Log (showing retry + CRC32 MATCH + CSV history) */
        win.setDrawerTabIndex(1);
        snap(QStringLiteral("e2e_05_flash_pass_and_log.png"));

        /* STEP 6: Run Verify-Only Mode at Offset 0x200000 (skips Erase & Program) */
        sim.setPauseOnSecondProgramChunk(false);
        win.startOperationForTest(FlashOperationMode::VerifyOnly);
        QTRY_VERIFY_WITH_TIMEOUT(!win.isOperationActive(), 8000);
        QVERIFY2(win.resultBannerText().contains(QLatin1String("VERIFY-ONLY PASS")), qPrintable(win.resultBannerText()));
        QVERIFY(win.resultBannerText().contains(QLatin1String("0x200000")));
        win.setDrawerTabIndex(1);
        snap(QStringLiteral("e2e_06_verify_only_pass.png"));

        /* STEP 7: Run Erase-Only Mode (256 KB from Offset 0x200000; skips Program & Verify) */
        win.startOperationForTest(FlashOperationMode::EraseOnly, 256U * 1024U);
        QTRY_VERIFY_WITH_TIMEOUT(!win.isOperationActive(), 8000);
        QVERIFY2(win.resultBannerText().contains(QLatin1String("ERASE-ONLY PASS")), qPrintable(win.resultBannerText()));
        QVERIFY(win.resultBannerText().contains(QLatin1String("0x200000")));
        QCOMPARE(sim.flashContents().mid(0x00200000, 256 * 1024), QByteArray(256 * 1024, '\xFF'));
        QCOMPARE(sim.flashContents().left(4096), QByteArray(4096, '\x5A'));
        win.setDrawerTabIndex(1);
        snap(QStringLiteral("e2e_07_erase_only_pass.png"));

        /* Read generated daily CSV log if writable */
        QString csvContent;
        const QString csvFilePath = FlashHistoryLogger::dailyCsvFilePath();
        QFile csvFile(csvFilePath);
        if (csvFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
            csvContent = QString::fromUtf8(csvFile.readAll());
        }

        /* Write factual verification metadata summary alongside screenshots for the report */
        QFile metaOut(QDir(outDir).filePath(QStringLiteral("e2e_summary.txt")));
        if (metaOut.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
            QTextStream ts(&metaOut);
            ts << "PackageFile: K26_KV260_Test_v1.0.flash\n"
               << "PackageSizeBytes: " << QFileInfo(validPkgPath).size() << "\n"
               << "PackageMD5: " << FlashPackage::computeFileMd5(validPkgPath) << "\n"
               << "BootBinSizeBytes: " << bootData.size() << "\n"
               << "BootBinCRC32: 0x" << QString::number(FirmwareValidator::computeCrc32(bootData), 16).rightJustified(8, QLatin1Char('0')).toUpper() << "\n"
               << "BootBinMD5: " << FlashPackage::computeFileMd5(bootPath) << "\n"
               << "CsvFilePath: " << csvFilePath << "\n"
               << "=== DAILY CSV HISTORY ===\n"
               << csvContent << "\n"
               << "=== FULL FLASH LOG ===\n"
               << win.flashLogText() << "\n";
        }

        win.hide();
    }

    void testVsCodeFontConsistency()
    {
        MainWindow win;
        win.ensurePolished();
        QApplication::processEvents();

        /* Workbench UI uses VS Code Windows default 'Segoe UI' */
        QVERIFY(win.styleSheet().contains(QLatin1String("font-family: 'Segoe UI', sans-serif")));
        /* Terminal / Log QPlainTextEdit explicitly overrides to VS Code Windows default Consolas */
        QVERIFY(win.styleSheet().contains(QLatin1String("font-family: 'Consolas', 'Courier New', monospace")));

        /* Verify BOTH Flash Log and UART Console resolve to monospace Consolas even after QSS cascade */
        const auto textEdits = win.findChildren<QPlainTextEdit *>();
        QVERIFY(textEdits.size() >= 2);
        const bool isRealWindows = (QGuiApplication::platformName().compare(QLatin1String("windows"), Qt::CaseInsensitive) == 0);
        for (QPlainTextEdit *edit : textEdits) {
            edit->ensurePolished();
            const QFont appliedFont = edit->font();
            const QStringList fams = appliedFont.families();
            const QString joined = fams.isEmpty() ? appliedFont.family() : fams.join(QLatin1String(", "));
            QVERIFY2(joined.contains(QLatin1String("Consolas"), Qt::CaseInsensitive),
                     qPrintable(QStringLiteral("Expected Consolas in QPlainTextEdit font families, got '%1'").arg(joined)));
            QVERIFY2(!joined.contains(QLatin1String("Segoe UI"), Qt::CaseInsensitive),
                     qPrintable(QStringLiteral("QPlainTextEdit font was overridden by Segoe UI: '%1'").arg(joined)));
            if (isRealWindows) {
                const QFontInfo fi(appliedFont);
                QVERIFY2(fi.fixedPitch() && fi.family().contains(QLatin1String("Consolas"), Qt::CaseInsensitive),
                         qPrintable(QStringLiteral("Expected resolved Windows font Consolas (fixedPitch=1), got '%1' (fixedPitch=%2)")
                                        .arg(fi.family()).arg(fi.fixedPitch())));
            }
        }

        /* Verify UART Console widget & TX command line use Consolas */
        auto *uart = win.findChild<UartMonitorWidget *>();
        QVERIFY(uart != nullptr);
        auto *txEdit = uart->findChild<QLineEdit *>();
        QVERIFY(txEdit != nullptr);
        txEdit->ensurePolished();
        QVERIFY(txEdit->styleSheet().contains(QLatin1String("Consolas")));

        /* Verify Start Flash / Abort buttons use VS Code Title Case & primary blue (#0E639C) */
        auto *startBtn = win.findChild<QPushButton *>(QStringLiteral("startBtn"));
        auto *abortBtn = win.findChild<QPushButton *>(QStringLiteral("abortBtn"));
        QVERIFY(startBtn != nullptr);
        QVERIFY(abortBtn != nullptr);
        QCOMPARE(startBtn->text(), QStringLiteral("Start Flash"));
        QCOMPARE(abortBtn->text(), QStringLiteral("Abort"));
        QVERIFY(win.styleSheet().contains(QLatin1String("QPushButton#startBtn { background: #0E639C;")));

        /* Verify StepChecklistWidget uses high-contrast VS Code Dark+ colors:
         * - Done: #3794FF checkmark + #9CDCFE ice-blue text (10.3:1 AAA)
         * - Running: #E2C08D warm amber + animated dots (.  -> ..  -> ...)
         * - Failed: #F48771 errorForeground detail (AA)
         * - Skipped: #8E9299 readable muted gray (AA, no dim #6E7681) */
        StepChecklistWidget checklist;
        checklist.updateStep(0, StepStatus::Running, QStringLiteral("Working..."));
        checklist.updateStep(1, StepStatus::Done, QStringLiteral("Connected"));
        checklist.updateStep(2, StepStatus::Failed, QStringLiteral("Checksum error"));
        checklist.updateStep(3, StepStatus::Skipped, QStringLiteral("Skipped (Verify-Only mode)"));
        bool foundBlueCheckIcon = false;
        bool foundIceBlueDoneText = false;
        bool foundAmberRunning = false;
        bool foundReadableFailedDetail = false;
        bool foundReadableSkipped = false;
        QLabel *runningTimeLbl = nullptr;
        for (QLabel *lbl : checklist.findChildren<QLabel *>()) {
            QVERIFY2(!lbl->styleSheet().contains(QLatin1String("#89D185"), Qt::CaseInsensitive),
                     qPrintable(lbl->styleSheet()));
            QVERIFY2(!lbl->styleSheet().contains(QLatin1String("#4EC9B0"), Qt::CaseInsensitive),
                     qPrintable(lbl->styleSheet()));
            QVERIFY2(!lbl->styleSheet().contains(QLatin1String("#0098FF"), Qt::CaseInsensitive),
                     qPrintable(lbl->styleSheet()));
            QVERIFY2(!lbl->styleSheet().contains(QLatin1String("#6E7681"), Qt::CaseInsensitive),
                     qPrintable(lbl->styleSheet()));
            if (lbl->styleSheet().contains(QLatin1String("#3794FF"), Qt::CaseInsensitive)) {
                foundBlueCheckIcon = true;
            }
            if (lbl->styleSheet().contains(QLatin1String("#9CDCFE"), Qt::CaseInsensitive) &&
                lbl->text() == QLatin1String("Connected")) {
                foundIceBlueDoneText = true;
            }
            if (lbl->styleSheet().contains(QLatin1String("#E2C08D"), Qt::CaseInsensitive)) {
                foundAmberRunning = true;
                if (lbl->text() == QLatin1String(".  ")) {
                    runningTimeLbl = lbl;
                }
            }
            if (lbl->styleSheet().contains(QLatin1String("#F48771"), Qt::CaseInsensitive) &&
                lbl->text() == QLatin1String("Checksum error")) {
                foundReadableFailedDetail = true;
            }
            if (lbl->styleSheet().contains(QLatin1String("#8E9299"), Qt::CaseInsensitive) &&
                lbl->text().contains(QLatin1String("Skipped"))) {
                foundReadableSkipped = true;
            }
        }
        QVERIFY(foundBlueCheckIcon);
        QVERIFY(foundIceBlueDoneText);
        QVERIFY(foundAmberRunning);
        QVERIFY(foundReadableFailedDetail);
        QVERIFY(foundReadableSkipped);
        QVERIFY(runningTimeLbl != nullptr);

        /* Verify running dots advance automatically via QTimer */
        const QString initialDots = runningTimeLbl->text();
        QTRY_VERIFY_WITH_TIMEOUT(runningTimeLbl->text() != initialDots, 1500);
        QVERIFY(runningTimeLbl->text() == QLatin1String(".. ") || runningTimeLbl->text() == QLatin1String("..."));

        /* Completing the step stops animation and shows elapsed seconds */
        checklist.updateStep(0, StepStatus::Done, QStringLiteral("Finished"));
        QVERIFY(runningTimeLbl->text().endsWith(QLatin1String(" s")));

        /* Verify DriverSetupDialog explicitly applies Segoe UI */
        DriverSetupDialog dlg(0x6011);
        QVERIFY(dlg.styleSheet().contains(QLatin1String("font-family: 'Segoe UI', sans-serif")));
    }

    void testPortDropdownAutoRefreshAndJtagConnectLock()
    {
        applyVsCodeDarkPalette();
        MainWindow win;

        /* 1. Manual Refresh button must NOT exist in the connection bar */
        for (QPushButton *btn : win.findChildren<QPushButton *>()) {
            QVERIFY2(btn->text().compare(QLatin1String("Refresh"), Qt::CaseInsensitive) != 0,
                     "Manual Refresh button should be removed in favor of dropdown auto-refresh");
        }

        auto *connectBtn = win.findChild<QPushButton *>(QStringLiteral("connectBtn"));
        QVERIFY(connectBtn != nullptr);

        /* 2. Before connecting: COM/JTAG dropdown is enabled and auto-refreshes each time it is opened */
        QVERIFY(!win.isDeviceConnected());
        QVERIFY(win.isPortSelectorEnabled());
        QCOMPARE(win.portDropdownRefreshCount(), 0);

        win.openPortDropdownForTest();
        QCOMPARE(win.portDropdownRefreshCount(), 1);
        win.openPortDropdownForTest();
        QCOMPARE(win.portDropdownRefreshCount(), 2);

        /* 3. Once JTAG is connected: COM selector MUST be locked (disabled) and must NOT refresh/open */
        win.setJtagConnectedForTest(true, JtagDriverState::ReadyWinUsb);
        QVERIFY(win.isDeviceConnected());
        QVERIFY(!win.isPortSelectorEnabled());
        QVERIFY(!win.isDriverAlertVisible());
        QCOMPARE(connectBtn->text(), QStringLiteral("Disconnect"));
        QCOMPARE(connectBtn->property("connected").toBool(), true);
        QVERIFY(win.connectionStatusText().contains(QLatin1String("Connected")));

        const QString connShot = qEnvironmentVariable("K26_CONNECTED_SHOT_OUT");
        if (!connShot.isEmpty()) {
            win.show();
            QTest::qWait(200);
            win.grab().save(connShot);
            win.hide();
        }

        win.openPortDropdownForTest();
        QCOMPARE(win.portDropdownRefreshCount(), 2); /* Must NOT refresh while connected & locked */

        /* 4. Clicking Disconnect unlocks COM selector and restores dropdown auto-refresh */
        connectBtn->click();
        QVERIFY(!win.isDeviceConnected());
        QVERIFY(win.isPortSelectorEnabled());
        QCOMPARE(connectBtn->text(), QStringLiteral("Connect"));
        QCOMPARE(connectBtn->property("connected").toBool(), false);

        win.openPortDropdownForTest();
        QCOMPARE(win.portDropdownRefreshCount(), 3);
    }

    void testUnifiedAutoDetectPowerOffMismatchAndReconnect()
    {
        QTemporaryDir work;
        QVERIFY(work.isValid());
        const QString srcDir = work.filePath(QStringLiteral("src"));
        QDir().mkpath(srcDir);
        const QByteArray bootData = makeValidBootBin(128 * 1024);
        const QString qspiElf = work.filePath(QStringLiteral("k26_qspi_flasher.elf"));
        const QString emmcElf = work.filePath(QStringLiteral("k26_emmc_flasher.elf"));
        {
            QFile f(QDir(srcDir).filePath(QStringLiteral("BOOT.bin"))); QVERIFY(f.open(QIODevice::WriteOnly)); f.write(bootData);
            QFile g(QDir(srcDir).filePath(QStringLiteral("fsbl.elf"))); QVERIFY(g.open(QIODevice::WriteOnly)); g.write(makeValidAarch64Elf());
            QFile h(qspiElf); QVERIFY(h.open(QIODevice::WriteOnly)); h.write("FAKE_QSPI");
            QFile k(emmcElf); QVERIFY(k.open(QIODevice::WriteOnly)); k.write("FAKE_EMMC");
        }

        const QString qspiPkg = work.filePath(QStringLiteral("K26_QSPI_v1.0.flash"));
        const QString emmcPkg = work.filePath(QStringLiteral("K26_eMMC_v1.0.flash"));
        QVERIFY(FlashPackage::createPackageFromFolder(srcDir, qspiPkg, QByteArray(), QStringLiteral("1.0.0"), nullptr, FlashTargetMedia::Qspi));
        QVERIFY(FlashPackage::createPackageFromFolder(srcDir, emmcPkg, QByteArray(), QStringLiteral("1.0.0"), nullptr, FlashTargetMedia::Emmc));

        GuiSimK26Server sim;
        sim.setBoardPowerOff(true);
        QVERIFY(sim.start());

        applyVsCodeDarkPalette();
        MainWindow win;
        win.setSuppressPopupsForTest(true);
        win.setTestTclEndpoint(sim.port(), qspiElf, 15);
        win.setTestEmmcFlasherElf(emmcElf);

        /* 1. USB plugged, 12V Board Power OFF -> Connect must NOT lock Connected or show bogus Boot Mode */
        win.triggerConnectButtonForTest();
        QTRY_VERIFY_WITH_TIMEOUT(!win.isOperationActive(), 5000);
        QVERIFY(!win.isDeviceConnected());
        QVERIFY(!win.isBootModeDetected());
        QVERIFY(win.isBoardPowerOff());
        QVERIFY(win.isPortSelectorEnabled());
        QVERIFY2(win.connectionStatusText().contains(QLatin1String("Board Power OFF")), qPrintable(win.connectionStatusText()));
        QVERIFY2(win.resultBannerText().contains(QLatin1String("BOARD POWER OFF")), qPrintable(win.resultBannerText()));

        /* 2. Turn 12V Power ON (QSPI32 0x2) + Connect -> auto-detects QSPI32 & locks COM selector */
        sim.setBoardPowerOff(false);
        sim.setBootPor(0x00000002U);
        sim.setEmmcMode(false);
        win.triggerConnectButtonForTest();
        QTRY_VERIFY_WITH_TIMEOUT(!win.isOperationActive(), 5000);
        QVERIFY(win.isDeviceConnected());
        QVERIFY(win.isBootModeDetected());
        QCOMPARE(win.detectedBootMode(), DetectedBootMode::Qspi);
        QVERIFY(!win.isPortSelectorEnabled());
        QVERIFY2(win.connectionStatusText().contains(QLatin1String("QSPI32 (0x2)")), qPrintable(win.connectionStatusText()));

        /* 3. Disconnect wipes Boot Mode cache -> swap to eMMC board (0x6) -> Connect re-detects eMMC! */
        win.triggerConnectButtonForTest();
        QVERIFY(!win.isDeviceConnected());
        QVERIFY(!win.isBootModeDetected());
        QCOMPARE(win.detectedBootMode(), DetectedBootMode::Unknown);
        QVERIFY(win.isPortSelectorEnabled());

        sim.setBootPor(0x00000006U);
        sim.setEmmcMode(true);
        win.triggerConnectButtonForTest();
        QTRY_VERIFY_WITH_TIMEOUT(!win.isOperationActive(), 5000);
        QVERIFY(win.isDeviceConnected());
        QVERIFY(win.isBootModeDetected());
        QCOMPARE(win.detectedBootMode(), DetectedBootMode::Emmc);
        QVERIFY2(win.connectionStatusText().contains(QLatin1String("eMMC (0x6)")), qPrintable(win.connectionStatusText()));

        /* 4. Selecting wrong QSPI .flash on eMMC board must NOT warn yet; clicking Start Flash MUST block! */
        QVERIFY(win.loadFlashPackage(qspiPkg, false));
        QVERIFY(!win.resultBannerText().contains(QLatin1String("MISMATCH")));
        QVERIFY(win.isStartFlashEnabled());

        win.triggerStartFlashButtonForTest();
        QVERIFY(!win.isOperationActive());
        QVERIFY2(win.resultBannerText().contains(QLatin1String("BOOT MODE MISMATCH")), qPrintable(win.resultBannerText()));

        /* 5. Load matching eMMC .flash -> Full Flash, Verify-Only, and Erase-Only PASS! */
        QVERIFY(win.loadFlashPackage(emmcPkg, false));
        win.triggerStartFlashButtonForTest();
        QTRY_VERIFY_WITH_TIMEOUT(!win.isOperationActive(), 8000);
        QVERIFY2(win.resultBannerText().contains(QLatin1String("PASS")), qPrintable(win.resultBannerText()));
        QVERIFY(win.resultBannerText().contains(QLatin1String("LBA 3144")));
        QVERIFY(sim.emmcRestored());

        win.startOperationForTest(FlashOperationMode::VerifyOnly);
        QTRY_VERIFY_WITH_TIMEOUT(!win.isOperationActive(), 8000);
        QVERIFY2(win.resultBannerText().contains(QLatin1String("VERIFY-ONLY PASS")), qPrintable(win.resultBannerText()));

        win.startEmmcEraseForTest(4096U);
        QTRY_VERIFY_WITH_TIMEOUT(!win.isOperationActive(), 8000);
        QVERIFY2(win.resultBannerText().contains(QLatin1String("ERASE-ONLY PASS")), qPrintable(win.resultBannerText()));
    }

    void testUnifiedQspiEmmcVisualWalkthrough()
    {
        const QString outDir = qEnvironmentVariable("K26_UNIFIED_VISUAL_DIR");
        if (outDir.isEmpty()) {
            QSKIP("Unified QSPI/eMMC 9-screenshot visual walkthrough only runs when K26_UNIFIED_VISUAL_DIR is set.");
        }
        QDir().mkpath(outDir);

        QTemporaryDir work;
        QVERIFY(work.isValid());
        const QString srcDir = work.filePath(QStringLiteral("fw_src"));
        QDir().mkpath(srcDir);

        const QByteArray bootData = makeValidBootBin(768 * 1024); /* 768 KB = 2 DDR4 chunks (512 KB + 256 KB) */
        const QByteArray fsblData = makeValidAarch64Elf();
        const QString qspiElfPath = work.filePath(QStringLiteral("k26_qspi_flasher.elf"));
        const QString emmcElfPath = work.filePath(QStringLiteral("k26_emmc_flasher.elf"));
        {
            QFile f(QDir(srcDir).filePath(QStringLiteral("BOOT.bin"))); QVERIFY(f.open(QIODevice::WriteOnly)); f.write(bootData);
            QFile g(QDir(srcDir).filePath(QStringLiteral("fsbl.elf"))); QVERIFY(g.open(QIODevice::WriteOnly)); g.write(fsblData);
            QFile h(qspiElfPath); QVERIFY(h.open(QIODevice::WriteOnly)); h.write("FAKE_QSPI_FLASHER");
            QFile k(emmcElfPath); QVERIFY(k.open(QIODevice::WriteOnly)); k.write("FAKE_EMMC_FLASHER");
        }

        const QString repoRoot = findRepoRoot();
        const QString packScript = QDir(repoRoot).filePath(QStringLiteral("scripts/pack_flash.ps1"));
        const QString qspiPkgPath = work.filePath(QStringLiteral("K26_KV260_QSPI_v1.0.flash"));
        const QString emmcPkgPath = work.filePath(QStringLiteral("K26_Prod_eMMC_v2.0.flash"));

        for (const auto &spec : QList<QPair<QString, QString>>{
                 {qspiPkgPath, QStringLiteral("qspi")},
                 {emmcPkgPath, QStringLiteral("emmc")}}) {
            QProcess ps;
            ps.start(QStringLiteral("powershell"),
                     {QStringLiteral("-ExecutionPolicy"), QStringLiteral("Bypass"),
                      QStringLiteral("-File"), packScript,
                      QStringLiteral("-InputDir"), srcDir,
                      QStringLiteral("-OutputFile"), spec.first,
                      QStringLiteral("-Version"), (spec.second == QLatin1String("emmc")) ? QStringLiteral("2.0.0") : QStringLiteral("1.0.0"),
                      QStringLiteral("-Target"), spec.second});
            QVERIFY(ps.waitForFinished(30000));
            QCOMPARE(ps.exitCode(), 0);
        }

        GuiSimK26Server sim;
        sim.setBoardPowerOff(true);
        QVERIFY(sim.start());

        applyVsCodeDarkPalette();
        MainWindow win;
        win.setSuppressPopupsForTest(true);
        win.setTestTclEndpoint(sim.port(), qspiElfPath, 20);
        win.setTestEmmcFlasherElf(emmcElfPath);
        win.resize(1060, 960);
        win.show();
        QTest::qWait(220);

        auto snap = [&](const QString &name) {
            QTest::qWait(160);
            QVERIFY(win.grab().save(QDir(outDir).filePath(name)));
        };

        /* Shot 1: USB plugged, 12V board power OFF (K26_BOARD_POWER_OFF) on Connect */
        win.setDrawerTabIndex(1);
        win.triggerConnectButtonForTest();
        QTRY_VERIFY_WITH_TIMEOUT(!win.isOperationActive(), 5000);
        QVERIFY(!win.isDeviceConnected());
        QVERIFY(win.isBoardPowerOff());
        snap(QStringLiteral("unified_v2_01_power_off.png"));

        /* Shot 2: Power ON + Connect on QSPI board -> auto-detect Boot Mode: QSPI32 (0x2) + COM locked */
        sim.setBoardPowerOff(false);
        sim.setBootPor(0x00000002U);
        sim.setEmmcMode(false);
        win.triggerConnectButtonForTest();
        QTRY_VERIFY_WITH_TIMEOUT(!win.isOperationActive(), 5000);
        QVERIFY(win.isDeviceConnected());
        QCOMPARE(win.detectedBootMode(), DetectedBootMode::Qspi);
        snap(QStringLiteral("unified_v2_02_qspi_connected.png"));

        /* Shot 3: Load QSPI .flash + Flash QSPI PASS (proving QSPI flow untouched) */
        QVERIFY(win.loadFlashPackage(qspiPkgPath, false));
        win.triggerStartFlashButtonForTest();
        QTRY_VERIFY_WITH_TIMEOUT(!win.isOperationActive(), 8000);
        QVERIFY(win.resultBannerText().contains(QLatin1String("PASS")));
        win.setDrawerTabIndex(1);
        snap(QStringLiteral("unified_v2_03_qspi_flash_pass.png"));

        /* Shot 4: Disconnect (wipe Boot Mode cache & stale QSPI checklist) -> swap to eMMC board (0x6) -> Connect -> re-detect eMMC (0x6) */
        win.triggerConnectButtonForTest();
        QVERIFY(!win.isBootModeDetected());
        sim.setBootPor(0x00000006U);
        sim.setEmmcMode(true);
        win.triggerConnectButtonForTest();
        QTRY_VERIFY_WITH_TIMEOUT(!win.isOperationActive(), 5000);
        QCOMPARE(win.detectedBootMode(), DetectedBootMode::Emmc);
        snap(QStringLiteral("unified_v2_04_emmc_reconnected.png"));

        /* Shot 5: On eMMC board with wrong QSPI .flash selected -> Start Flash blocked with mismatch warning */
        QVERIFY(!win.resultBannerText().contains(QLatin1String("MISMATCH")));
        win.triggerStartFlashButtonForTest();
        QVERIFY(!win.isOperationActive());
        QVERIFY(win.resultBannerText().contains(QLatin1String("BOOT MODE MISMATCH")));
        win.setDrawerTabIndex(1);
        snap(QStringLiteral("unified_v2_05_mismatch_blocked.png"));

        /* Shot 6: Load matching eMMC .flash -> mid-flash eMMC progress (animated dots + #9CDCFE Done steps) */
        QVERIFY(win.loadFlashPackage(emmcPkgPath, false));
        sim.setFailRamCrcOnce(true);
        sim.setPauseOnEmmcBootChunk(true);
        win.triggerStartFlashButtonForTest();
        QTRY_VERIFY_WITH_TIMEOUT(sim.isPausedAtMidFlash(), 8000);
        QTest::qWait(320); /* Allow animated dots timer to advance visibly */
        win.setDrawerTabIndex(1);
        snap(QStringLiteral("unified_v2_06_emmc_flashing.png"));

        /* Shot 7: Resume eMMC flash -> PASS + Flash Log showing 15.8 GB (14.7 GiB) eMMC, EXT_CSD[179]=0x00, FAT32, LBA 3144, CRC32 MATCH, 0x6100 */
        sim.resumePausedChunk();
        QTRY_VERIFY_WITH_TIMEOUT(!win.isOperationActive(), 8000);
        QVERIFY(win.resultBannerText().contains(QLatin1String("PASS")));
        win.setDrawerTabIndex(1);
        snap(QStringLiteral("unified_v2_07_emmc_flash_pass.png"));

        /* Shot 8: Tools -> Verify eMMC Only (CRC32) PASS */
        sim.setPauseOnEmmcBootChunk(false);
        win.startOperationForTest(FlashOperationMode::VerifyOnly);
        QTRY_VERIFY_WITH_TIMEOUT(!win.isOperationActive(), 8000);
        QVERIFY(win.resultBannerText().contains(QLatin1String("VERIFY-ONLY PASS")));
        win.setDrawerTabIndex(1);
        snap(QStringLiteral("unified_v2_08_emmc_verify_pass.png"));

        /* Shot 9: Tools -> Erase eMMC... PASS */
        win.startEmmcEraseForTest(131072U); /* 64 MB quick erase */
        QTRY_VERIFY_WITH_TIMEOUT(!win.isOperationActive(), 8000);
        QVERIFY(win.resultBannerText().contains(QLatin1String("ERASE-ONLY PASS")));
        win.setDrawerTabIndex(1);
        snap(QStringLiteral("unified_v2_09_emmc_erase_pass.png"));

        /* Persist factual walkthrough summary for visual report */
        QFile metaOut(QDir(outDir).filePath(QStringLiteral("unified_e2e_summary.txt")));
        if (metaOut.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
            QTextStream ts(&metaOut);
            ts << "QspiPackage: K26_KV260_QSPI_v1.0.flash (" << QFileInfo(qspiPkgPath).size() << " B, MD5="
               << FlashPackage::computeFileMd5(qspiPkgPath) << ")\n"
               << "EmmcPackage: K26_Prod_eMMC_v2.0.flash (" << QFileInfo(emmcPkgPath).size() << " B, MD5="
               << FlashPackage::computeFileMd5(emmcPkgPath) << ")\n"
               << "BootBinCRC32: 0x" << QString::number(FirmwareValidator::computeCrc32(bootData), 16).rightJustified(8, QLatin1Char('0')).toUpper() << "\n"
               << "=== FULL FLASH LOG ===\n"
               << win.flashLogText() << "\n";
        }

        win.hide();
    }
};

QTEST_MAIN(TestUiComponents)
#include "test_ui_components.moc"
