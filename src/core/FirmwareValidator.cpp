#include "FirmwareValidator.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <cstring>

namespace {

uint32_t readLe32(const QByteArray &buf, int offset)
{
    const auto *p = reinterpret_cast<const uint8_t *>(buf.constData() + offset);
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

uint16_t readLe16(const QByteArray &buf, int offset)
{
    const auto *p = reinterpret_cast<const uint8_t *>(buf.constData() + offset);
    return static_cast<uint16_t>(p[0]) |
           static_cast<uint16_t>(static_cast<uint16_t>(p[1]) << 8);
}

uint64_t readLe64(const QByteArray &buf, int offset)
{
    return static_cast<uint64_t>(readLe32(buf, offset)) |
           (static_cast<uint64_t>(readLe32(buf, offset + 4)) << 32);
}

uint32_t crc32Update(uint32_t crc, const uint8_t *data, size_t len)
{
    static uint32_t table[256];
    static bool initialized = false;
    if (!initialized) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int b = 0; b < 8; ++b) {
                c = (c & 1U) ? (0xEDB88320U ^ (c >> 1)) : (c >> 1);
            }
            table[i] = c;
        }
        initialized = true;
    }

    for (size_t i = 0; i < len; ++i) {
        crc = table[(crc ^ data[i]) & 0xFFU] ^ (crc >> 8);
    }
    return crc;
}

} // namespace

uint32_t FirmwareValidator::computeCrc32(const QByteArray &data)
{
    uint32_t crc = 0xFFFFFFFFU;
    crc = crc32Update(crc, reinterpret_cast<const uint8_t *>(data.constData()),
                      static_cast<size_t>(data.size()));
    return ~crc;
}

bool FirmwareValidator::computeFileCrc32(const QString &filePath, uint32_t *outCrc, QString *outError)
{
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (outError) {
            *outError = QStringLiteral("Unable to open file: %1").arg(file.errorString());
        }
        return false;
    }

    uint32_t crc = 0xFFFFFFFFU;
    QByteArray buf;
    buf.resize(256 * 1024);

    while (!file.atEnd()) {
        const qint64 n = file.read(buf.data(), buf.size());
        if (n < 0) {
            if (outError) {
                *outError = QStringLiteral("Read error: %1").arg(file.errorString());
            }
            return false;
        }
        if (n > 0) {
            crc = crc32Update(crc, reinterpret_cast<const uint8_t *>(buf.constData()),
                              static_cast<size_t>(n));
        }
    }

    if (outCrc) {
        *outCrc = ~crc;
    }
    return true;
}

BootBinValidation FirmwareValidator::validateBootBin(const QString &filePath, qint64 maxSizeBytes)
{
    BootBinValidation res;
    if (filePath.isEmpty()) {
        res.message = QStringLiteral("No BOOT.bin file selected.");
        return res;
    }

    QFileInfo fi(filePath);
    if (!fi.exists() || !fi.isFile()) {
        res.message = QStringLiteral("BOOT.bin file does not exist.");
        return res;
    }

    res.fileSize = fi.size();
    if (res.fileSize <= 0) {
        res.message = QStringLiteral("BOOT.bin is empty (0 bytes).");
        return res;
    }
    const qint64 limitBytes = (maxSizeBytes > 0) ? maxSizeBytes : kMaxQspiSizeBytes;
    if (res.fileSize > limitBytes) {
        const qint64 limitMb = limitBytes / (1024LL * 1024LL);
        res.message = QStringLiteral("File exceeds target capacity (%1 MB max, got %2 MB).")
                          .arg(limitMb)
                          .arg(static_cast<double>(res.fileSize) / (1024.0 * 1024.0), 0, 'f', 2);
        return res;
    }

    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        res.message = QStringLiteral("Cannot read BOOT.bin: %1").arg(file.errorString());
        return res;
    }

    const QByteArray hdr = file.read(0x40);
    file.close();

    /* ZynqMP BootROM identification string "XLNX" (0x584E4C58) sits at offset 0x24 */
    if (hdr.size() >= 0x28) {
        const uint32_t magic = readLe32(hdr, 0x24);
        /* "XLNX" stored as ASCII bytes 'X','L','N','X' (0x584E4C58 little-endian or 'X''N''L''X') */
        if (magic == 0x584E4C58U ||
            (hdr[0x24] == 'X' && hdr[0x25] == 'L' && hdr[0x26] == 'N' && hdr[0x27] == 'X') ||
            (hdr[0x24] == 'X' && hdr[0x25] == 'N' && hdr[0x26] == 'L' && hdr[0x27] == 'X')) {
            res.hasXlnxHeader = true;
        }
    }

    QString crcErr;
    if (!computeFileCrc32(filePath, &res.crc32, &crcErr)) {
        res.message = crcErr;
        return res;
    }

    const QString crcHex = QString::number(res.crc32, 16).rightJustified(8, QLatin1Char('0')).toUpper();
    res.valid = true;
    if (res.hasXlnxHeader) {
        res.message = QStringLiteral("Valid Xilinx ZynqMP Boot Image (CRC32: 0x%1)").arg(crcHex);
    } else {
        res.message = QStringLiteral("Warning: Missing 'XLNX' Boot Header at 0x24 (CRC32: 0x%1)").arg(crcHex);
    }
    return res;
}

