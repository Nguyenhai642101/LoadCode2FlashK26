#include "FlashHistoryLogger.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QTextStream>

QString FlashHistoryLogger::defaultLogsDirectory()
{
#ifdef Q_OS_WIN
    const QString appData = qEnvironmentVariable("APPDATA").trimmed();
    if (!appData.isEmpty()) {
        return QDir::cleanPath(appData + QStringLiteral("/K26Flasher/logs"));
    }
#endif
    const QString base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (!base.isEmpty()) {
        return QDir::cleanPath(base + QStringLiteral("/logs"));
    }
    return QDir::cleanPath(QDir::homePath() + QStringLiteral("/K26Flasher/logs"));
}

QString FlashHistoryLogger::dailyCsvFilePath(const QDate &date, const QString &customLogsDir)
{
    const QString dirPath = customLogsDir.isEmpty() ? defaultLogsDirectory() : customLogsDir;
    const QDate effectiveDate = date.isValid() ? date : QDate::currentDate();
    return QDir(dirPath).filePath(
        QStringLiteral("flash_history_%1.csv").arg(effectiveDate.toString(QStringLiteral("yyyy-MM-dd"))));
}

QString FlashHistoryLogger::escapeCsvField(const QString &field)
{
    QString sanitized = field;
    sanitized.replace(QLatin1String("\r\n"), QLatin1String(" "));
    sanitized.replace(QLatin1Char('\r'), QLatin1Char(' '));
    sanitized.replace(QLatin1Char('\n'), QLatin1Char(' '));

    const bool needsQuotes = sanitized.contains(QLatin1Char(',')) ||
                             sanitized.contains(QLatin1Char('"'));
    if (!needsQuotes) {
        return sanitized;
    }
    sanitized.replace(QLatin1Char('"'), QLatin1String("\"\""));
    return QLatin1Char('"') + sanitized + QLatin1Char('"');
}

bool FlashHistoryLogger::appendEntry(const FlashHistoryEntry &entry,
                                     const QString &customLogsDir,
                                     QString *outFilePath,
                                     QString *outError)
{
    const QDateTime ts = entry.timestamp.isValid() ? entry.timestamp : QDateTime::currentDateTime();
    const QString dirPath = customLogsDir.isEmpty() ? defaultLogsDirectory() : customLogsDir;
    QDir dir;
    if (!dir.mkpath(dirPath)) {
        if (outError) {
            *outError = QStringLiteral("Unable to create flash logs directory: %1").arg(dirPath);
        }
        return false;
    }

    const QString csvPath = dailyCsvFilePath(ts.date(), dirPath);
    if (outFilePath) {
        *outFilePath = csvPath;
    }

    const bool writeHeader = (!QFileInfo::exists(csvPath) || QFileInfo(csvPath).size() == 0);

    QFile file(csvPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
        if (outError) {
            *outError = QStringLiteral("Unable to open flash history log %1: %2")
                            .arg(csvPath, file.errorString());
        }
        return false;
    }

    QTextStream out(&file);
    out.setEncoding(QStringConverter::Utf8);

    if (writeHeader) {
        out << "Timestamp,BOOT.bin,SizeBytes,CRC32,JEDEC_ID,DurationSec,Result,Summary\n";
    }

    const QString crcHex = QStringLiteral("0x") +
                           QString::number(entry.bootBinCrc32, 16)
                               .rightJustified(8, QLatin1Char('0'))
                               .toUpper();
    const QString jedec = entry.jedecId.trimmed().isEmpty() ? QStringLiteral("N/A") : entry.jedecId.trimmed();
    const QString resultStr = entry.success ? QStringLiteral("PASS") : QStringLiteral("FAIL");

    out << escapeCsvField(ts.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))) << ','
        << escapeCsvField(entry.bootBinName) << ','
        << entry.bootBinSizeBytes << ','
        << escapeCsvField(crcHex) << ','
        << escapeCsvField(jedec) << ','
        << QString::number(entry.durationSec, 'f', 1) << ','
        << resultStr << ','
        << escapeCsvField(entry.summary) << '\n';

    file.close();
    return true;
}
