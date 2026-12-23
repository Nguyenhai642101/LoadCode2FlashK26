#include "Fat32BootImageBuilder.h"
#include "FirmwareValidator.h"

#include <cstring>

namespace {

inline void putLe16(uint8_t *p, uint16_t v)
{
    p[0] = static_cast<uint8_t>(v & 0xFFU);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFU);
}

inline void putLe32(uint8_t *p, uint32_t v)
{
    p[0] = static_cast<uint8_t>(v & 0xFFU);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFU);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFU);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFU);
}

void writeVbrSector(uint8_t *vbr)
{
    std::memset(vbr, 0, Fat32BootImageBuilder::kSectorSize);

    /* Jump instruction + OEM name */
    vbr[0x00] = 0xEBU;
    vbr[0x01] = 0x58U;
    vbr[0x02] = 0x90U;
    std::memcpy(vbr + 0x03, "MSDOS5.0", 8);

    /* BIOS Parameter Block (BPB) */
    putLe16(vbr + 0x0B, static_cast<uint16_t>(Fat32BootImageBuilder::kSectorSize));
    vbr[0x0D] = static_cast<uint8_t>(Fat32BootImageBuilder::kSectorsPerCluster);
    putLe16(vbr + 0x0E, static_cast<uint16_t>(Fat32BootImageBuilder::kReservedSectors));
    vbr[0x10] = static_cast<uint8_t>(Fat32BootImageBuilder::kNumFats);
    putLe16(vbr + 0x11, 0U);      /* BPB_RootEntCnt = 0 (FAT32) */
    putLe16(vbr + 0x13, 0U);      /* BPB_TotSec16 = 0 (FAT32) */
    vbr[0x15] = 0xF8U;            /* BPB_Media = fixed disk */
    putLe16(vbr + 0x16, 0U);      /* BPB_FATSz16 = 0 (FAT32) */
    putLe16(vbr + 0x18, 63U);     /* BPB_SecPerTrk */
    putLe16(vbr + 0x1A, 255U);    /* BPB_NumHeads */
    putLe32(vbr + 0x1C, Fat32BootImageBuilder::kPartStartLba);
    putLe32(vbr + 0x20, Fat32BootImageBuilder::kPartSectors);

    /* FAT32 Extended BPB */
    putLe32(vbr + 0x24, Fat32BootImageBuilder::kFatSizeSectors);
    putLe16(vbr + 0x28, 0U);      /* BPB_ExtFlags: mirrored FATs */
    putLe16(vbr + 0x2A, 0U);      /* BPB_FSVer = 0.0 */
    putLe32(vbr + 0x2C, 2U);      /* BPB_RootClus = 2 */
    putLe16(vbr + 0x30, 1U);      /* BPB_FSInfo = sector 1 */
    putLe16(vbr + 0x32, 6U);      /* BPB_BkBootSec = sector 6 */

    vbr[0x40] = 0x80U;            /* BS_DrvNum */
    vbr[0x41] = 0x00U;            /* BS_Reserved1 */
    vbr[0x42] = 0x29U;            /* BS_BootSig */
    putLe32(vbr + 0x43, 0x4B323645U); /* BS_VolID ("K26E") */
    std::memcpy(vbr + 0x47, "K26_BOOT   ", 11);
    std::memcpy(vbr + 0x52, "FAT32   ", 8);

    vbr[0x1FE] = 0x55U;
    vbr[0x1FF] = 0xAAU;
}

void writeFsInfoSector(uint8_t *fsi, uint32_t freeClusters, uint32_t nextFreeCluster)
{
    std::memset(fsi, 0, Fat32BootImageBuilder::kSectorSize);
    putLe32(fsi + 0x000, 0x41615252U); /* LeadSig "RRaA" */
    putLe32(fsi + 0x1E4, 0x61417272U); /* StrucSig "rrAa" */
    putLe32(fsi + 0x1E8, freeClusters);
    putLe32(fsi + 0x1EC, nextFreeCluster);
    putLe32(fsi + 0x1FC, 0xAA550000U); /* TrailSig */
}

} // namespace

