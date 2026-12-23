#include <QtTest>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QUuid>

#include "core/FirmwareValidator.h"
#include "core/FlashPackage.h"
#include "core/SingleInstanceGuard.h"

namespace {
QByteArray makeValidAarch64Elf()
{
    QByteArray elf(256, '\0');
    elf[0] = 0x7F; elf[1] = 'E'; elf[2] = 'L'; elf[3] = 'F';
    elf[4] = 2; elf[5] = 1; elf[6] = 1;
    elf[18] = static_cast<char>(183); /* EM_AARCH64 */
    const uint64_t entry = 0xFFFC0000ULL;
    for (int i = 0; i < 8; ++i) {
        elf[24 + i] = static_cast<char>((entry >> (i * 8)) & 0xFF);
    }
    return elf;
}

QByteArray makeValidBootBin(int sizeBytes = 4096)
{
    QByteArray bin(sizeBytes, '\0');
    for (int i = 0; i < sizeBytes; ++i) {
        bin[i] = static_cast<char>((i * 41 + 13) & 0xFF);
    }
    bin[0x24] = 'X'; bin[0x25] = 'L'; bin[0x26] = 'N'; bin[0x27] = 'X';
    return bin;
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
} // namespace

class TestFlashPackage : public QObject {
    Q_OBJECT
private slots:
    void testDefaultPasswordObfuscationAndSecureZero()
    {
        QByteArray pw = FlashPackage::defaultTeamPassword();
        QCOMPARE(pw, QByteArray("Tldk01#K1"));
        FlashPackage::secureZero(pw);
        QVERIFY(pw.isEmpty());
    }

    void testAes256GcmRoundTripTamperAndWrongPassword()
    {
        const QByteArray plain("K26 SOM Encrypted Payload Verification — 1234567890!");
        const QByteArray rightPw("Tldk01#K1");
        const QByteArray wrongPw("WrongPass99");

        QByteArray pkg;
        QString err;
        QVERIFY2(FlashPackage::encryptBytes(plain, rightPw, &pkg, &err, 10000U), qPrintable(err));
        QCOMPARE(pkg.size(), FlashPackage::kHeaderSize + plain.size());
        QCOMPARE(pkg.left(8), QByteArray("K26FLSH\0", 8));

        /* 1. Valid decrypt */
        QByteArray decrypted;
        bool invalidKeyOrFmt = false;
        QVERIFY2(FlashPackage::decryptBytes(pkg, rightPw, &decrypted, &invalidKeyOrFmt, &err), qPrintable(err));
        QVERIFY(!invalidKeyOrFmt);
        QCOMPARE(decrypted, plain);

        /* 2. Wrong password rejected */
        decrypted.clear();
        QVERIFY(!FlashPackage::decryptBytes(pkg, wrongPw, &decrypted, &invalidKeyOrFmt, &err));
        QVERIFY(invalidKeyOrFmt);

        /* 3. Tampered AAD header byte rejected */
        QByteArray tamperedHeader = pkg;
        tamperedHeader[0x2C] = static_cast<char>(tamperedHeader[0x2C] ^ 0x01);
        QVERIFY(!FlashPackage::decryptBytes(tamperedHeader, rightPw, &decrypted, &invalidKeyOrFmt, &err));
        QVERIFY(invalidKeyOrFmt);

        /* 4. Tampered GCM tag byte rejected */
        QByteArray tamperedTag = pkg;
        tamperedTag[0x35] = static_cast<char>(tamperedTag[0x35] ^ 0x80);
        QVERIFY(!FlashPackage::decryptBytes(tamperedTag, rightPw, &decrypted, &invalidKeyOrFmt, &err));
        QVERIFY(invalidKeyOrFmt);

        /* 5. Tampered ciphertext byte rejected */
        QByteArray tamperedCipher = pkg;
        tamperedCipher[FlashPackage::kHeaderSize + 3] = static_cast<char>(tamperedCipher[FlashPackage::kHeaderSize + 3] ^ 0x04);
        QVERIFY(!FlashPackage::decryptBytes(tamperedCipher, rightPw, &decrypted, &invalidKeyOrFmt, &err));
        QVERIFY(invalidKeyOrFmt);

        /* 6. Non-.flash random file rejected */
        QVERIFY(!FlashPackage::decryptBytes(QByteArray(128, 'Z'), rightPw, &decrypted, &invalidKeyOrFmt, &err));
        QVERIFY(invalidKeyOrFmt);
    }

