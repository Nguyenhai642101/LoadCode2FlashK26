#include <QtTest>
#include <QTemporaryDir>
#include <QFile>
#include "core/FirmwareValidator.h"
#include "core/Fat32BootImageBuilder.h"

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

    void testFat32BootImageBuilderGeometryAndCompliance()
    {
        auto rd16 = [](const QByteArray &b, int off) -> uint16_t {
            return static_cast<uint16_t>(static_cast<uint8_t>(b[off]) |
                                         (static_cast<uint8_t>(b[off + 1]) << 8));
        };
        auto rd32 = [](const QByteArray &b, int off) -> uint32_t {
            return static_cast<uint32_t>(static_cast<uint8_t>(b[off])) |
                   (static_cast<uint32_t>(static_cast<uint8_t>(b[off + 1])) << 8) |
                   (static_cast<uint32_t>(static_cast<uint8_t>(b[off + 2])) << 16) |
                   (static_cast<uint32_t>(static_cast<uint8_t>(b[off + 3])) << 24);
        };

        /* Non-sector-aligned realistic BOOT.bin size: 777,777 bytes = 190 clusters, 1520 sectors */
        const uint64_t bootSize = 777777ULL;
        Fat32BootImage img;
        QString err;
        QVERIFY2(Fat32BootImageBuilder::build(bootSize, &img, &err), qPrintable(err));

        QCOMPARE(img.mbrLba, 0U);
        QCOMPARE(img.fatHeaderStartLba, 2048U);
        QCOMPARE(img.bootBinStartLba, 3144U);
        QCOMPARE(img.bootBinClusters, 190U);
        QCOMPARE(img.bootBinSectors, 1520U);
        QCOMPARE(img.mbrSector.size(), 512);
        QCOMPARE(img.fatHeader.size(), static_cast<int>(Fat32BootImageBuilder::kFatHeaderBytes));
        QVERIFY(Fat32BootImageBuilder::kTotalDataClusters >= 65525U);

        /* MBR checks */
        QCOMPARE(static_cast<uint8_t>(img.mbrSector[0x1BE]), static_cast<uint8_t>(0x80U));
        QCOMPARE(static_cast<uint8_t>(img.mbrSector[0x1BE + 4]), static_cast<uint8_t>(0x0CU));
        QCOMPARE(rd32(img.mbrSector, 0x1BE + 8), 2048U);
        QCOMPARE(rd32(img.mbrSector, 0x1BE + 12), 532480U);
        QCOMPARE(static_cast<uint8_t>(img.mbrSector[0x1FE]), static_cast<uint8_t>(0x55U));
        QCOMPARE(static_cast<uint8_t>(img.mbrSector[0x1FF]), static_cast<uint8_t>(0xAAU));

        /* Primary VBR & Backup VBR identical */
        const QByteArray vbr = img.fatHeader.mid(0, 512);
        const QByteArray bkVbr = img.fatHeader.mid(6 * 512, 512);
        QCOMPARE(vbr, bkVbr);
        QCOMPARE(rd16(vbr, 0x0B), static_cast<uint16_t>(512U));
        QCOMPARE(static_cast<uint8_t>(vbr[0x0D]), static_cast<uint8_t>(8U));
        QCOMPARE(rd16(vbr, 0x0E), static_cast<uint16_t>(32U));
        QCOMPARE(static_cast<uint8_t>(vbr[0x10]), static_cast<uint8_t>(2U));
        QCOMPARE(rd32(vbr, 0x20), 532480U);
        QCOMPARE(rd32(vbr, 0x24), 528U);
        QCOMPARE(rd32(vbr, 0x2C), 2U);
        QCOMPARE(vbr.mid(0x52, 8), QByteArray("FAT32   ", 8));
        QCOMPARE(rd16(vbr, 0x1FE), static_cast<uint16_t>(0xAA55U));

        /* FSInfo checks */
        const QByteArray fsi = img.fatHeader.mid(1 * 512, 512);
        QCOMPARE(fsi, img.fatHeader.mid(7 * 512, 512));
        QCOMPARE(rd32(fsi, 0x000), 0x41615252U);
        QCOMPARE(rd32(fsi, 0x1E4), 0x61417272U);
        QCOMPARE(rd32(fsi, 0x1E8), Fat32BootImageBuilder::kTotalDataClusters - 1U - 190U);
        QCOMPARE(rd32(fsi, 0x1EC), 3U + 190U);
        QCOMPARE(rd32(fsi, 0x1FC), 0xAA550000U);

        /* FAT1 == FAT2 & contiguous cluster chain 3..192 */
        const int fatBytes = 528 * 512;
        const QByteArray fat1 = img.fatHeader.mid(32 * 512, fatBytes);
        const QByteArray fat2 = img.fatHeader.mid((32 + 528) * 512, fatBytes);
        QCOMPARE(fat1, fat2);
        QCOMPARE(rd32(fat1, 0), 0x0FFFFFF8U);
        QCOMPARE(rd32(fat1, 4), 0x0FFFFFFFU);
        QCOMPARE(rd32(fat1, 8), 0x0FFFFFFFU);
        for (uint32_t c = 3; c < 3 + 190 - 1; ++c) {
            QCOMPARE(rd32(fat1, static_cast<int>(c * 4U)), c + 1U);
        }
        QCOMPARE(rd32(fat1, static_cast<int>((3 + 190 - 1) * 4U)), 0x0FFFFFFFU);

        /* Root Directory: Volume Label + BOOT    BIN at Cluster 3 */
        const QByteArray rootDir = img.fatHeader.mid((32 + 2 * 528) * 512, 4096);
        QCOMPARE(rootDir.mid(0, 11), QByteArray("K26_BOOT   ", 11));
        QCOMPARE(static_cast<uint8_t>(rootDir[11]), static_cast<uint8_t>(0x08U));
        QCOMPARE(rootDir.mid(32, 11), QByteArray("BOOT    BIN", 11));
        QCOMPARE(static_cast<uint8_t>(rootDir[32 + 11]), static_cast<uint8_t>(0x20U));
        QCOMPARE(rd16(rootDir, 32 + 20), static_cast<uint16_t>(0U));
        QCOMPARE(rd16(rootDir, 32 + 26), static_cast<uint16_t>(3U));
        QCOMPARE(rd32(rootDir, 32 + 28), static_cast<uint32_t>(bootSize));

        /* CRC32 consistency */
        QCOMPARE(img.mbrCrc32, FirmwareValidator::computeCrc32(img.mbrSector));
        QCOMPARE(img.fatHeaderCrc32, FirmwareValidator::computeCrc32(img.fatHeader));

        /* Edge rejections: 0 bytes and > 250 MB */
        QVERIFY(!Fat32BootImageBuilder::build(0ULL, &img, &err));
        QVERIFY(!Fat32BootImageBuilder::build(Fat32BootImageBuilder::kMaxBootBinBytes + 1ULL, &img, &err));
    }
};

QTEST_MAIN(TestFirmwareValidator)
#include "test_firmware_validator.moc"
