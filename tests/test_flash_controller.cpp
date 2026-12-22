#include <QtTest>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QFile>
#include <QThread>

#include "core/DriverHelper.h"
#include "core/FirmwareValidator.h"
#include "core/FlashController.h"
#include "core/FlashHistoryLogger.h"
#include "core/FlashPackage.h"
#include "core/FtdiProfile.h"
#include "core/SystemGuard.h"
#include "mailbox.h"

class SimulatedK26OpenOcdServer : public QObject {
    Q_OBJECT
public:
    explicit SimulatedK26OpenOcdServer(QObject *parent = nullptr)
        : QObject(parent)
        , m_server(new QTcpServer(this))
        , m_qspiFlash(4 * 1024 * 1024, '\xFF') /* 4 MB: covers 0x000000..0x1FFFFF + 0x200000..0x3FFFFF */
    {
        connect(m_server, &QTcpServer::newConnection, this, &SimulatedK26OpenOcdServer::onNewConn);
    }

    bool start() { return m_server->listen(QHostAddress::LocalHost, 0); }
    quint16 port() const { return m_server->serverPort(); }
    void setCorruptVerify(bool corrupt) { m_corruptVerify = corrupt; }
    void setCorruptRamCrc(bool corrupt) { m_corruptRamCrc = corrupt; }
    void setFailRamCrcCount(int failCount) { m_failRamCrcRemaining = failCount; }
    void setFailJtagProbe(bool fail) { m_failJtagProbe = fail; }
    void setDdrOk(bool ok) { m_ddrOk = ok; }
    void setHangFsbl(bool hang) { m_hangFsbl = hang; }
    const QByteArray &flashContents() const { return m_qspiFlash; }
    QByteArray &mutableFlashContents() { return m_qspiFlash; }
    bool qspiRestored() const { return m_qspiRestored; }
    int programChunkCount() const { return m_programChunkCount; }
    int eraseCallCount() const { return m_eraseCallCount; }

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
            if (m_failJtagProbe) {
                return QStringLiteral("ERR: k26_probe_jtag: TAP uscale.ps not responding");
            }
            return QStringLiteral("OK idcode=0x14724093 csu_id=0x14724093 boot_por=0x00000002");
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
            if (m_hangFsbl) return QStringLiteral("0x00000000");
            return (m_fsblPolls >= 2) ? QStringLiteral("0x00000003") : QStringLiteral("0x00000000");
        }
        if (cmd.startsWith(QLatin1String("k26_load_and_run_flasher"))) {
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_MAGIC] = K26_MAILBOX_MAGIC;
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_STATUS] = K26_ST_IDLE;
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_DOORBELL] = 0U;
            return QStringLiteral("OK");
        }
        if (cmd.startsWith(QLatin1String("k26_load_chunk"))) {
            const int openBrace = cmd.indexOf(QLatin1Char('{'));
            const int closeBrace = cmd.indexOf(QLatin1Char('}'));
            if (openBrace >= 0 && closeBrace > openBrace) {
                const QString binPath = cmd.mid(openBrace + 1, closeBrace - openBrace - 1);
                QFile f(binPath);
                if (f.open(QIODevice::ReadOnly)) {
                    m_stagingRam = f.readAll();
                }
            }
            return QStringLiteral("OK");
        }
        if (cmd == QLatin1String("k26_restore_qspi_boot")) {
            m_qspiRestored = true;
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

    void executeMailboxCommand()
    {
        const uint32_t cmd = m_regs.value(K26_MAILBOX_ADDR + K26_MB_OFF_COMMAND, 0U);
        const uint32_t off = m_regs.value(K26_MAILBOX_ADDR + K26_MB_OFF_FLASH_OFFSET, 0U);
        const uint32_t len = m_regs.value(K26_MAILBOX_ADDR + K26_MB_OFF_LENGTH, 0U);
        const uint32_t expCrc = m_regs.value(K26_MAILBOX_ADDR + K26_MB_OFF_EXPECTED_CRC32, 0U);

        m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_ERROR_CODE] = K26_ERR_NONE;
        if (cmd == K26_CMD_INIT) {
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_JEDEC_ID] = 0x0020BB20U;
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_FLASH_SIZE] = 64U * 1024U * 1024U;
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_DDR_OK] = m_ddrOk ? 1U : 0U;
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_STATUS] = K26_ST_OK;
        } else if (cmd == K26_CMD_ERASE) {
            ++m_eraseCallCount;
            for (uint32_t i = 0; i < len && (off + i) < static_cast<uint32_t>(m_qspiFlash.size()); ++i) {
                m_qspiFlash[static_cast<int>(off + i)] = '\xFF';
            }
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_PROGRESS_BYTES] = len;
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_STATUS] = K26_ST_OK;
        } else if (cmd == K26_CMD_PROGRAM) {
            ++m_programChunkCount;
            uint32_t ramCrc = FirmwareValidator::computeCrc32(m_stagingRam.left(static_cast<int>(len)));
            bool injectCrcFail = m_corruptRamCrc;
            if (m_failRamCrcRemaining > 0) {
                --m_failRamCrcRemaining;
                injectCrcFail = true;
            }
            if (injectCrcFail) ramCrc ^= 0xFFU;
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_RESULT_CRC32] = ramCrc;
            if (expCrc != 0U && ramCrc != expCrc) {
                m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_ERROR_CODE] = K26_ERR_RAM_CRC_MISMATCH;
                m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_STATUS] = K26_ST_ERROR;
            } else {
                for (uint32_t i = 0; i < len; ++i) {
                    m_qspiFlash[static_cast<int>(off + i)] = m_stagingRam[static_cast<int>(i)];
                }
                m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_PROGRESS_BYTES] = len;
                m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_STATUS] = K26_ST_OK;
            }
        } else if (cmd == K26_CMD_VERIFY) {
            const QByteArray slice = m_qspiFlash.mid(static_cast<int>(off), static_cast<int>(len));
            uint32_t crc = FirmwareValidator::computeCrc32(slice);
            if (m_corruptVerify) crc ^= 0x00000001U;
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_RESULT_CRC32] = crc;
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_PROGRESS_BYTES] = len;
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_STATUS] = K26_ST_OK;
        } else {
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_ERROR_CODE] = K26_ERR_UNKNOWN_CMD;
            m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_STATUS] = K26_ST_ERROR;
        }

        m_regs[K26_MAILBOX_ADDR + K26_MB_OFF_DOORBELL] = 0U;
    }

    QTcpServer *m_server = nullptr;
    QByteArray m_buf;
    QByteArray m_stagingRam;
    QByteArray m_qspiFlash;
    QHash<uint32_t, uint32_t> m_regs;
    int m_fsblPolls = 0;
    int m_programChunkCount = 0;
    int m_eraseCallCount = 0;
    int m_failRamCrcRemaining = 0;
    bool m_corruptVerify = false;
    bool m_corruptRamCrc = false;
    bool m_failJtagProbe = false;
    bool m_ddrOk = true;
    bool m_hangFsbl = false;
    bool m_qspiRestored = false;
};

