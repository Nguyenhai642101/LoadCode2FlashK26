#include "FlashPackage.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <array>
#include <cstring>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#endif

namespace {

constexpr uint8_t kMagicBytes[FlashPackage::kMagicSize] = {
    'K', '2', '6', 'F', 'L', 'S', 'H', '\0'
};

/* Obfuscated team default key bytes — never stored in plaintext inside the executable. */
constexpr std::array<uint8_t, 9> kObfuscatedTeamKey = {
    0xAFU, 0xE4U, 0x39U, 0x19U, 0x37U, 0xE5U, 0xCAU, 0xF5U, 0x62U
};

void writeLe32(uint8_t *dst, uint32_t v)
{
    dst[0] = static_cast<uint8_t>(v & 0xFFU);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xFFU);
    dst[2] = static_cast<uint8_t>((v >> 16) & 0xFFU);
    dst[3] = static_cast<uint8_t>((v >> 24) & 0xFFU);
}

uint32_t readLe32(const uint8_t *src)
{
    return static_cast<uint32_t>(src[0]) |
           (static_cast<uint32_t>(src[1]) << 8) |
           (static_cast<uint32_t>(src[2]) << 16) |
           (static_cast<uint32_t>(src[3]) << 24);
}

void overwriteAndDeleteFile(const QString &path)
{
    QFile f(path);
    if (f.exists()) {
        const qint64 sz = f.size();
        if (sz > 0 && f.open(QIODevice::ReadWrite)) {
            QByteArray zeros(qMin<qint64>(sz, 65536), '\0');
            qint64 rem = sz;
            while (rem > 0) {
                const qint64 chunk = qMin<qint64>(rem, zeros.size());
                if (f.write(zeros.constData(), chunk) <= 0) {
                    break;
                }
                rem -= chunk;
            }
            f.flush();
            f.close();
        }
        QFile::remove(path);
    }
}

void securelyWipeDirectoryContents(const QString &dirPath)
{
    if (dirPath.isEmpty() || !QFileInfo::exists(dirPath)) {
        return;
    }
    QDirIterator it(dirPath, QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
    QStringList files;
    while (it.hasNext()) {
        files << it.next();
    }
    for (const QString &filePath : files) {
        overwriteAndDeleteFile(filePath);
    }
}

bool validateTarArchiveMembers(const QString &tarExe, const QString &tarGzPath, QString *outError)
{
    QProcess proc;
    proc.start(tarExe, {QStringLiteral("-tzf"), QDir::toNativeSeparators(tarGzPath)});
    if (!proc.waitForStarted(5000) || !proc.waitForFinished(30000)) {
        if (outError) {
            *outError = QStringLiteral("Failed to inspect archive contents via tar.exe.");
        }
        return false;
    }
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        if (outError) {
            *outError = QStringLiteral("Corrupted or invalid compressed archive inside .flash package.");
        }
        return false;
    }

    const QString stdoutText = QString::fromUtf8(proc.readAllStandardOutput());
    const QStringList entries = stdoutText.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    if (entries.isEmpty()) {
        if (outError) {
            *outError = QStringLiteral("Empty firmware archive inside .flash package.");
        }
        return false;
    }

    for (QString entry : entries) {
        entry = entry.trimmed();
        entry.replace(QLatin1Char('\\'), QLatin1Char('/'));
        if (entry.startsWith(QLatin1Char('/')) ||
            entry.contains(QLatin1String("..")) ||
            (entry.size() >= 2 && entry[1] == QLatin1Char(':'))) {
            if (outError) {
                *outError = QStringLiteral("Unsafe path detected inside .flash archive.");
            }
            return false;
        }
    }
    return true;
}

