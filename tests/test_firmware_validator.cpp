#include <QtTest>
#include <QTemporaryDir>
#include <QFile>
#include "core/FirmwareValidator.h"

namespace {
QByteArray makeFakeAarch64Elf(uint64_t entryAddr)
{
    QByteArray elf(128, '\0');
    elf[0] = 0x7F; elf[1] = 'E'; elf[2] = 'L'; elf[3] = 'F';
    elf[4] = 2; /* ELFCLASS64 */
    elf[5] = 1; /* ELFDATA2LSB */
    elf[6] = 1; /* EV_CURRENT */
    elf[18] = static_cast<char>(183 & 0xFF); /* EM_AARCH64 = 183 */
    elf[19] = static_cast<char>((183 >> 8) & 0xFF);
    for (int i = 0; i < 8; ++i) {
        elf[24 + i] = static_cast<char>((entryAddr >> (i * 8)) & 0xFF);
    }
    return elf;
}

QByteArray makeFakeBootBin(int sizeBytes, bool includeXlnxHeader)
{
    QByteArray bin(sizeBytes, '\x5A');
    if (includeXlnxHeader && sizeBytes >= 0x28) {
        bin[0x24] = 'X';
        bin[0x25] = 'L';
        bin[0x26] = 'N';
        bin[0x27] = 'X';
    }
    return bin;
}
} // namespace

class TestFirmwareValidator : public QObject {
    Q_OBJECT
private slots:
    void testCrc32StandardVectorAndFileStreaming()
    {
        const QByteArray vec("123456789");
        QCOMPARE(FirmwareValidator::computeCrc32(vec), 0xCBF43926U);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString p = dir.filePath(QStringLiteral("crc_test.bin"));
        {
            QFile f(p);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(vec);
        }
        uint32_t fileCrc = 0;
        QVERIFY(FirmwareValidator::computeFileCrc32(p, &fileCrc));
        QCOMPARE(fileCrc, 0xCBF43926U);
    }

    void testScanFolderAutoDetectsCaseInsensitive()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        {
            QFile f(dir.filePath(QStringLiteral("BOOT.BIN")));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(makeFakeBootBin(4096, true));
        }
        {
            QFile f(dir.filePath(QStringLiteral("zynqmp_fsbl.elf")));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(makeFakeAarch64Elf(0xFFFC0000ULL));
        }

        const FolderScanResult scan = FirmwareValidator::scanFolder(dir.path());
        QVERIFY(scan.isReadyToFlash());
        QVERIFY(scan.bootBin.valid);
        QVERIFY(scan.bootBin.hasXlnxHeader);
        QCOMPARE(scan.bootBin.fileSize, 4096LL);
        QVERIFY(scan.fsbl.valid);
        QCOMPARE(scan.fsbl.entryAddress, 0xFFFC0000ULL);
        QVERIFY(scan.fsbl.message.contains(QLatin1String("0xFFFC0000")));
    }

    void testRejectsInvalidFilesAndEdgeCases()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        /* Empty 0-byte BOOT.bin */
        const QString emptyBin = dir.filePath(QStringLiteral("empty.bin"));
        { QFile f(emptyBin); QVERIFY(f.open(QIODevice::WriteOnly)); }
        QVERIFY(!FirmwareValidator::validateBootBin(emptyBin).valid);

        /* Non-existent files */
        QVERIFY(!FirmwareValidator::validateBootBin(dir.filePath(QStringLiteral("nope.bin"))).valid);
        QVERIFY(!FirmwareValidator::validateFsblElf(dir.filePath(QStringLiteral("nope.elf"))).valid);

        /* 32-bit ELF rejected */
        QByteArray elf32 = makeFakeAarch64Elf(0xFFFC0000ULL);
        elf32[4] = 1;
        const QString elf32Path = dir.filePath(QStringLiteral("fsbl32.elf"));
        { QFile f(elf32Path); QVERIFY(f.open(QIODevice::WriteOnly)); f.write(elf32); }
        QVERIFY(!FirmwareValidator::validateFsblElf(elf32Path).valid);

        /* Wrong architecture (ARM32 e_machine=40) rejected */
        QByteArray elfArm = makeFakeAarch64Elf(0xFFFC0000ULL);
        elfArm[18] = 40; elfArm[19] = 0;
        const QString elfArmPath = dir.filePath(QStringLiteral("arm32.elf"));
        { QFile f(elfArmPath); QVERIFY(f.open(QIODevice::WriteOnly)); f.write(elfArm); }
        QVERIFY(!FirmwareValidator::validateFsblElf(elfArmPath).valid);

        /* Big-endian ELF rejected */
        QByteArray elfBe = makeFakeAarch64Elf(0xFFFC0000ULL);
        elfBe[5] = 2;
        const QString elfBePath = dir.filePath(QStringLiteral("be.elf"));
        { QFile f(elfBePath); QVERIFY(f.open(QIODevice::WriteOnly)); f.write(elfBe); }
        QVERIFY(!FirmwareValidator::validateFsblElf(elfBePath).valid);

        /* Entry == 0 rejected */
        const QString elfZeroPath = dir.filePath(QStringLiteral("zero.elf"));
        { QFile f(elfZeroPath); QVERIFY(f.open(QIODevice::WriteOnly)); f.write(makeFakeAarch64Elf(0)); }
        QVERIFY(!FirmwareValidator::validateFsblElf(elfZeroPath).valid);

        /* Boot.bin without XLNX header sets hasXlnxHeader=false */
        const QString bootPath = dir.filePath(QStringLiteral("boot.bin"));
        { QFile f(bootPath); QVERIFY(f.open(QIODevice::WriteOnly)); f.write(makeFakeBootBin(256, false)); }
        const BootBinValidation bootRes = FirmwareValidator::validateBootBin(bootPath);
        QVERIFY(bootRes.valid);
        QVERIFY(!bootRes.hasXlnxHeader);
    }
};

QTEST_MAIN(TestFirmwareValidator)
#include "test_firmware_validator.moc"