class TestFlashController : public QObject {
    Q_OBJECT
private:
    bool runJob(FlashJobConfig job, QString *outSummary, int abortAfterMs = -1,
                QStringList *outLogs = nullptr, FlashHistoryEntry *outHistory = nullptr,
                QHash<int, int> *outFinalSteps = nullptr, QString *outAuditedTempDir = nullptr)
    {
        QThread workerThread;
        FlashController ctrl;
        ctrl.moveToThread(&workerThread);
        workerThread.start();

        bool finished = false;
        bool success = false;
        QEventLoop loop;
        connect(&ctrl, &FlashController::stepUpdated, this, [&](int idx, int st, const QString &) {
            if (outFinalSteps) (*outFinalSteps)[idx] = st;
        });
        connect(&ctrl, &FlashController::logMessage, this, [&](const QString &line, bool) {
            if (outLogs) outLogs->append(line);
        });
        connect(&ctrl, &FlashController::flashHistoryReady, this, [&](const FlashHistoryEntry &rec) {
            if (outHistory) *outHistory = rec;
        });
        connect(&ctrl, &FlashController::flashFinished, this, [&](bool ok, const QString &msg) {
            finished = true;
            success = ok;
            if (outSummary) *outSummary = msg;
            loop.quit();
        });

        if (abortAfterMs >= 0) {
            QTimer::singleShot(abortAfterMs, this, [&]() { ctrl.requestAbort(); });
        }

        qRegisterMetaType<FlashJobConfig>("FlashJobConfig");
        qRegisterMetaType<FlashHistoryEntry>("FlashHistoryEntry");
        QMetaObject::invokeMethod(&ctrl, "startFlashing", Qt::QueuedConnection, Q_ARG(FlashJobConfig, job));
        QTimer::singleShot(10000, &loop, &QEventLoop::quit);
        loop.exec();

        if (outAuditedTempDir) {
            *outAuditedTempDir = ctrl.lastPackageTempDirForAudit();
        }
        workerThread.quit();
        workerThread.wait();
        return finished && success;
    }

private slots:
    void testFtdiProfileAutoDetectResolution()
    {
        FtdiProfileConfig cfg;
        cfg.preset = FtdiPreset::Auto;
        QVERIFY(cfg.resolveInterfaceCfgPath(QStringLiteral("/scripts"), 0x6011U).endsWith(QLatin1String("interface_kv260_ft4232h.cfg")));
        QVERIFY(cfg.resolveInterfaceCfgPath(QStringLiteral("/scripts"), 0x6010U).endsWith(QLatin1String("interface_ft2232h.cfg")));
        cfg.preset = FtdiPreset::CustomCfg;
        cfg.customCfgPath = QStringLiteral("C:/custom/my.cfg");
        QCOMPARE(cfg.resolveInterfaceCfgPath(QStringLiteral("/scripts")), QStringLiteral("C:/custom/my.cfg"));
    }

