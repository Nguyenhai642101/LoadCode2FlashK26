#include "OpenOcdClient.h"

#include <QDir>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QRegularExpression>
#include <QTcpServer>
#include <QThread>

OpenOcdClient::OpenOcdClient(QObject *parent)
    : QObject(parent)
{
}

OpenOcdClient::~OpenOcdClient()
{
    disconnectAndStop();
}

quint16 OpenOcdClient::findFreeLocalPort()
{
    QTcpServer probe;
    if (probe.listen(QHostAddress::LocalHost, 0)) {
        return probe.serverPort();
    }
    return 6666;
}

bool OpenOcdClient::startAndConnect(const QString &openOcdExe,
                                    const QStringList &scriptSearchDirs,
                                    const QString &interfaceCfgPath,
                                    const QString &targetCfgPath,
                                    const QString &procsTclPath,
                                    int adapterSpeedKhz,
                                    quint16 tclPort,
                                    int connectTimeoutMs,
                                    QString *outError)
{
    disconnectAndStop();
    m_recentStderr.clear();

    if (tclPort == 0) {
        tclPort = findFreeLocalPort();
    }

    m_process = new QProcess(this);
    QStringList args;
    for (const QString &dir : scriptSearchDirs) {
        if (!dir.isEmpty()) {
            args << QStringLiteral("-s") << QDir::fromNativeSeparators(dir);
        }
    }
    args << QStringLiteral("-f") << QDir::fromNativeSeparators(interfaceCfgPath)
         << QStringLiteral("-f") << QDir::fromNativeSeparators(targetCfgPath)
         << QStringLiteral("-f") << QDir::fromNativeSeparators(procsTclPath)
         << QStringLiteral("-c") << QStringLiteral("adapter speed %1").arg(adapterSpeedKhz)
         << QStringLiteral("-c") << QStringLiteral("tcl_port %1").arg(tclPort)
         << QStringLiteral("-c") << QStringLiteral("gdb_port disabled")
         << QStringLiteral("-c") << QStringLiteral("telnet_port disabled")
         << QStringLiteral("-c") << QStringLiteral("init");

    emit logLine(QStringLiteral("[OpenOCD] Starting on Tcl port %1 (speed %2 kHz)").arg(tclPort).arg(adapterSpeedKhz), false);

    m_process->start(openOcdExe, args);
    if (!m_process->waitForStarted(5000)) {
        const QString err = QStringLiteral("Failed to start OpenOCD (%1): %2")
                                .arg(openOcdExe, m_process->errorString());
        if (outError) *outError = err;
        disconnectAndStop();
        return false;
    }

    /* Poll until Tcl TCP server port accepts connection, OpenOCD exits early, or abort is requested */
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < connectTimeoutMs) {
        drainProcessOutput();

        if (isAborted()) {
            if (outError) *outError = QStringLiteral("Flashing aborted by user.");
            disconnectAndStop();
            return false;
        }

        if (m_process->state() == QProcess::NotRunning) {
            drainProcessOutput();
            QString hint;
            if (m_recentStderr.contains(QLatin1String("LIBUSB_ERROR_NOT_SUPPORTED"), Qt::CaseInsensitive) ||
                m_recentStderr.contains(QLatin1String("unable to open ftdi device"), Qt::CaseInsensitive) ||
                m_recentStderr.contains(QLatin1String("no device found"), Qt::CaseInsensitive)) {
                hint = QStringLiteral(" — JTAG port not detected or JTAG IC driver (WinUSB) is not installed.");
            }
            const QString err = QStringLiteral("OpenOCD exited unexpectedly (code %1)%2")
                                    .arg(m_process->exitCode()).arg(hint);
            if (outError) *outError = err;
            disconnectAndStop();
            return false;
        }

        QString connErr;
        if (connectToExisting(QStringLiteral("127.0.0.1"), tclPort, 200, &connErr)) {
            drainProcessOutput();
            return true;
        }
        QThread::msleep(100);
    }

    drainProcessOutput();
    if (outError) {
        *outError = QStringLiteral("Timed out waiting for OpenOCD Tcl server on port %1.").arg(tclPort);
    }
    disconnectAndStop();
    return false;
}

bool OpenOcdClient::connectToExisting(const QString &host, quint16 port,
                                      int timeoutMs, QString *outError)
{
    if (m_socket) {
        m_socket->abort();
        delete m_socket;
        m_socket = nullptr;
    }

    m_socket = new QTcpSocket(this);
    m_socket->connectToHost(host, port);
    if (!m_socket->waitForConnected(timeoutMs)) {
        if (outError) {
            *outError = QStringLiteral("TCP connect failed (%1:%2): %3")
                            .arg(host).arg(port).arg(m_socket->errorString());
        }
        m_socket->abort();
        delete m_socket;
        m_socket = nullptr;
        return false;
    }
    return true;
}