FsblValidation FirmwareValidator::validateFsblElf(const QString &filePath)
{
    FsblValidation res;
    if (filePath.isEmpty()) {
        res.message = QStringLiteral("No fsbl.elf file selected.");
        return res;
    }

    QFileInfo fi(filePath);
    if (!fi.exists() || !fi.isFile()) {
        res.message = QStringLiteral("fsbl.elf file does not exist.");
        return res;
    }

    res.fileSize = fi.size();
    if (res.fileSize < 64) {
        res.message = QStringLiteral("Invalid ELF file (smaller than 64-byte ELF64 header).");
        return res;
    }

    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        res.message = QStringLiteral("Cannot read fsbl.elf: %1").arg(file.errorString());
        return res;
    }

    const QByteArray hdr = file.read(64);
    file.close();
    if (hdr.size() < 64) {
        res.message = QStringLiteral("Truncated ELF header.");
        return res;
    }

    if (static_cast<uint8_t>(hdr[0]) != 0x7FU || hdr[1] != 'E' || hdr[2] != 'L' || hdr[3] != 'F') {
        res.message = QStringLiteral("Not an ELF executable (missing 0x7F 'ELF' magic).");
        return res;
    }
    if (static_cast<uint8_t>(hdr[4]) != 2U) {
        res.message = QStringLiteral("Expected 64-bit ELF (AArch64 Cortex-A53), got 32-bit ELF.");
        return res;
    }
    if (static_cast<uint8_t>(hdr[5]) != 1U) {
        res.message = QStringLiteral("Expected Little-Endian ELF.");
        return res;
    }

    const uint16_t eMachine = readLe16(hdr, 18);
    if (eMachine != 183U) { /* EM_AARCH64 = 183 */
        res.message = QStringLiteral("Expected EM_AARCH64 (183), got e_machine=%1.").arg(eMachine);
        return res;
    }

    const uint64_t eEntry = readLe64(hdr, 24);
    if (eEntry == 0) {
        res.message = QStringLiteral("ELF entry point is 0x0.");
        return res;
    }

    res.valid = true;
    res.entryAddress = eEntry;
    const QString entryHex = QString::number(eEntry, 16).rightJustified(8, QLatin1Char('0')).toUpper();
    res.message = QStringLiteral("Valid AArch64 ELF (Entry: 0x%1)").arg(entryHex);
    return res;
}

FolderScanResult FirmwareValidator::scanFolder(const QString &folderPath, qint64 maxBootBinBytes)
{
    FolderScanResult result;
    result.folderPath = folderPath;

    QDir dir(folderPath);
    if (!dir.exists()) {
        return result;
    }

    const QFileInfoList files = dir.entryInfoList(QDir::Files | QDir::Readable, QDir::Name);

    QStringList allBins;
    QStringList allElfs;

    for (const QFileInfo &fi : files) {
        const QString nameLower = fi.fileName().toLower();
        if (nameLower == QLatin1String("boot.bin")) {
            result.bootBinPath = fi.absoluteFilePath();
        } else if (nameLower.endsWith(QLatin1String(".bin"))) {
            allBins.append(fi.absoluteFilePath());
        }

        if (nameLower == QLatin1String("fsbl.elf") ||
            nameLower == QLatin1String("zynqmp_fsbl.elf") ||
            nameLower == QLatin1String("fsbl_a53.elf")) {
            if (result.fsblElfPath.isEmpty() || nameLower == QLatin1String("fsbl.elf")) {
                result.fsblElfPath = fi.absoluteFilePath();
            }
        } else if (nameLower.contains(QLatin1String("fsbl")) && nameLower.endsWith(QLatin1String(".elf"))) {
            if (result.fsblElfPath.isEmpty()) {
                result.fsblElfPath = fi.absoluteFilePath();
            }
        } else if (nameLower.endsWith(QLatin1String(".elf"))) {
            allElfs.append(fi.absoluteFilePath());
        }
    }

    /* Fallbacks when folder contains a single .bin or single .elf */
    if (result.bootBinPath.isEmpty() && allBins.size() == 1) {
        result.bootBinPath = allBins.first();
    }
    if (result.fsblElfPath.isEmpty() && allElfs.size() == 1) {
        result.fsblElfPath = allElfs.first();
    }

    result.bootBin = validateBootBin(result.bootBinPath, maxBootBinBytes);
    result.fsbl = validateFsblElf(result.fsblElfPath);
    return result;
}