bool Fat32BootImageBuilder::build(uint64_t bootBinSizeBytes, Fat32BootImage *outImage, QString *outError)
{
    static_assert(kTotalDataClusters >= 65525U, "Microsoft FAT32 requires >= 65,525 clusters");
    static_assert(kFatSizeSectors * (kSectorSize / 4U) >= kTotalDataClusters + 2U, "FAT table must cover all clusters");

    if (!outImage) {
        if (outError) *outError = QStringLiteral("Null Fat32BootImage output pointer.");
        return false;
    }
    if (bootBinSizeBytes == 0ULL) {
        if (outError) *outError = QStringLiteral("BOOT.bin size cannot be 0 bytes for FAT32 image.");
        return false;
    }
    if (bootBinSizeBytes > kMaxBootBinBytes) {
        if (outError) {
            *outError = QStringLiteral("BOOT.bin (%1 bytes) exceeds 250 MB FAT32 boot partition limit.")
                            .arg(bootBinSizeBytes);
        }
        return false;
    }

    const uint32_t bootClusters = static_cast<uint32_t>((bootBinSizeBytes + kClusterSizeBytes - 1ULL) / kClusterSizeBytes);
    const uint32_t bootSectors  = static_cast<uint32_t>((bootBinSizeBytes + kSectorSize - 1ULL) / kSectorSize);
    if (bootClusters == 0U || (bootClusters + 1U) > kTotalDataClusters) {
        if (outError) *outError = QStringLiteral("BOOT.bin exceeds available FAT32 clusters.");
        return false;
    }

    Fat32BootImage img;
    img.mbrLba = 0U;
    img.fatHeaderStartLba = kPartStartLba;
    img.bootBinStartLba = kBootBinStartLba;
    img.bootBinClusters = bootClusters;
    img.bootBinSectors = bootSectors;

    /* 1. Build MBR Sector (LBA 0) */
    img.mbrSector.fill('\0', static_cast<int>(kSectorSize));
    auto *mbr = reinterpret_cast<uint8_t *>(img.mbrSector.data());
    uint8_t *part1 = mbr + 0x1BE;
    part1[0] = 0x80U;              /* Bootable / Active */
    part1[1] = 0xFEU;              /* CHS Start (LBA) */
    part1[2] = 0xFFU;
    part1[3] = 0xFFU;
    part1[4] = 0x0CU;              /* W95 FAT32 (LBA) */
    part1[5] = 0xFEU;              /* CHS End (LBA) */
    part1[6] = 0xFFU;
    part1[7] = 0xFFU;
    putLe32(part1 + 8, kPartStartLba);
    putLe32(part1 + 12, kPartSectors);
    mbr[0x1FE] = 0x55U;
    mbr[0x1FF] = 0xAAU;

    /* 2. Build FAT32 Header (LBA 2048..3143 = 1096 sectors = 561,152 bytes) */
    img.fatHeader.fill('\0', static_cast<int>(kFatHeaderBytes));
    auto *hdr = reinterpret_cast<uint8_t *>(img.fatHeader.data());

    /* Primary VBR (sector 0) & Backup VBR (sector 6) */
    writeVbrSector(hdr + (0U * kSectorSize));
    writeVbrSector(hdr + (6U * kSectorSize));

    /* Primary FSInfo (sector 1) & Backup FSInfo (sector 7) */
    const uint32_t freeClusters = kTotalDataClusters - 1U - bootClusters;
    const uint32_t nextFreeCluster = 3U + bootClusters;
    writeFsInfoSector(hdr + (1U * kSectorSize), freeClusters, nextFreeCluster);
    writeFsInfoSector(hdr + (7U * kSectorSize), freeClusters, nextFreeCluster);

    /* FAT1 (sectors 32..559) */
    uint8_t *fat1 = hdr + (kReservedSectors * kSectorSize);
    putLe32(fat1 + (0U * 4U), 0x0FFFFFF8U); /* Media byte 0xF8 */
    putLe32(fat1 + (1U * 4U), 0x0FFFFFFFU); /* Clean / EOC */
    putLe32(fat1 + (2U * 4U), 0x0FFFFFFFU); /* Cluster 2: Root Directory EOC */

    /* Contiguous cluster chain for /BOOT.BIN starting at Cluster 3 */
    for (uint32_t i = 0U; i < bootClusters; ++i) {
        const uint32_t clus = 3U + i;
        const uint32_t nextVal = (i + 1U < bootClusters) ? (clus + 1U) : 0x0FFFFFFFU;
        putLe32(fat1 + (clus * 4U), nextVal);
    }

    /* FAT2 (sectors 560..1087) = exact mirror of FAT1 */
    uint8_t *fat2 = hdr + ((kReservedSectors + kFatSizeSectors) * kSectorSize);
    std::memcpy(fat2, fat1, static_cast<size_t>(kFatSizeSectors) * kSectorSize);

    /* Root Directory (Cluster 2 = sectors 1088..1095 of fatHeader = LBA 3136..3143) */
    uint8_t *rootDir = hdr + ((kReservedSectors + (kNumFats * kFatSizeSectors)) * kSectorSize);

    /* Entry 0: Volume Label "K26_BOOT   " */
    uint8_t *volEntry = rootDir;
    std::memcpy(volEntry + 0, "K26_BOOT   ", 11);
    volEntry[11] = 0x08U; /* ATTR_VOLUME_ID */
    putLe16(volEntry + 22, 0x0000U); /* WrtTime 00:00:00 */
    putLe16(volEntry + 24, 0x5C21U); /* WrtDate 2026-01-01 */

    /* Entry 1: "BOOT    BIN" pointing to Cluster 3 (LBA 3144) */
    uint8_t *bootEntry = rootDir + 32;
    std::memcpy(bootEntry + 0, "BOOT    BIN", 11);
    bootEntry[11] = 0x20U; /* ATTR_ARCHIVE */
    bootEntry[12] = 0x00U; /* NTRes */
    bootEntry[13] = 0x00U; /* CrtTimeTenth */
    putLe16(bootEntry + 14, 0x0000U); /* CrtTime */
    putLe16(bootEntry + 16, 0x5C21U); /* CrtDate */
    putLe16(bootEntry + 18, 0x5C21U); /* LstAccDate */
    putLe16(bootEntry + 20, 0x0000U); /* FstClusHI (Cluster 3 >> 16) */
    putLe16(bootEntry + 22, 0x0000U); /* WrtTime */
    putLe16(bootEntry + 24, 0x5C21U); /* WrtDate */
    putLe16(bootEntry + 26, 0x0003U); /* FstClusLO = Cluster 3 */
    putLe32(bootEntry + 28, static_cast<uint32_t>(bootBinSizeBytes));

    /* Compute expected IEEE CRC32 for post-write readback verification */
    img.mbrCrc32 = FirmwareValidator::computeCrc32(img.mbrSector);
    img.fatHeaderCrc32 = FirmwareValidator::computeCrc32(img.fatHeader);

    *outImage = std::move(img);
    return true;
}