    void testFull8StepFlashDdrModeSuccess()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        QByteArray bootData(700 * 1024, '\0');
        for (int i = 0; i < bootData.size(); ++i) bootData[i] = static_cast<char>((i * 31 + 7) & 0xFF);
        bootData[0x24] = 'X'; bootData[0x25] = 'L'; bootData[0x26] = 'N'; bootData[0x27] = 'X';

        const QString bootPath = dir.filePath(QStringLiteral("BOOT.bin"));
        const QString fsblPath = dir.filePath(QStringLiteral("fsbl.elf"));
        const QString flasherPath = dir.filePath(QStringLiteral("k26_qspi_flasher.elf"));
        {
            QFile f(bootPath); QVERIFY(f.open(QIODevice::WriteOnly)); f.write(bootData);
            QFile g(fsblPath); QVERIFY(g.open(QIODevice::WriteOnly)); g.write("FAKE_FSBL");
            QFile h(flasherPath); QVERIFY(h.open(QIODevice::WriteOnly)); h.write("FAKE_FLASHER");
        }

        SimulatedK26OpenOcdServer sim;
        /* Plant sentinel in 0x000000..0x1FFFFF to prove KV260 Image Selector region is untouched */
        for (int i = 0; i < 4096; ++i) sim.mutableFlashContents()[i] = '\x5A';
        QVERIFY(sim.start());

        FlashJobConfig job;
        QCOMPARE(job.flashOffset, 0x00200000U);
        job.bootBinPath = bootPath;
        job.fsblElfPath = fsblPath;
        job.bootBinSize = bootData.size();
        job.bootBinCrc32 = FirmwareValidator::computeCrc32(bootData);
        job.useExternalTclEndpoint = true;
        job.externalTclPort = sim.port();
        job.flasherElfOverride = flasherPath;
        job.pollIntervalMs = 10;