void OpenOcdClient::disconnectAndStop()
{
    if (m_socket) {
        if (m_socket->state() == QAbstractSocket::ConnectedState && m_process) {
            QByteArray shutdownCmd = "shutdown\x1a";
            m_socket->write(shutdownCmd);
            m_socket->waitForBytesWritten(250);
        }
        m_socket->disconnectFromHost();
        if (m_socket->state() != QAbstractSocket::UnconnectedState) {
            m_socket->waitForDisconnected(250);
        }
        m_socket->abort();
        delete m_socket;
        m_socket = nullptr;
    }

    if (m_process) {
        drainProcessOutput();
        if (m_process->state() != QProcess::NotRunning) {
            m_process->terminate();
            if (!m_process->waitForFinished(1000)) {
                m_process->kill();
                m_process->waitForFinished(1000);
            }
        }
        drainProcessOutput();
        delete m_process;
        m_process = nullptr;
    }
}

bool OpenOcdClient::isConnected() const
{
    return m_socket && m_socket->state() == QAbstractSocket::ConnectedState;
}

bool OpenOcdClient::execute(const QString &tclCommand, QString *outResponse,
                            int timeoutMs, QString *outError)
{
    if (!isConnected()) {
        if (outError) *outError = QStringLiteral("Not connected to OpenOCD.");
        return false;
    }
    if (isAborted()) {
        if (outError) *outError = QStringLiteral("Flashing aborted by user.");
        return false;
    }

    QByteArray payload = tclCommand.toUtf8();
    payload.append('\x1a');

    if (m_socket->write(payload) != payload.size() || !m_socket->waitForBytesWritten(5000)) {
        if (outError) {
            *outError = QStringLiteral("Failed writing Tcl command: %1").arg(m_socket->errorString());
        }
        return false;
    }

    QByteArray rxBuf;
    QElapsedTimer timer;
    timer.start();

    while (timer.elapsed() < timeoutMs) {
        drainProcessOutput();

        if (isAborted()) {
            if (outError) *outError = QStringLiteral("Flashing aborted by user.");
            return false;
        }

        if (m_process && m_process->state() == QProcess::NotRunning) {
            drainProcessOutput();
            if (outError) {
                *outError = QStringLiteral("OpenOCD terminated unexpectedly during command: %1").arg(tclCommand);
            }
            return false;
        }

        const int eomIdx = rxBuf.indexOf('\x1a');
        if (eomIdx >= 0) {
            const QString resp = QString::fromUtf8(rxBuf.left(eomIdx)).trimmed();
            if (resp.startsWith(QLatin1String("ERR:"))) {
                if (outError) {
                    *outError = resp.mid(4).trimmed();
                }
                return false;
            }
            if (outResponse) {
                *outResponse = resp;
            }
            return true;
        }

        const qint64 remaining = timeoutMs - timer.elapsed();
        if (remaining <= 0) {
            break;
        }
        const int waitSlice = static_cast<int>(qMin<qint64>(remaining, 100));
        if (m_socket->bytesAvailable() > 0 || m_socket->waitForReadyRead(waitSlice)) {
            rxBuf.append(m_socket->readAll());
        } else if (m_socket->state() != QAbstractSocket::ConnectedState) {
            if (outError) {
                *outError = QStringLiteral("OpenOCD Tcl connection dropped during command: %1").arg(tclCommand);
            }
            return false;
        }
    }

    if (outError) {
        *outError = QStringLiteral("Timed out (%1 ms) executing OpenOCD command: %2")
                        .arg(timeoutMs).arg(tclCommand);
    }
    return false;
}

bool OpenOcdClient::readU32(uint32_t addr, uint32_t *outValue, QString *outError)
{
    QString resp;
    const QString cmd = QStringLiteral("k26_read32 0x%1").arg(addr, 8, 16, QLatin1Char('0'));
    if (!execute(cmd, &resp, 5000, outError)) {
        return false;
    }

    bool ok = false;
    const QString token = resp.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts).value(0);
    uint32_t val = token.toUInt(&ok, 0);
    if (!ok) {
        if (outError) {
            *outError = QStringLiteral("Unexpected k26_read32 response for 0x%1: '%2'")
                            .arg(QString::number(addr, 16).rightJustified(8, QLatin1Char('0')).toUpper(), resp);
        }
        return false;
    }
    if (outValue) *outValue = val;
    return true;
}

bool OpenOcdClient::writeU32(uint32_t addr, uint32_t value, QString *outError)
{
    QString resp;
    const QString cmd = QStringLiteral("k26_write32 0x%1 0x%2")
                            .arg(addr, 8, 16, QLatin1Char('0'))
                            .arg(value, 8, 16, QLatin1Char('0'));
    return execute(cmd, &resp, 5000, outError);
}

void OpenOcdClient::drainProcessOutput()
{
    if (!m_process) {
        return;
    }
    const QByteArray out = m_process->readAllStandardOutput();
    if (!out.isEmpty()) {
        const QStringList lines = QString::fromUtf8(out).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        for (const QString &l : lines) {
            emit logLine(QStringLiteral("[OpenOCD] ") + l.trimmed(), false);
        }
    }
    const QByteArray err = m_process->readAllStandardError();
    if (!err.isEmpty()) {
        const QString text = QString::fromUtf8(err);
        m_recentStderr += text;
        if (m_recentStderr.size() > 4096) {
            m_recentStderr = m_recentStderr.right(4096);
        }
        const QStringList lines = text.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        for (const QString &l : lines) {
            const QString trimmed = l.trimmed();
            const bool isErr = trimmed.startsWith(QLatin1String("Error:"), Qt::CaseInsensitive);
            emit logLine(QStringLiteral("[OpenOCD] ") + trimmed, isErr);
        }
    }
}