    void testPackInspectWrongPasswordAndTempDirWipe()
    {
        QTemporaryDir work;
        QVERIFY(work.isValid());
        const QString srcDir = work.filePath(QStringLiteral("fw_src"));
        QDir().mkpath(srcDir);

        const QByteArray boot = makeValidBootBin(8192);
        const QByteArray fsbl = makeValidAarch64Elf();
        {
            QFile f(QDir(srcDir).filePath(QStringLiteral("BOOT.bin"))); QVERIFY(f.open(QIODevice::WriteOnly)); f.write(boot);
            QFile g(QDir(srcDir).filePath(QStringLiteral("fsbl.elf"))); QVERIFY(g.open(QIODevice::WriteOnly)); g.write(fsbl);
        }

        const QString pkgPath = work.filePath(QStringLiteral("K26_Release_v2.1.flash"));
        QString err;
        QVERIFY2(FlashPackage::createPackageFromFolder(srcDir, pkgPath, QByteArray(), QStringLiteral("2.1.0"), &err),
                 qPrintable(err));
        QVERIFY(QFileInfo::exists(pkgPath));

        /* Inspect with default team password -> valid + temp directory wiped immediately! */
        QString auditedTempDir;
        const FlashPackageInfo info = FlashPackage::inspectPackage(pkgPath, QByteArray(), &auditedTempDir);
        QVERIFY2(info.valid, qPrintable(info.errorMessage));
        QVERIFY(info.isReadyToFlash());
        QCOMPARE(info.packageFileName, QStringLiteral("K26_Release_v2.1.flash"));
        QCOMPARE(info.manifestVersion, QStringLiteral("2.1.0"));
        QCOMPARE(info.md5Hex.size(), 32);
        QVERIFY(info.lastModified.isValid());
        QCOMPARE(info.bootBin.fileSize, boot.size());
        QCOMPARE(info.bootBin.crc32, FirmwareValidator::computeCrc32(boot));
        QCOMPARE(info.fsbl.entryAddress, 0xFFFC0000ULL);
        QVERIFY(!auditedTempDir.isEmpty());
        QVERIFY2(!QFileInfo::exists(auditedTempDir), "Temp extracted directory MUST be wiped right after inspection!");

        /* Package encrypted with non-default password must be rejected when inspected with default password */
        const QString otherPkgPath = work.filePath(QStringLiteral("other_key.flash"));
        QVERIFY2(FlashPackage::createPackageFromFolder(srcDir, otherPkgPath, QByteArray("DifferentKey#99"), QStringLiteral("9.9"), &err),
                 qPrintable(err));
        const FlashPackageInfo badInfo = FlashPackage::inspectPackage(otherPkgPath);
        QVERIFY(!badInfo.valid);
        QVERIFY(badInfo.invalidFormatOrKey);
    }