#ifdef Q_OS_WIN
bool deriveKeyPbkdf2Sha256(const QByteArray &passwordUtf8,
                           const uint8_t *salt, ULONG saltLen,
                           uint32_t iterations,
                           uint8_t *outKey32,
                           QString *outError)
{
    BCRYPT_ALG_HANDLE hPrf = nullptr;
    NTSTATUS status = BCryptOpenAlgorithmProvider(&hPrf, BCRYPT_SHA256_ALGORITHM,
                                                  nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG);
    if (!BCRYPT_SUCCESS(status)) {
        if (outError) {
            *outError = QStringLiteral("Windows CNG SHA256-HMAC provider failed (0x%1).")
                            .arg(static_cast<uint32_t>(status), 8, 16, QLatin1Char('0'));
        }
        return false;
    }

    status = BCryptDeriveKeyPBKDF2(
        hPrf,
        reinterpret_cast<PUCHAR>(const_cast<char *>(passwordUtf8.constData())),
        static_cast<ULONG>(passwordUtf8.size()),
        const_cast<PUCHAR>(salt),
        saltLen,
        static_cast<ULONGLONG>(iterations),
        outKey32,
        32U,
        0);
    BCryptCloseAlgorithmProvider(hPrf, 0);

    if (!BCRYPT_SUCCESS(status)) {
        if (outError) {
            *outError = QStringLiteral("Windows CNG PBKDF2 key derivation failed (0x%1).")
                            .arg(static_cast<uint32_t>(status), 8, 16, QLatin1Char('0'));
        }
        return false;
    }
    return true;
}
#endif

} // namespace

FlashTargetMedia FlashPackage::parseTargetMedia(const QString &value)
{
    const QString norm = value.trimmed().toLower();
    if (norm == QLatin1String("emmc") || norm == QLatin1String("emmc18")) {
        return FlashTargetMedia::Emmc;
    }
    return FlashTargetMedia::Qspi;
}

QByteArray FlashPackage::defaultTeamPassword()
{
    QByteArray out(static_cast<int>(kObfuscatedTeamKey.size()), '\0');
    /* Volatile index prevents compiler constant-folding of the decoded key into .rdata */
    volatile uint32_t base = 0xA7U;
    volatile uint32_t step = 0x2DU;
    volatile uint8_t saltXor = 0x5CU;
    for (size_t i = 0; i < kObfuscatedTeamKey.size(); ++i) {
        const uint8_t mask = static_cast<uint8_t>(((base + static_cast<uint32_t>(i) * step) & 0xFFU) ^ saltXor);
        out[static_cast<int>(i)] = static_cast<char>(kObfuscatedTeamKey[i] ^ mask);
    }
    return out;
}

void FlashPackage::secureZero(QByteArray &buffer)
{
    if (!buffer.isEmpty()) {
#ifdef Q_OS_WIN
        SecureZeroMemory(buffer.data(), static_cast<SIZE_T>(buffer.size()));
#else
        volatile char *p = buffer.data();
        for (int i = 0; i < buffer.size(); ++i) {
            p[i] = 0;
        }
#endif
        buffer.clear();
    }
}

QString FlashPackage::computeFileMd5(const QString &filePath, QString *outError)
{
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (outError) {
            *outError = QStringLiteral("Cannot open file for MD5: %1").arg(f.errorString());
        }
        return {};
    }
    QCryptographicHash hash(QCryptographicHash::Md5);
    QByteArray buf(65536, Qt::Uninitialized);
    while (!f.atEnd()) {
        const qint64 n = f.read(buf.data(), buf.size());
        if (n < 0) {
            if (outError) {
                *outError = QStringLiteral("Read error computing MD5: %1").arg(f.errorString());
            }
            return {};
        }
        if (n > 0) {
            hash.addData(QByteArrayView(buf.constData(), n));
        }
    }
    return QString::fromLatin1(hash.result().toHex()).toUpper();
}

QString FlashPackage::resolveTarExecutable()
{
#ifdef Q_OS_WIN
    const QString sysTar = QStringLiteral("C:/Windows/System32/tar.exe");
    if (QFileInfo::exists(sysTar)) {
        return sysTar;
    }
#endif
    const QString found = QStandardPaths::findExecutable(QStringLiteral("tar"));
    return found.isEmpty() ? QStringLiteral("tar") : found;
}

