#pragma once

#include "FirmwareValidator.h"

#include <QByteArray>
#include <QDateTime>
#include <QString>
#include <cstdint>
#include <memory>

class QTemporaryDir;

enum class FlashTargetMedia {
    Qspi = 0,
    Emmc = 1
};

inline QString flashTargetMediaKey(FlashTargetMedia target)
{
    return (target == FlashTargetMedia::Emmc) ? QStringLiteral("emmc") : QStringLiteral("qspi");
}

inline QString flashTargetMediaLabel(FlashTargetMedia target)
{
    return (target == FlashTargetMedia::Emmc) ? QStringLiteral("eMMC") : QStringLiteral("QSPI");
}

struct FlashPackageInfo {
    bool valid = false;
    bool invalidFormatOrKey = false;
    QString packagePath;
    QString packageFileName;
    qint64 packageSizeBytes = 0;
    QDateTime lastModified;
    QString md5Hex;
    QString manifestVersion;
    QString manifestBuildDate;
    FlashTargetMedia targetMedia = FlashTargetMedia::Qspi;
    BootBinValidation bootBin;
    FsblValidation fsbl;
    QString errorMessage;

    bool isReadyToFlash() const { return valid && bootBin.valid && fsbl.valid; }
};

/*
 * RAII scoped session that decrypts and extracts a .flash package into an isolated
 * QTemporaryDir and securely wipes & deletes all extracted files on close/destruction.
 */
class FlashPackageSession {
public:
    FlashPackageSession();
    ~FlashPackageSession();

    FlashPackageSession(const FlashPackageSession &) = delete;
    FlashPackageSession &operator=(const FlashPackageSession &) = delete;

    bool open(const QString &flashFilePath,
              const QByteArray &passwordOverride = QByteArray(),
              QString *outError = nullptr,
              bool *outInvalidFormatOrKey = nullptr);
    void closeAndWipe();

    bool isOpen() const { return m_open; }
    QString tempDirPath() const { return m_tempDirPath; }
    QString bootBinPath() const { return m_bootBinPath; }
    QString fsblElfPath() const { return m_fsblElfPath; }
    QString manifestVersion() const { return m_manifestVersion; }
    QString manifestBuildDate() const { return m_manifestBuildDate; }
    FlashTargetMedia targetMedia() const { return m_targetMedia; }

private:
    std::unique_ptr<QTemporaryDir> m_tempDir;
    QString m_tempDirPath;
    QString m_bootBinPath;
    QString m_fsblElfPath;
    QString m_manifestVersion;
    QString m_manifestBuildDate;
    FlashTargetMedia m_targetMedia = FlashTargetMedia::Qspi;
    bool m_open = false;
};

class FlashPackage {
public:
    static constexpr int kMagicSize = 8;
    static constexpr uint32_t kFormatVersion = 1U;
    static constexpr uint32_t kDefaultIterations = 100000U;
    static constexpr int kSaltSize = 16;
    static constexpr int kNonceSize = 12;
    static constexpr int kTagSize = 16;
    static constexpr int kAadSize = 48;
    static constexpr int kHeaderSize = 64;
    static constexpr qint64 kMaxPackageBytes = 256LL * 1024LL * 1024LL;

    static FlashTargetMedia parseTargetMedia(const QString &value);
    static QByteArray defaultTeamPassword();
    static void secureZero(QByteArray &buffer);
    static QString computeFileMd5(const QString &filePath, QString *outError = nullptr);
    static QString resolveTarExecutable();

    static bool encryptBytes(const QByteArray &plaintext,
                             const QByteArray &passwordUtf8,
                             QByteArray *outPackage,
                             QString *outError = nullptr,
                             uint32_t iterations = kDefaultIterations);

    static bool decryptBytes(const QByteArray &packageBytes,
                             const QByteArray &passwordUtf8,
                             QByteArray *outPlaintext,
                             bool *outInvalidFormatOrKey = nullptr,
                             QString *outError = nullptr);

    static FlashPackageInfo inspectPackage(const QString &flashFilePath,
                                           const QByteArray &passwordOverride = QByteArray(),
                                           QString *outTempDirPathForAudit = nullptr);

    static bool createPackageFromFolder(const QString &folderPath,
                                        const QString &outFlashPath,
                                        const QByteArray &passwordOverride = QByteArray(),
                                        const QString &version = QString(),
                                        QString *outError = nullptr,
                                        FlashTargetMedia target = FlashTargetMedia::Qspi);
};