    void testPowerShellPackAndUnpackRoundTripInterop()
    {
        const QString repoRoot = findRepoRoot();
        const QString packScript = QDir(repoRoot).filePath(QStringLiteral("scripts/pack_flash.ps1"));
        const QString unpackScript = QDir(repoRoot).filePath(QStringLiteral("scripts/unpack_flash.ps1"));
        QVERIFY2(QFileInfo::exists(packScript), qPrintable(packScript));
        QVERIFY2(QFileInfo::exists(unpackScript), qPrintable(unpackScript));

        QTemporaryDir work;
        QVERIFY(work.isValid());
        const QString srcDir = work.filePath(QStringLiteral("src"));
        const QString unpackedDir = work.filePath(QStringLiteral("unpacked"));
        QDir().mkpath(srcDir);

        const QByteArray boot = makeValidBootBin(12288);
        const QByteArray fsbl = makeValidAarch64Elf();
        const QString srcBoot = QDir(srcDir).filePath(QStringLiteral("BOOT.bin"));
        const QString srcFsbl = QDir(srcDir).filePath(QStringLiteral("fsbl.elf"));
        {
            QFile f(srcBoot); QVERIFY(f.open(QIODevice::WriteOnly)); f.write(boot);
            QFile g(srcFsbl); QVERIFY(g.open(QIODevice::WriteOnly)); g.write(fsbl);
        }

        const QString pkgPath = work.filePath(QStringLiteral("ps_packed.flash"));

        /* 1. Pack via scripts/pack_flash.ps1 (default password Tldk01#K1) */
        {
            QProcess ps;
            ps.start(QStringLiteral("powershell"),
                     {QStringLiteral("-ExecutionPolicy"), QStringLiteral("Bypass"),
                      QStringLiteral("-File"), packScript,
                      QStringLiteral("-InputDir"), srcDir,
                      QStringLiteral("-OutputFile"), pkgPath,
                      QStringLiteral("-Version"), QStringLiteral("3.4.5")});
            QVERIFY(ps.waitForFinished(30000));
            QCOMPARE(ps.exitCode(), 0);
        }

        /* 2. Inspect via C++ app engine -> proves cross-tool binary format compatibility! */
        QString tempDirAudit;
        const FlashPackageInfo info = FlashPackage::inspectPackage(pkgPath, QByteArray(), &tempDirAudit);
        QVERIFY2(info.valid, qPrintable(info.errorMessage));
        QCOMPARE(info.manifestVersion, QStringLiteral("3.4.5"));
        QCOMPARE(info.bootBin.crc32, FirmwareValidator::computeCrc32(boot));
        QVERIFY(!QFileInfo::exists(tempDirAudit));

        /* 3. Unpack with WRONG password via scripts/unpack_flash.ps1 -> must fail */
        {
            QProcess ps;
            ps.start(QStringLiteral("powershell"),
                     {QStringLiteral("-ExecutionPolicy"), QStringLiteral("Bypass"),
                      QStringLiteral("-File"), unpackScript,
                      QStringLiteral("-InputFile"), pkgPath,
                      QStringLiteral("-OutputDir"), unpackedDir,
                      QStringLiteral("-Password"), QStringLiteral("BadPassword!")});
            QVERIFY(ps.waitForFinished(30000));
            QVERIFY(ps.exitCode() != 0);
        }

        /* 4. Unpack with CORRECT password via scripts/unpack_flash.ps1 -> MD5 100% match */
        {
            QProcess ps;
            ps.start(QStringLiteral("powershell"),
                     {QStringLiteral("-ExecutionPolicy"), QStringLiteral("Bypass"),
                      QStringLiteral("-File"), unpackScript,
                      QStringLiteral("-InputFile"), pkgPath,
                      QStringLiteral("-OutputDir"), unpackedDir,
                      QStringLiteral("-Password"), QStringLiteral("Tldk01#K1")});
            QVERIFY(ps.waitForFinished(30000));
            QCOMPARE(ps.exitCode(), 0);
        }

        QCOMPARE(FlashPackage::computeFileMd5(QDir(unpackedDir).filePath(QStringLiteral("BOOT.bin"))),
                 FlashPackage::computeFileMd5(srcBoot));
        QCOMPARE(FlashPackage::computeFileMd5(QDir(unpackedDir).filePath(QStringLiteral("fsbl.elf"))),
                 FlashPackage::computeFileMd5(srcFsbl));
    }

    void testSingleInstanceGuardBlocksSecondAndNotifiesFirst()
    {
        const QString uniqueKey = QStringLiteral("K26Flasher_Test_") +
                                  QUuid::createUuid().toString(QUuid::Id128);

        SingleInstanceGuard first(uniqueKey);
        QVERIFY(first.tryLock());
        QVERIFY(first.isLocked());

        QSignalSpy spy(&first, &SingleInstanceGuard::secondInstanceActivated);

        SingleInstanceGuard second(uniqueKey);
        QVERIFY(!second.tryLock());
        QVERIFY(!second.isLocked());

        QVERIFY2(spy.wait(1500) || spy.count() >= 1,
                 "Primary instance did not receive activation notification from 2nd instance!");

        first.unlock();
        QVERIFY(!first.isLocked());
        QVERIFY(second.tryLock());
        second.unlock();
    }