bool FlashPackage::encryptBytes(const QByteArray &plaintext,
                                const QByteArray &passwordUtf8,
                                QByteArray *outPackage,
                                QString *outError,
                                uint32_t iterations)
{
    if (!outPackage) {
        return false;
    }
    if (plaintext.isEmpty() || plaintext.size() > kMaxPackageBytes) {
        if (outError) *outError = QStringLiteral("Invalid plaintext payload size for .flash encryption.");
        return false;
    }
    if (passwordUtf8.isEmpty()) {
        if (outError) *outError = QStringLiteral("Encryption password cannot be empty.");
        return false;
    }

#ifndef Q_OS_WIN
    Q_UNUSED(iterations);
    if (outError) *outError = QStringLiteral(".flash CNG encryption requires Windows.");
    return false;
#else
    uint8_t salt[kSaltSize] = {0};
    uint8_t nonce[kNonceSize] = {0};
    NTSTATUS st = BCryptGenRandom(nullptr, salt, kSaltSize, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (!BCRYPT_SUCCESS(st)) {
        if (outError) *outError = QStringLiteral("Windows CNG RNG failed generating salt.");
        return false;
    }
    st = BCryptGenRandom(nullptr, nonce, kNonceSize, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (!BCRYPT_SUCCESS(st)) {
        if (outError) *outError = QStringLiteral("Windows CNG RNG failed generating nonce.");
        return false;
    }

    uint8_t key32[32] = {0};
    if (!deriveKeyPbkdf2Sha256(passwordUtf8, salt, kSaltSize, iterations, key32, outError)) {
        SecureZeroMemory(key32, sizeof(key32));
        return false;
    }

    BCRYPT_ALG_HANDLE hAes = nullptr;
    BCRYPT_KEY_HANDLE hKey = nullptr;
    bool ok = false;

    do {
        st = BCryptOpenAlgorithmProvider(&hAes, BCRYPT_AES_ALGORITHM, nullptr, 0);
        if (!BCRYPT_SUCCESS(st)) {
            if (outError) *outError = QStringLiteral("Failed to open Windows CNG AES provider.");
            break;
        }
        st = BCryptSetProperty(hAes, BCRYPT_CHAINING_MODE,
                               reinterpret_cast<PUCHAR>(const_cast<wchar_t *>(BCRYPT_CHAIN_MODE_GCM)),
                               static_cast<ULONG>(sizeof(BCRYPT_CHAIN_MODE_GCM)), 0);
        if (!BCRYPT_SUCCESS(st)) {
            if (outError) *outError = QStringLiteral("Failed to set AES-GCM chaining mode.");
            break;
        }
        st = BCryptGenerateSymmetricKey(hAes, &hKey, nullptr, 0, key32, sizeof(key32), 0);
        if (!BCRYPT_SUCCESS(st)) {
            if (outError) *outError = QStringLiteral("Failed to import AES-256 key.");
            break;
        }

        QByteArray result(kHeaderSize + plaintext.size(), '\0');
        auto *hdr = reinterpret_cast<uint8_t *>(result.data());
        std::memcpy(hdr + 0x00, kMagicBytes, kMagicSize);
        writeLe32(hdr + 0x08, kFormatVersion);
        writeLe32(hdr + 0x0C, iterations);
        std::memcpy(hdr + 0x10, salt, kSaltSize);
        std::memcpy(hdr + 0x20, nonce, kNonceSize);
        writeLe32(hdr + 0x2C, 0U); /* flags = 0 */

        BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO authInfo;
        BCRYPT_INIT_AUTH_MODE_INFO(authInfo);
        authInfo.pbNonce = nonce;
        authInfo.cbNonce = kNonceSize;
        authInfo.pbAuthData = hdr;
        authInfo.cbAuthData = kAadSize;
        authInfo.pbTag = hdr + 0x30;
        authInfo.cbTag = kTagSize;

        ULONG cbCipher = 0;
        st = BCryptEncrypt(hKey,
                           reinterpret_cast<PUCHAR>(const_cast<char *>(plaintext.constData())),
                           static_cast<ULONG>(plaintext.size()),
                           &authInfo,
                           nullptr, 0,
                           hdr + kHeaderSize,
                           static_cast<ULONG>(plaintext.size()),
                           &cbCipher, 0);
        if (!BCRYPT_SUCCESS(st) || cbCipher != static_cast<ULONG>(plaintext.size())) {
            if (outError) {
                *outError = QStringLiteral("AES-256-GCM encryption failed (0x%1).")
                                .arg(static_cast<uint32_t>(st), 8, 16, QLatin1Char('0'));
            }
            break;
        }

        *outPackage = std::move(result);
        ok = true;
    } while (false);

    SecureZeroMemory(key32, sizeof(key32));
    if (hKey) BCryptDestroyKey(hKey);
    if (hAes) BCryptCloseAlgorithmProvider(hAes, 0);
    return ok;
#endif
}

bool FlashPackage::decryptBytes(const QByteArray &packageBytes,
                                const QByteArray &passwordUtf8,
                                QByteArray *outPlaintext,
                                bool *outInvalidFormatOrKey,
                                QString *outError)
{
    if (outInvalidFormatOrKey) *outInvalidFormatOrKey = false;
    if (!outPlaintext) {
        return false;
    }
    if (packageBytes.size() <= kHeaderSize || packageBytes.size() > kMaxPackageBytes + kHeaderSize) {
        if (outInvalidFormatOrKey) *outInvalidFormatOrKey = true;
        if (outError) *outError = QStringLiteral("File is not a valid K26 .flash package (invalid size).");
        return false;
    }

    const auto *hdr = reinterpret_cast<const uint8_t *>(packageBytes.constData());
    if (std::memcmp(hdr, kMagicBytes, kMagicSize) != 0) {
        if (outInvalidFormatOrKey) *outInvalidFormatOrKey = true;
        if (outError) *outError = QStringLiteral("File is not a valid K26 .flash package (bad header magic).");
        return false;
    }

    const uint32_t version = readLe32(hdr + 0x08);
    const uint32_t iterations = readLe32(hdr + 0x0C);
    if (version != kFormatVersion || iterations < 10000U || iterations > 10000000U) {
        if (outInvalidFormatOrKey) *outInvalidFormatOrKey = true;
        if (outError) *outError = QStringLiteral("Unsupported or corrupted .flash header version/parameters.");
        return false;
    }

#ifndef Q_OS_WIN
    Q_UNUSED(passwordUtf8);
    if (outError) *outError = QStringLiteral(".flash CNG decryption requires Windows.");
    return false;
#else
    uint8_t key32[32] = {0};
    if (!deriveKeyPbkdf2Sha256(passwordUtf8, hdr + 0x10, kSaltSize, iterations, key32, outError)) {
        SecureZeroMemory(key32, sizeof(key32));
        return false;
    }

    BCRYPT_ALG_HANDLE hAes = nullptr;
    BCRYPT_KEY_HANDLE hKey = nullptr;
    bool ok = false;

    do {
        NTSTATUS st = BCryptOpenAlgorithmProvider(&hAes, BCRYPT_AES_ALGORITHM, nullptr, 0);
        if (!BCRYPT_SUCCESS(st)) {
            if (outError) *outError = QStringLiteral("Failed to open Windows CNG AES provider.");
            break;
        }
        st = BCryptSetProperty(hAes, BCRYPT_CHAINING_MODE,
                               reinterpret_cast<PUCHAR>(const_cast<wchar_t *>(BCRYPT_CHAIN_MODE_GCM)),
                               static_cast<ULONG>(sizeof(BCRYPT_CHAIN_MODE_GCM)), 0);
        if (!BCRYPT_SUCCESS(st)) {
            if (outError) *outError = QStringLiteral("Failed to set AES-GCM chaining mode.");
            break;
        }
        st = BCryptGenerateSymmetricKey(hAes, &hKey, nullptr, 0, key32, sizeof(key32), 0);
        if (!BCRYPT_SUCCESS(st)) {
            if (outError) *outError = QStringLiteral("Failed to import AES-256 key.");
            break;
        }

        const int cipherLen = packageBytes.size() - kHeaderSize;
        QByteArray plain(cipherLen, '\0');

        BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO authInfo;
        BCRYPT_INIT_AUTH_MODE_INFO(authInfo);
        authInfo.pbNonce = const_cast<PUCHAR>(hdr + 0x20);
        authInfo.cbNonce = kNonceSize;
        authInfo.pbAuthData = const_cast<PUCHAR>(hdr);
        authInfo.cbAuthData = kAadSize;
        authInfo.pbTag = const_cast<PUCHAR>(hdr + 0x30);
        authInfo.cbTag = kTagSize;

        ULONG cbPlain = 0;
        st = BCryptDecrypt(hKey,
                           const_cast<PUCHAR>(hdr + kHeaderSize),
                           static_cast<ULONG>(cipherLen),
                           &authInfo,
                           nullptr, 0,
                           reinterpret_cast<PUCHAR>(plain.data()),
                           static_cast<ULONG>(cipherLen),
                           &cbPlain, 0);
        if (!BCRYPT_SUCCESS(st)) {
            secureZero(plain);
            if (outInvalidFormatOrKey) *outInvalidFormatOrKey = true;
            if (outError) {
                *outError = QStringLiteral("This file is not a valid K26 .flash firmware package.");
            }
            break;
        }

        plain.resize(static_cast<int>(cbPlain));
        *outPlaintext = std::move(plain);
        ok = true;
    } while (false);

    SecureZeroMemory(key32, sizeof(key32));
    if (hKey) BCryptDestroyKey(hKey);
    if (hAes) BCryptCloseAlgorithmProvider(hAes, 0);
    return ok;
#endif
}

FlashPackageSession::FlashPackageSession() = default;

FlashPackageSession::~FlashPackageSession()
{
    closeAndWipe();
}

void FlashPackageSession::closeAndWipe()
{
    if (!m_tempDirPath.isEmpty()) {
        securelyWipeDirectoryContents(m_tempDirPath);
    }
    if (m_tempDir) {
        m_tempDir->remove();
        m_tempDir.reset();
    }
    m_bootBinPath.clear();
    m_fsblElfPath.clear();
    m_manifestVersion.clear();
    m_manifestBuildDate.clear();
    m_targetMedia = FlashTargetMedia::Qspi;
    m_open = false;
}

bool FlashPackageSession::open(const QString &flashFilePath,
                               const QByteArray &passwordOverride,
                               QString *outError,
                               bool *outInvalidFormatOrKey)
{
    closeAndWipe();
    if (outInvalidFormatOrKey) *outInvalidFormatOrKey = false;

    QFile inFile(flashFilePath);
    if (!inFile.exists()) {
        if (outError) *outError = QStringLiteral("Firmware package file not found.");
        return false;
    }
    if (inFile.size() <= FlashPackage::kHeaderSize ||
        inFile.size() > FlashPackage::kMaxPackageBytes + FlashPackage::kHeaderSize) {
        if (outInvalidFormatOrKey) *outInvalidFormatOrKey = true;
        if (outError) *outError = QStringLiteral("File is not a valid K26 .flash package.");
        return false;
    }
    if (!inFile.open(QIODevice::ReadOnly)) {
        if (outError) *outError = QStringLiteral("Unable to open .flash file: %1").arg(inFile.errorString());
        return false;
    }
    const QByteArray encrypted = inFile.readAll();
    inFile.close();

    QByteArray password = passwordOverride.isEmpty() ? FlashPackage::defaultTeamPassword() : passwordOverride;
    QByteArray tarGzBytes;
    const bool decOk = FlashPackage::decryptBytes(encrypted, password, &tarGzBytes, outInvalidFormatOrKey, outError);
    FlashPackage::secureZero(password);
    if (!decOk) {
        return false;
    }

    m_tempDir = std::make_unique<QTemporaryDir>(QDir::tempPath() + QStringLiteral("/k26fp-XXXXXX"));
    if (!m_tempDir->isValid()) {
        FlashPackage::secureZero(tarGzBytes);
        if (outError) *outError = QStringLiteral("Unable to create secure temporary staging directory.");
        return false;
    }
    m_tempDir->setAutoRemove(true);
    m_tempDirPath = m_tempDir->path();

    const QString tarGzPath = m_tempDir->filePath(QStringLiteral("payload.tar.gz"));
    {
        QFile tf(tarGzPath);
        if (!tf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            FlashPackage::secureZero(tarGzBytes);
            closeAndWipe();
            if (outError) *outError = QStringLiteral("Unable to stage temporary payload.");
            return false;
        }
        tf.write(tarGzBytes);
        tf.close();
    }
    FlashPackage::secureZero(tarGzBytes);

    const QString tarExe = FlashPackage::resolveTarExecutable();
    if (!validateTarArchiveMembers(tarExe, tarGzPath, outError)) {
        if (outInvalidFormatOrKey) *outInvalidFormatOrKey = true;
        closeAndWipe();
        return false;
    }

    const QString extractDir = m_tempDir->filePath(QStringLiteral("extracted"));
    QDir().mkpath(extractDir);

    QProcess extractProc;
    extractProc.start(tarExe, {QStringLiteral("-xzf"), QDir::toNativeSeparators(tarGzPath),
                               QStringLiteral("-C"), QDir::toNativeSeparators(extractDir)});
    if (!extractProc.waitForStarted(5000) || !extractProc.waitForFinished(60000) ||
        extractProc.exitStatus() != QProcess::NormalExit || extractProc.exitCode() != 0) {
        closeAndWipe();
        if (outInvalidFormatOrKey) *outInvalidFormatOrKey = true;
        if (outError) *outError = QStringLiteral("Failed to extract .flash firmware archive.");
        return false;
    }

    /* Immediately wipe the intermediate .tar.gz now that extraction succeeded */
    overwriteAndDeleteFile(tarGzPath);

    /* Locate BOOT.bin, fsbl.elf, and optional manifest.json (use 250 MB ceiling until manifest target is parsed) */
    const FolderScanResult scan = FirmwareValidator::scanFolder(extractDir, FirmwareValidator::kMaxEmmcBootBinSizeBytes);
    if (scan.bootBinPath.isEmpty() || scan.fsblElfPath.isEmpty()) {
        closeAndWipe();
        if (outInvalidFormatOrKey) *outInvalidFormatOrKey = true;
        if (outError) *outError = QStringLiteral(".flash package is missing BOOT.bin or fsbl.elf.");
        return false;
    }

    m_bootBinPath = scan.bootBinPath;
    m_fsblElfPath = scan.fsblElfPath;
    m_targetMedia = FlashTargetMedia::Qspi; /* Default for legacy .flash packages without "target" */

    const QString manifestPath = QDir(extractDir).filePath(QStringLiteral("manifest.json"));
    if (QFileInfo::exists(manifestPath)) {
        QFile mf(manifestPath);
        if (mf.open(QIODevice::ReadOnly)) {
            const QJsonDocument doc = QJsonDocument::fromJson(mf.readAll());
            if (doc.isObject()) {
                const QJsonObject obj = doc.object();
                m_manifestVersion = obj.value(QStringLiteral("version")).toString().trimmed();
                m_manifestBuildDate = obj.value(QStringLiteral("buildDate")).toString().trimmed();
                const QString targetStr = obj.value(QStringLiteral("target")).toString().trimmed();
                if (!targetStr.isEmpty()) {
                    m_targetMedia = FlashPackage::parseTargetMedia(targetStr);
                }
            }
        }
    }

    m_open = true;
    return true;
}

FlashPackageInfo FlashPackage::inspectPackage(const QString &flashFilePath,
                                              const QByteArray &passwordOverride,
                                              QString *outTempDirPathForAudit)
{
    FlashPackageInfo info;
    info.packagePath = flashFilePath;

    QFileInfo fi(flashFilePath);
    if (!fi.exists() || !fi.isFile()) {
        info.errorMessage = QStringLiteral("Selected .flash file does not exist.");
        return info;
    }

    info.packageFileName = fi.fileName();
    info.packageSizeBytes = fi.size();
    info.lastModified = fi.lastModified();
    info.md5Hex = computeFileMd5(flashFilePath, nullptr);

    FlashPackageSession session;
    QString err;
    bool invalidFormatOrKey = false;
    const bool opened = session.open(flashFilePath, passwordOverride, &err, &invalidFormatOrKey);
    if (outTempDirPathForAudit) {
        *outTempDirPathForAudit = session.tempDirPath();
    }

    if (!opened) {
        info.invalidFormatOrKey = invalidFormatOrKey;
        info.errorMessage = err;
        return info;
    }

    info.manifestVersion = session.manifestVersion();
    info.manifestBuildDate = session.manifestBuildDate();
    info.targetMedia = session.targetMedia();
    const qint64 maxBootSize = (info.targetMedia == FlashTargetMedia::Emmc)
                                   ? FirmwareValidator::kMaxEmmcBootBinSizeBytes
                                   : FirmwareValidator::kMaxQspiSizeBytes;
    info.bootBin = FirmwareValidator::validateBootBin(session.bootBinPath(), maxBootSize);
    info.fsbl = FirmwareValidator::validateFsblElf(session.fsblElfPath());

    /* Immediately wipe & remove all temporary decrypted files before returning! */
    session.closeAndWipe();

    if (!info.bootBin.valid) {
        info.errorMessage = QStringLiteral("Invalid BOOT.bin inside package: %1").arg(info.bootBin.message);
        return info;
    }
    if (!info.fsbl.valid) {
        info.errorMessage = QStringLiteral("Invalid fsbl.elf inside package: %1").arg(info.fsbl.message);
        return info;
    }

    info.valid = true;
    return info;
}

bool FlashPackage::createPackageFromFolder(const QString &folderPath,
                                           const QString &outFlashPath,
                                           const QByteArray &passwordOverride,
                                           const QString &version,
                                           QString *outError,
                                           FlashTargetMedia target)
{
    const qint64 maxBootSize = (target == FlashTargetMedia::Emmc)
                                   ? FirmwareValidator::kMaxEmmcBootBinSizeBytes
                                   : FirmwareValidator::kMaxQspiSizeBytes;
    const FolderScanResult scan = FirmwareValidator::scanFolder(folderPath, maxBootSize);
    if (!scan.isReadyToFlash()) {
        if (outError) {
            *outError = QStringLiteral("Source folder must contain valid BOOT.bin and fsbl.elf.");
        }
        return false;
    }

    QTemporaryDir stageDir;
    if (!stageDir.isValid()) {
        if (outError) *outError = QStringLiteral("Unable to create temporary staging directory.");
        return false;
    }

    const QString payloadDir = stageDir.filePath(QStringLiteral("payload"));
    QDir().mkpath(payloadDir);
    if (!QFile::copy(scan.bootBinPath, QDir(payloadDir).filePath(QStringLiteral("BOOT.bin"))) ||
        !QFile::copy(scan.fsblElfPath, QDir(payloadDir).filePath(QStringLiteral("fsbl.elf")))) {
        if (outError) *outError = QStringLiteral("Failed to stage BOOT.bin and fsbl.elf for packing.");
        return false;
    }

    QStringList tarEntries{QStringLiteral("BOOT.bin"), QStringLiteral("fsbl.elf")};
    {
        QJsonObject manifest;
        manifest.insert(QStringLiteral("version"), version.isEmpty() ? QStringLiteral("1.0") : version);
        manifest.insert(QStringLiteral("target"), flashTargetMediaKey(target));
        manifest.insert(QStringLiteral("buildDate"), QDateTime::currentDateTime().toString(Qt::ISODate));
        manifest.insert(QStringLiteral("bootBin"), QStringLiteral("BOOT.bin"));
        manifest.insert(QStringLiteral("fsblElf"), QStringLiteral("fsbl.elf"));
        manifest.insert(QStringLiteral("bootBinMd5"), computeFileMd5(scan.bootBinPath));
        manifest.insert(QStringLiteral("fsblElfMd5"), computeFileMd5(scan.fsblElfPath));
        QFile mf(QDir(payloadDir).filePath(QStringLiteral("manifest.json")));
        if (mf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            mf.write(QJsonDocument(manifest).toJson(QJsonDocument::Indented));
            mf.close();
            tarEntries << QStringLiteral("manifest.json");
        }
    }

    const QString tarGzPath = stageDir.filePath(QStringLiteral("firmware.tar.gz"));
    QStringList tarArgs{QStringLiteral("-czf"), QDir::toNativeSeparators(tarGzPath),
                        QStringLiteral("-C"), QDir::toNativeSeparators(payloadDir)};
    tarArgs << tarEntries;

    QProcess tarProc;
    tarProc.start(resolveTarExecutable(), tarArgs);
    if (!tarProc.waitForStarted(5000) || !tarProc.waitForFinished(60000) ||
        tarProc.exitStatus() != QProcess::NormalExit || tarProc.exitCode() != 0) {
        if (outError) *outError = QStringLiteral("tar.exe failed while creating .tar.gz archive.");
        return false;
    }

    QFile tf(tarGzPath);
    if (!tf.open(QIODevice::ReadOnly)) {
        if (outError) *outError = QStringLiteral("Cannot read staged .tar.gz archive.");
        return false;
    }
    QByteArray tarBytes = tf.readAll();
    tf.close();

    QByteArray password = passwordOverride.isEmpty() ? defaultTeamPassword() : passwordOverride;
    QByteArray encrypted;
    const bool encOk = encryptBytes(tarBytes, password, &encrypted, outError);
    secureZero(password);
    secureZero(tarBytes);
    if (!encOk) {
        return false;
    }

    QFile outFile(outFlashPath);
    if (!outFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (outError) *outError = QStringLiteral("Cannot write output .flash file: %1").arg(outFile.errorString());
        return false;
    }
    outFile.write(encrypted);
    outFile.close();
    return true;
}