        QString summary;
        QVERIFY2(runJob(job, &summary), qPrintable(summary));
        QVERIFY(summary.contains(QLatin1String("0x200000")));
        QVERIFY(sim.qspiRestored());
        QCOMPARE(sim.programChunkCount(), 2); /* 512 KB + 188 KB */
        QCOMPARE(sim.flashContents().mid(0x00200000, bootData.size()), bootData);
        QCOMPARE(sim.flashContents().left(4096), QByteArray(4096, '\x5A'));
    }

    void testOcmFallback64KbChunkingSuccess()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QByteArray bootData(150 * 1024, '\x3C');
        const QString bootPath = dir.filePath(QStringLiteral("BOOT.bin"));
        const QString fsblPath = dir.filePath(QStringLiteral("fsbl.elf"));
        const QString flasherPath = dir.filePath(QStringLiteral("k26_qspi_flasher.elf"));
        {
            QFile f(bootPath); QVERIFY(f.open(QIODevice::WriteOnly)); f.write(bootData);
            QFile g(fsblPath); QVERIFY(g.open(QIODevice::WriteOnly)); g.write("FAKE");
            QFile h(flasherPath); QVERIFY(h.open(QIODevice::WriteOnly)); h.write("FAKE");
        }

        SimulatedK26OpenOcdServer sim;
        sim.setDdrOk(false);
        QVERIFY(sim.start());

        FlashJobConfig job;
        job.bootBinPath = bootPath;
        job.fsblElfPath = fsblPath;
        job.bootBinSize = bootData.size();
        job.bootBinCrc32 = FirmwareValidator::computeCrc32(bootData);
        job.useExternalTclEndpoint = true;
        job.externalTclPort = sim.port();
        job.flasherElfOverride = flasherPath;
        job.pollIntervalMs = 10;

        QString summary;
        QVERIFY2(runJob(job, &summary), qPrintable(summary));
        QCOMPARE(sim.programChunkCount(), 3); /* 64 + 64 + 22 KB */
        QCOMPARE(sim.flashContents().mid(0x00200000, bootData.size()), bootData);
    }

    void testErrorPathsCrcRamFsblTimeoutAndZeroSize()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QByteArray bootData(128 * 1024, '\xA5');
        const QString bootPath = dir.filePath(QStringLiteral("BOOT.bin"));
        const QString fsblPath = dir.filePath(QStringLiteral("fsbl.elf"));
        const QString flasherPath = dir.filePath(QStringLiteral("k26_qspi_flasher.elf"));
        {
            QFile f(bootPath); QVERIFY(f.open(QIODevice::WriteOnly)); f.write(bootData);
            QFile g(fsblPath); QVERIFY(g.open(QIODevice::WriteOnly)); g.write("FAKE");
            QFile h(flasherPath); QVERIFY(h.open(QIODevice::WriteOnly)); h.write("FAKE");
        }

        /* 1. Flash verify CRC mismatch */
        {
            SimulatedK26OpenOcdServer sim;
            sim.setCorruptVerify(true);
            QVERIFY(sim.start());
            FlashJobConfig job;
            job.bootBinPath = bootPath; job.fsblElfPath = fsblPath;
            job.bootBinSize = bootData.size(); job.bootBinCrc32 = FirmwareValidator::computeCrc32(bootData);
            job.useExternalTclEndpoint = true; job.externalTclPort = sim.port();
            job.flasherElfOverride = flasherPath; job.pollIntervalMs = 10;
            QString summary;
            QVERIFY(!runJob(job, &summary));
            QVERIFY2(summary.contains(QLatin1String("CRC32 mismatch")), qPrintable(summary));
        }

        /* 2. RAM chunk CRC mismatch during JTAG load */
        {
            SimulatedK26OpenOcdServer sim;
            sim.setCorruptRamCrc(true);
            QVERIFY(sim.start());
            FlashJobConfig job;
            job.bootBinPath = bootPath; job.fsblElfPath = fsblPath;
            job.bootBinSize = bootData.size(); job.bootBinCrc32 = FirmwareValidator::computeCrc32(bootData);
            job.useExternalTclEndpoint = true; job.externalTclPort = sim.port();
            job.flasherElfOverride = flasherPath; job.pollIntervalMs = 10;
            QString summary;
            QVERIFY(!runJob(job, &summary));
            QVERIFY2(summary.contains(QLatin1String("RAM chunk CRC32 mismatch")), qPrintable(summary));
        }

        /* 3. FSBL completion timeout */
        {
            SimulatedK26OpenOcdServer sim;
            sim.setHangFsbl(true);
            QVERIFY(sim.start());
            FlashJobConfig job;
            job.bootBinPath = bootPath; job.fsblElfPath = fsblPath;
            job.bootBinSize = bootData.size(); job.bootBinCrc32 = FirmwareValidator::computeCrc32(bootData);
            job.useExternalTclEndpoint = true; job.externalTclPort = sim.port();
            job.flasherElfOverride = flasherPath; job.fsblTimeoutMs = 120; job.pollIntervalMs = 15;
            QString summary;
            QVERIFY(!runJob(job, &summary));
            QVERIFY2(summary.contains(QLatin1String("Timed out")), qPrintable(summary));
        }

        /* 4. Zero-size BOOT.bin rejected up front */
        {
            FlashJobConfig job;
            job.bootBinSize = 0;
            QString summary;
            QVERIFY(!runJob(job, &summary));
            QVERIFY2(summary.contains(QLatin1String("Invalid BOOT.bin size")), qPrintable(summary));
        }
    }

    void testRamCrcMismatchAutoRetrySuccessAndExhaustion()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QByteArray bootData(128 * 1024, '\0');
        for (int i = 0; i < bootData.size(); ++i) bootData[i] = static_cast<char>((i * 17 + 5) & 0xFF);
        const QString bootPath = dir.filePath(QStringLiteral("BOOT.bin"));
        const QString fsblPath = dir.filePath(QStringLiteral("fsbl.elf"));
        const QString flasherPath = dir.filePath(QStringLiteral("k26_qspi_flasher.elf"));
        {
            QFile f(bootPath); QVERIFY(f.open(QIODevice::WriteOnly)); f.write(bootData);
            QFile g(fsblPath); QVERIFY(g.open(QIODevice::WriteOnly)); g.write("FAKE");
            QFile h(flasherPath); QVERIFY(h.open(QIODevice::WriteOnly)); h.write("FAKE");
        }

        /* 1. Transient JTAG noise: 2 RAM CRC failures -> auto-retries twice and PASSES on 3rd attempt */
        {
            SimulatedK26OpenOcdServer sim;
            sim.setFailRamCrcCount(2);
            QVERIFY(sim.start());

            FlashJobConfig job;
            job.bootBinPath = bootPath; job.fsblElfPath = fsblPath;
            job.bootBinSize = bootData.size(); job.bootBinCrc32 = FirmwareValidator::computeCrc32(bootData);
            job.useExternalTclEndpoint = true; job.externalTclPort = sim.port();
            job.flasherElfOverride = flasherPath; job.pollIntervalMs = 10;

            QString summary;
            QStringList logs;
            FlashHistoryEntry hist;
            QVERIFY2(runJob(job, &summary, -1, &logs, &hist), qPrintable(summary));
            QCOMPARE(sim.programChunkCount(), 3); /* 1 initial fail + 1 retry fail + 1 retry pass */
            QCOMPARE(sim.flashContents().mid(0x00200000, bootData.size()), bootData);
            QVERIFY(logs.join(QLatin1Char('\n')).contains(QLatin1String("retrying chunk (1/2)")));
            QVERIFY(logs.join(QLatin1Char('\n')).contains(QLatin1String("retrying chunk (2/2)")));
            QVERIFY(hist.success);
            QCOMPARE(hist.jedecId, QStringLiteral("0x20BB20"));
            QCOMPARE(hist.bootBinCrc32, job.bootBinCrc32);
        }

        /* 2. Persistent JTAG noise: 3 RAM CRC failures -> exhausts max 2 retries and FAILS */
        {
            SimulatedK26OpenOcdServer sim;
            sim.setFailRamCrcCount(3);
            QVERIFY(sim.start());

            FlashJobConfig job;
            job.bootBinPath = bootPath; job.fsblElfPath = fsblPath;
            job.bootBinSize = bootData.size(); job.bootBinCrc32 = FirmwareValidator::computeCrc32(bootData);
            job.useExternalTclEndpoint = true; job.externalTclPort = sim.port();
            job.flasherElfOverride = flasherPath; job.pollIntervalMs = 10;

            QString summary;
            FlashHistoryEntry hist;
            QVERIFY(!runJob(job, &summary, -1, nullptr, &hist));
            QCOMPARE(sim.programChunkCount(), 3); /* 1 initial + 2 retries = 3 total attempts */
            QVERIFY(summary.contains(QLatin1String("RAM chunk CRC32 mismatch")));
            QVERIFY(!hist.success);
        }
    }

    void testJtagDiagnosticPassAndFail()
    {
        auto runJtagTest = [&](SimulatedK26OpenOcdServer &sim, bool *outOk, QString *outId, QString *outDetail) {
            QThread workerThread;
            FlashController ctrl;
            ctrl.moveToThread(&workerThread);
            workerThread.start();

            QEventLoop loop;
            connect(&ctrl, &FlashController::jtagTestFinished, this,
                    [&](bool ok, const QString &idHex, const QString &detail) {
                        *outOk = ok;
                        *outId = idHex;
                        *outDetail = detail;
                        loop.quit();
                    });

            FlashJobConfig job;
            job.useExternalTclEndpoint = true;
            job.externalTclPort = sim.port();
            qRegisterMetaType<FlashJobConfig>("FlashJobConfig");
            QMetaObject::invokeMethod(&ctrl, "testJtagConnection", Qt::QueuedConnection, Q_ARG(FlashJobConfig, job));
            QTimer::singleShot(5000, &loop, &QEventLoop::quit);
            loop.exec();

            workerThread.quit();
            workerThread.wait();
        };

        /* PASS case */
        {
            SimulatedK26OpenOcdServer sim;
            QVERIFY(sim.start());
            bool ok = false; QString idHex, detail;
            runJtagTest(sim, &ok, &idHex, &detail);
            QVERIFY2(ok, qPrintable(detail));
            QCOMPARE(idHex, QStringLiteral("0x14724093"));
            QVERIFY(detail.contains(QLatin1String("QSPI32 (0x2)")));
        }

        /* FAIL case */
        {
            SimulatedK26OpenOcdServer sim;
            sim.setFailJtagProbe(true);
            QVERIFY(sim.start());
            bool ok = true; QString idHex, detail;
            runJtagTest(sim, &ok, &idHex, &detail);
            QVERIFY(!ok);
            QVERIFY(detail.contains(QLatin1String("not responding")));
        }
    }

    void testFlashHistoryLoggerDailyCsvAndEscaping()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        FlashHistoryEntry passEntry;
        passEntry.timestamp = QDateTime(QDate(2026, 12, 22), QTime(9, 30, 15));
        passEntry.bootBinName = QStringLiteral("BOOT.bin");
        passEntry.bootBinSizeBytes = 12345678;
        passEntry.bootBinCrc32 = 0x1A2B3C4DU;
        passEntry.jedecId = QStringLiteral("0x20BB20");
        passEntry.durationSec = 14.5;
        passEntry.success = true;
        passEntry.summary = QStringLiteral("SUCCESS, verified \"OK\"");

        QString csvPath;
        QString err;
        QVERIFY2(FlashHistoryLogger::appendEntry(passEntry, dir.path(), &csvPath, &err), qPrintable(err));
        QVERIFY(csvPath.endsWith(QLatin1String("flash_history_2026-12-22.csv")));

        FlashHistoryEntry failEntry = passEntry;
        failEntry.timestamp = QDateTime(QDate(2026, 12, 22), QTime(9, 35, 00));
        failEntry.success = false;
        failEntry.jedecId.clear();
        failEntry.summary = QStringLiteral("Erase failed");
        QVERIFY2(FlashHistoryLogger::appendEntry(failEntry, dir.path(), &csvPath, &err), qPrintable(err));

        QFile f(csvPath);
        QVERIFY(f.open(QIODevice::ReadOnly | QIODevice::Text));
        const QStringList lines = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        QCOMPARE(lines.size(), 3);
        QCOMPARE(lines[0], QStringLiteral("Timestamp,BOOT.bin,SizeBytes,CRC32,JEDEC_ID,DurationSec,Result,Summary"));
        QVERIFY(lines[1].contains(QLatin1String("2026-12-22 09:30:15,BOOT.bin,12345678,0x1A2B3C4D,0x20BB20,14.5,PASS,\"SUCCESS, verified \"\"OK\"\"\"")));
        QVERIFY(lines[2].contains(QLatin1String("N/A,14.5,FAIL,Erase failed")));
    }

    void testSleepGuardAndWdiSimpleInterface0Lock()
    {
        {
            SleepPreventGuard guard(true);
            QVERIFY(guard.isActive());
            guard.release();
            QVERIFY(!guard.isActive());
        }

        const QStringList args4232 = DriverHelper::buildWdiSimpleArgs(0x6011U, QStringLiteral("C:/Temp/wdi"));
        QVERIFY(args4232.contains(QStringLiteral("--type")));
        QCOMPARE(args4232.at(args4232.indexOf(QStringLiteral("--type")) + 1), QStringLiteral("0"));
        QCOMPARE(args4232.at(args4232.indexOf(QStringLiteral("--vid")) + 1), QStringLiteral("0x0403"));
        QCOMPARE(args4232.at(args4232.indexOf(QStringLiteral("--pid")) + 1), QStringLiteral("0x6011"));
        QCOMPARE(args4232.at(args4232.indexOf(QStringLiteral("--iid")) + 1), QStringLiteral("0"));

        const QStringList args2232 = DriverHelper::buildWdiSimpleArgs(0x6010U, QStringLiteral("C:/Temp/wdi"));
        QCOMPARE(args2232.at(args2232.indexOf(QStringLiteral("--pid")) + 1), QStringLiteral("0x6010"));
        QCOMPARE(args2232.at(args2232.indexOf(QStringLiteral("--iid")) + 1), QStringLiteral("0"));

        /* Unknown/zero PID falls back safely to FT4232H 0x6011 and Interface 0 */
        const QStringList argsFallback = DriverHelper::buildWdiSimpleArgs(0x0000U, QStringLiteral("C:/Temp/wdi"));
        QCOMPARE(argsFallback.at(argsFallback.indexOf(QStringLiteral("--pid")) + 1), QStringLiteral("0x6011"));
        QCOMPARE(argsFallback.at(argsFallback.indexOf(QStringLiteral("--iid")) + 1), QStringLiteral("0"));
    }

    void testEncryptedFlashPackageEndToEndAndTempWipe()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString srcDir = dir.filePath(QStringLiteral("src"));
        QDir().mkpath(srcDir);

        QByteArray bootData(192 * 1024, '\0');
        for (int i = 0; i < bootData.size(); ++i) bootData[i] = static_cast<char>((i * 29 + 3) & 0xFF);
        bootData[0x24] = 'X'; bootData[0x25] = 'L'; bootData[0x26] = 'N'; bootData[0x27] = 'X';

        QByteArray fsblData(256, '\0');
        fsblData[0] = 0x7F; fsblData[1] = 'E'; fsblData[2] = 'L'; fsblData[3] = 'F';
        fsblData[4] = 2; fsblData[5] = 1; fsblData[6] = 1;
        fsblData[18] = static_cast<char>(183);
        const uint64_t entry = 0xFFFC0000ULL;
        for (int i = 0; i < 8; ++i) fsblData[24 + i] = static_cast<char>((entry >> (i * 8)) & 0xFF);

        const QString flasherPath = dir.filePath(QStringLiteral("k26_qspi_flasher.elf"));
        {
            QFile f(QDir(srcDir).filePath(QStringLiteral("BOOT.bin"))); QVERIFY(f.open(QIODevice::WriteOnly)); f.write(bootData);
            QFile g(QDir(srcDir).filePath(QStringLiteral("fsbl.elf"))); QVERIFY(g.open(QIODevice::WriteOnly)); g.write(fsblData);
            QFile h(flasherPath); QVERIFY(h.open(QIODevice::WriteOnly)); h.write("FAKE_FLASHER");
        }

        const QString pkgPath = dir.filePath(QStringLiteral("K26_Factory_v1.5.flash"));
        QString err;
        QVERIFY2(FlashPackage::createPackageFromFolder(srcDir, pkgPath, QByteArray(), QStringLiteral("1.5"), &err),
                 qPrintable(err));

        SimulatedK26OpenOcdServer sim;
        QVERIFY(sim.start());

        FlashJobConfig job;
        job.flashPackagePath = pkgPath;
        job.displayFirmwareName = QStringLiteral("K26_Factory_v1.5.flash");
        job.useExternalTclEndpoint = true;
        job.externalTclPort = sim.port();
        job.flasherElfOverride = flasherPath;
        job.pollIntervalMs = 10;

        QString summary;
        QStringList logs;
        FlashHistoryEntry hist;
        QString auditedTempDir;
        QVERIFY2(runJob(job, &summary, -1, &logs, &hist, nullptr, &auditedTempDir), qPrintable(summary));
        QVERIFY(summary.contains(QLatin1String("0x200000")));
        QCOMPARE(sim.flashContents().mid(0x00200000, bootData.size()), bootData);
        QCOMPARE(hist.bootBinName, QStringLiteral("K26_Factory_v1.5.flash"));
        QVERIFY(!auditedTempDir.isEmpty());
        QVERIFY2(!QFileInfo::exists(auditedTempDir), "Temp extracted .flash dir must be wiped immediately after flashing!");
        QVERIFY2(!logs.join(QLatin1Char('\n')).contains(auditedTempDir), "Temp extraction path must never appear in flash logs!");
    }

    void testVerifyOnlyAndEraseOnlyModes()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QByteArray bootData(128 * 1024, '\0');
        for (int i = 0; i < bootData.size(); ++i) bootData[i] = static_cast<char>((i * 11 + 2) & 0xFF);

        const QString bootPath = dir.filePath(QStringLiteral("BOOT.bin"));
        const QString fsblPath = dir.filePath(QStringLiteral("fsbl.elf"));
        const QString flasherPath = dir.filePath(QStringLiteral("k26_qspi_flasher.elf"));
        {
            QFile f(bootPath); QVERIFY(f.open(QIODevice::WriteOnly)); f.write(bootData);
            QFile g(fsblPath); QVERIFY(g.open(QIODevice::WriteOnly)); g.write("FAKE_FSBL");
            QFile h(flasherPath); QVERIFY(h.open(QIODevice::WriteOnly)); h.write("FAKE_FLASHER");
        }

        /* 1. Verify-Only PASS when QSPI flash at offset 0x200000 already matches BOOT.bin */
        {
            SimulatedK26OpenOcdServer sim;
            for (int i = 0; i < bootData.size(); ++i) sim.mutableFlashContents()[0x00200000 + i] = bootData[i];
            QVERIFY(sim.start());

            FlashJobConfig job;
            job.mode = FlashOperationMode::VerifyOnly;
            job.bootBinPath = bootPath; job.fsblElfPath = fsblPath;
            job.bootBinSize = bootData.size(); job.bootBinCrc32 = FirmwareValidator::computeCrc32(bootData);
            job.useExternalTclEndpoint = true; job.externalTclPort = sim.port();
            job.flasherElfOverride = flasherPath; job.pollIntervalMs = 10;

            QString summary;
            QHash<int, int> steps;
            QVERIFY2(runJob(job, &summary, -1, nullptr, nullptr, &steps), qPrintable(summary));
            QVERIFY(summary.contains(QLatin1String("VERIFY-ONLY PASS")));
            QVERIFY(summary.contains(QLatin1String("0x200000")));
            QCOMPARE(sim.eraseCallCount(), 0);
            QCOMPARE(sim.programChunkCount(), 0);
            QCOMPARE(steps.value(static_cast<int>(FlashStep::EraseQspi)), static_cast<int>(StepStatus::Skipped));
            QCOMPARE(steps.value(static_cast<int>(FlashStep::ProgramBootBin)), static_cast<int>(StepStatus::Skipped));
            QCOMPARE(steps.value(static_cast<int>(FlashStep::VerifyCrc32)), static_cast<int>(StepStatus::Done));
        }

        /* 2. Verify-Only FAIL when QSPI at offset 0x200000 differs by 1 byte */
        {
            SimulatedK26OpenOcdServer sim;
            for (int i = 0; i < bootData.size(); ++i) sim.mutableFlashContents()[0x00200000 + i] = bootData[i];
            sim.mutableFlashContents()[0x00200000 + 100] = static_cast<char>(sim.mutableFlashContents()[0x00200000 + 100] ^ 0xFF);
            QVERIFY(sim.start());

            FlashJobConfig job;
            job.mode = FlashOperationMode::VerifyOnly;
            job.bootBinPath = bootPath; job.fsblElfPath = fsblPath;
            job.bootBinSize = bootData.size(); job.bootBinCrc32 = FirmwareValidator::computeCrc32(bootData);
            job.useExternalTclEndpoint = true; job.externalTclPort = sim.port();
            job.flasherElfOverride = flasherPath; job.pollIntervalMs = 10;

            QString summary;
            QVERIFY(!runJob(job, &summary));
            QVERIFY(summary.contains(QLatin1String("CRC32 mismatch")));
            QCOMPARE(sim.eraseCallCount(), 0);
            QCOMPARE(sim.programChunkCount(), 0);
        }

        /* 3. Erase-Only clears 256 KB starting at 0x200000 to 0xFF, leaving 0x0..0x1FFFFF untouched */
        {
            SimulatedK26OpenOcdServer sim;
            sim.mutableFlashContents().fill('\x55', 4 * 1024 * 1024);
            QVERIFY(sim.start());

            FlashJobConfig job;
            job.mode = FlashOperationMode::EraseOnly;
            job.fsblElfPath = fsblPath;
            job.eraseLengthBytes = 256U * 1024U;
            job.useExternalTclEndpoint = true; job.externalTclPort = sim.port();
            job.flasherElfOverride = flasherPath; job.pollIntervalMs = 10;

            QString summary;
            QHash<int, int> steps;
            QVERIFY2(runJob(job, &summary, -1, nullptr, nullptr, &steps), qPrintable(summary));
            QVERIFY(summary.contains(QLatin1String("ERASE-ONLY PASS")));
            QVERIFY(summary.contains(QLatin1String("0x200000")));
            QCOMPARE(sim.eraseCallCount(), 1);
            QCOMPARE(sim.programChunkCount(), 0);
            QCOMPARE(steps.value(static_cast<int>(FlashStep::EraseQspi)), static_cast<int>(StepStatus::Done));
            QCOMPARE(steps.value(static_cast<int>(FlashStep::ProgramBootBin)), static_cast<int>(StepStatus::Skipped));
            QCOMPARE(steps.value(static_cast<int>(FlashStep::VerifyCrc32)), static_cast<int>(StepStatus::Skipped));
            QCOMPARE(static_cast<uint8_t>(sim.flashContents()[0]), static_cast<uint8_t>(0x55));
            QCOMPARE(static_cast<uint8_t>(sim.flashContents()[0x001FFFFF]), static_cast<uint8_t>(0x55));
            QCOMPARE(sim.flashContents().mid(0x00200000, 256 * 1024), QByteArray(256 * 1024, '\xFF'));
            QCOMPARE(static_cast<uint8_t>(sim.flashContents()[0x00200000 + 256 * 1024]), static_cast<uint8_t>(0x55));
        }
    }

    void testFriendlyOperatorErrorHints()
    {
        QVERIFY(FlashController::formatFriendlyErrorHint(QStringLiteral("JTAG IC driver is not installed (WinUSB)")).contains(QLatin1String("1-Click")));
        QVERIFY(FlashController::formatFriendlyErrorHint(QStringLiteral("JTAG port not detected")).contains(QLatin1String("power")));
        QVERIFY(FlashController::formatFriendlyErrorHint(QStringLiteral("bad JEDEC ID")).contains(QLatin1String("QSPI Flash")));
        QVERIFY(FlashController::formatFriendlyErrorHint(QStringLiteral("Timed out waiting for FSBL completion")).contains(QLatin1String("Power-cycle")));
        QVERIFY(FlashController::formatFriendlyErrorHint(QStringLiteral("CRC32 mismatch")).contains(QLatin1String("JTAG clock")));
        QVERIFY(FlashController::formatFriendlyErrorHint(QStringLiteral("Block Protection bits")).contains(QLatin1String("WP#")));
    }
};

QTEST_MAIN(TestFlashController)
#include "test_flash_controller.moc"