    void testTargetMediaQspiEmmcAndLegacyCompatibility()
    {
        const QString repoRoot = findRepoRoot();
        const QString packScript = QDir(repoRoot).filePath(QStringLiteral("scripts/pack_flash.ps1"));
        QVERIFY(QFileInfo::exists(packScript));

        QTemporaryDir work;
        QVERIFY(work.isValid());
        const QString srcDir = work.filePath(QStringLiteral("src"));
        QDir().mkpath(srcDir);
        {
            QFile f(QDir(srcDir).filePath(QStringLiteral("BOOT.bin"))); QVERIFY(f.open(QIODevice::WriteOnly)); f.write(makeValidBootBin(4096));
            QFile g(QDir(srcDir).filePath(QStringLiteral("fsbl.elf"))); QVERIFY(g.open(QIODevice::WriteOnly)); g.write(makeValidAarch64Elf());
        }

        /* 1. PowerShell pack_flash.ps1 -Target qspi */
        const QString qspiPkg = work.filePath(QStringLiteral("k26_qspi.flash"));
        {
            QProcess ps;
            ps.start(QStringLiteral("powershell"),
                     {QStringLiteral("-ExecutionPolicy"), QStringLiteral("Bypass"),
                      QStringLiteral("-File"), packScript,
                      QStringLiteral("-InputDir"), srcDir,
                      QStringLiteral("-OutputFile"), qspiPkg,
                      QStringLiteral("-Version"), QStringLiteral("2.0.0"),
                      QStringLiteral("-Target"), QStringLiteral("qspi")});
            QVERIFY(ps.waitForFinished(30000));
            QCOMPARE(ps.exitCode(), 0);
        }
        const FlashPackageInfo qspiInfo = FlashPackage::inspectPackage(qspiPkg);
        QVERIFY2(qspiInfo.valid, qPrintable(qspiInfo.errorMessage));
        QCOMPARE(qspiInfo.targetMedia, FlashTargetMedia::Qspi);

        /* 2. PowerShell pack_flash.ps1 -Target emmc */
        const QString emmcPkg = work.filePath(QStringLiteral("k26_emmc.flash"));
        {
            QProcess ps;
            ps.start(QStringLiteral("powershell"),
                     {QStringLiteral("-ExecutionPolicy"), QStringLiteral("Bypass"),
                      QStringLiteral("-File"), packScript,
                      QStringLiteral("-InputDir"), srcDir,
                      QStringLiteral("-OutputFile"), emmcPkg,
                      QStringLiteral("-Version"), QStringLiteral("2.0.0"),
                      QStringLiteral("-Target"), QStringLiteral("emmc")});
            QVERIFY(ps.waitForFinished(30000));
            QCOMPARE(ps.exitCode(), 0);
        }
        QString auditDir;
        const FlashPackageInfo eInfo = FlashPackage::inspectPackage(emmcPkg, QByteArray(), &auditDir);
        QVERIFY2(eInfo.valid, qPrintable(eInfo.errorMessage));
        QCOMPARE(eInfo.targetMedia, FlashTargetMedia::Emmc);
        QVERIFY(!QFileInfo::exists(auditDir));

        /* 3. C++ createPackageFromFolder with FlashTargetMedia::Emmc */
        const QString cppEmmcPkg = work.filePath(QStringLiteral("cpp_emmc.flash"));
        QString err;
        QVERIFY2(FlashPackage::createPackageFromFolder(srcDir, cppEmmcPkg, QByteArray(), QStringLiteral("2.5.0"),
                                                       &err, FlashTargetMedia::Emmc), qPrintable(err));
        const FlashPackageInfo ceInfo = FlashPackage::inspectPackage(cppEmmcPkg);
        QVERIFY(ceInfo.valid);
        QCOMPARE(ceInfo.targetMedia, FlashTargetMedia::Emmc);

        /* 4. Legacy package with NO "target" key in manifest.json defaults to Qspi */
        const QString legacyDir = work.filePath(QStringLiteral("legacy"));
        QDir().mkpath(legacyDir);
        QFile::copy(QDir(srcDir).filePath(QStringLiteral("BOOT.bin")), QDir(legacyDir).filePath(QStringLiteral("BOOT.bin")));
        QFile::copy(QDir(srcDir).filePath(QStringLiteral("fsbl.elf")), QDir(legacyDir).filePath(QStringLiteral("fsbl.elf")));
        {
            QFile mf(QDir(legacyDir).filePath(QStringLiteral("manifest.json")));
            QVERIFY(mf.open(QIODevice::WriteOnly));
            mf.write("{\"version\":\"1.0.0\",\"buildDate\":\"2026-01-01\"}");
        }
        const QString legacyTar = work.filePath(QStringLiteral("legacy.tar.gz"));
        {
            QProcess tp;
            tp.start(FlashPackage::resolveTarExecutable(),
                     {QStringLiteral("-czf"), QDir::toNativeSeparators(legacyTar),
                      QStringLiteral("-C"), QDir::toNativeSeparators(legacyDir),
                      QStringLiteral("BOOT.bin"), QStringLiteral("fsbl.elf"), QStringLiteral("manifest.json")});
            QVERIFY(tp.waitForFinished(30000));
            QCOMPARE(tp.exitCode(), 0);
        }
        QFile tf(legacyTar);
        QVERIFY(tf.open(QIODevice::ReadOnly));
        const QByteArray tarBytes = tf.readAll();
        QByteArray encBytes;
        QVERIFY(FlashPackage::encryptBytes(tarBytes, FlashPackage::defaultTeamPassword(), &encBytes, &err));
        const QString legacyPkg = work.filePath(QStringLiteral("legacy_qspi.flash"));
        {
            QFile of(legacyPkg); QVERIFY(of.open(QIODevice::WriteOnly)); of.write(encBytes);
        }
        const FlashPackageInfo legInfo = FlashPackage::inspectPackage(legacyPkg);
        QVERIFY2(legInfo.valid, qPrintable(legInfo.errorMessage));
        QCOMPARE(legInfo.targetMedia, FlashTargetMedia::Qspi);
    }
};

QTEST_MAIN(TestFlashPackage)
#include "test_flash_package.moc"
