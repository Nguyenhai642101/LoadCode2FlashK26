#pragma once

#include <QByteArray>
#include <QString>
#include <cstdint>

struct Fat32BootImage {
    QByteArray mbrSector;        /* 512 bytes written to LBA 0 */
    QByteArray fatHeader;        /* 1096 sectors (561,152 bytes) written to LBA 2048..3143 */
    uint32_t mbrLba = 0U;
    uint32_t fatHeaderStartLba = 2048U;
    uint32_t bootBinStartLba = 3144U;
    uint32_t bootBinClusters = 0U;
    uint32_t bootBinSectors = 0U;
    uint32_t mbrCrc32 = 0U;
    uint32_t fatHeaderCrc32 = 0U;
};

/*
 * Pure C++17 deterministic MBR + Microsoft-compliant FAT32 boot image builder
 * for AMD/Xilinx Zynq UltraScale+ MPSoC (XCK26) eMMC18 boot (UG1085 + xfsbl_sd.c).
 *
 * Geometry:
 *   - Sector size:         512 bytes
 *   - Cluster size:        8 sectors = 4096 bytes (4 KB)
 *   - Partition 1:         Type 0x0C (FAT32 LBA), Active 0x80, LBA 2048..534527 (260 MB)
 *   - Reserved sectors:    32 (LBA 2048 VBR, 2049 FSInfo, 2054 Backup VBR, 2055 Backup FSInfo)
 *   - FAT tables:          2 x 528 sectors (FAT1 LBA 2080..2607, FAT2 LBA 2608..3135)
 *   - Data clusters:       66,424 (>= 65,525 Microsoft FAT32 minimum)
 *   - Root Directory:      Cluster 2 = LBA 3136..3143 (contains volume label + /BOOT.BIN)
 *   - Contiguous BOOT.BIN: Cluster 3 = LBA 3144.. (supports up to 250 MB)
 */
class Fat32BootImageBuilder {
public:
    static constexpr uint32_t kSectorSize         = 512U;
    static constexpr uint32_t kSectorsPerCluster  = 8U;
    static constexpr uint32_t kClusterSizeBytes   = kSectorSize * kSectorsPerCluster; /* 4096 */
    static constexpr uint32_t kPartStartLba       = 2048U;
    static constexpr uint32_t kPartSectors        = 532480U; /* 260 MB */
    static constexpr uint32_t kReservedSectors    = 32U;
    static constexpr uint32_t kNumFats            = 2U;
    static constexpr uint32_t kFatSizeSectors     = 528U;
    static constexpr uint32_t kDataStartLba       = kPartStartLba + kReservedSectors + (kNumFats * kFatSizeSectors); /* 3136 */
    static constexpr uint32_t kBootBinStartLba    = kDataStartLba + kSectorsPerCluster; /* 3144 */
    static constexpr uint32_t kTotalDataClusters  = (kPartSectors - kReservedSectors - (kNumFats * kFatSizeSectors)) / kSectorsPerCluster; /* 66424 */
    static constexpr uint32_t kFatHeaderSectors   = kReservedSectors + (kNumFats * kFatSizeSectors) + kSectorsPerCluster; /* 1096 */
    static constexpr uint32_t kFatHeaderBytes     = kFatHeaderSectors * kSectorSize; /* 561,152 */
    static constexpr uint64_t kMaxBootBinBytes    = 250ULL * 1024ULL * 1024ULL; /* 250 MB */

    static bool build(uint64_t bootBinSizeBytes, Fat32BootImage *outImage, QString *outError = nullptr);
};
