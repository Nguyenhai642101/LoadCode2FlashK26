#pragma once

#include <QObject>
#include <QProcess>
#include <QTcpSocket>
#include <QString>
#include <QStringList>
#include <atomic>
#include <cstdint>

class OpenOcdClient : public QObject {
    Q_OBJECT
public:
    explicit OpenOcdClient(QObject *parent = nullptr);
    ~OpenOcdClient() override;

    void setAbortFlag(const std::atomic<bool> *abortFlag) { m_abortFlag = abortFlag; }

    /* Spawn bundled openocd.exe and connect to its Tcl TCP port (0 = auto-pick free port) */
    bool startAndConnect(const QString &openOcdExe,
                         const QStringList &scriptSearchDirs,
                         const QString &interfaceCfgPath,
                         const QString &targetCfgPath,
                         const QString &procsTclPath,
                         int adapterSpeedKhz,
                         quint16 tclPort = 0,
                         int connectTimeoutMs = 10000,
                         QString *outError = nullptr);

    /* Connect to an already-running OpenOCD Tcl server (used by unit/integration tests) */
    bool connectToExisting(const QString &host, quint16 port,
                           int timeoutMs = 5000, QString *outError = nullptr);

    void disconnectAndStop();
    bool isConnected() const;

    /* Synchronous Tcl RPC (framed with 0x1A per OpenOCD Tcl server protocol) */
    bool execute(const QString &tclCommand, QString *outResponse,
                 int timeoutMs = 15000, QString *outError = nullptr);

    bool readU32(uint32_t addr, uint32_t *outValue, QString *outError = nullptr);
    bool writeU32(uint32_t addr, uint32_t value, QString *outError = nullptr);

    QString lastStderrSummary() const { return m_recentStderr; }
    static quint16 findFreeLocalPort();

signals:
    void logLine(const QString &line, bool isError);

private:
    QProcess *m_process = nullptr;
    QTcpSocket *m_socket = nullptr;
    QString m_recentStderr;
    const std::atomic<bool> *m_abortFlag = nullptr;

    bool isAborted() const { return m_abortFlag && m_abortFlag->load(); }
    void drainProcessOutput();
};
