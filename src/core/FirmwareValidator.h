#pragma once

#include <QString>
#include <QByteArray>
#include <cstdint>

struct BootBinValidation {
    bool valid = false;
    bool hasXlnxHeader = false;
    qint64 fileSize = 0;
    uint32_t crc32 = 0;
    QString message;
};

struct FsblValidation {
    bool valid = false;
    qint64 fileSize = 0;
    uint64_t entryAddress = 0;
    QString message;
};

struct FolderScanResult {
    QString folderPath;
    QString bootBinPath;
    QString fsblElfPath;
    BootBinValidation bootBin;
    FsblValidation fsbl;

    bool isReadyToFlash() const {
        return !bootBinPath.isEmpty() && !fsblElfPath.isEmpty() &&
               bootBin.valid && fsbl.valid;
    }
};

class FirmwareValidator {
public:
    static constexpr qint64 kMaxQspiSizeBytes = 64LL * 1024LL * 1024LL;        /* 64 MB (512 Mb) */
    static constexpr qint64 kMaxEmmcBootBinSizeBytes = 250LL * 1024LL * 1024LL; /* 250 MB FAT32 partition limit */

    static uint32_t computeCrc32(const QByteArray &data);
    static bool computeFileCrc32(const QString &filePath, uint32_t *outCrc, QString *outError = nullptr);

    static BootBinValidation validateBootBin(const QString &filePath, qint64 maxSizeBytes = kMaxQspiSizeBytes);
    static FsblValidation validateFsblElf(const QString &filePath);
    static FolderScanResult scanFolder(const QString &folderPath, qint64 maxBootBinBytes = kMaxQspiSizeBytes);
};
