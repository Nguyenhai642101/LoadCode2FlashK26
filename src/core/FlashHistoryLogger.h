#pragma once

#include <QDate>
#include <QDateTime>
#include <QMetaType>
#include <QString>
#include <cstdint>

struct FlashHistoryEntry {
    QDateTime timestamp;
    QString bootBinName;
    qint64 bootBinSizeBytes = 0;
    uint32_t bootBinCrc32 = 0;
    QString jedecId;
    double durationSec = 0.0;
    bool success = false;
    QString summary;
};

Q_DECLARE_METATYPE(FlashHistoryEntry)

class FlashHistoryLogger {
public:
    static QString defaultLogsDirectory();
    static QString dailyCsvFilePath(const QDate &date = QDate::currentDate(),
                                    const QString &customLogsDir = QString());
    static QString escapeCsvField(const QString &field);
    static bool appendEntry(const FlashHistoryEntry &entry,
                            const QString &customLogsDir = QString(),
                            QString *outFilePath = nullptr,
                            QString *outError = nullptr);
};
