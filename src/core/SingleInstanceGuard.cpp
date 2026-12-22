#include "SingleInstanceGuard.h"

#include <QLocalServer>
#include <QLocalSocket>
#include <memory>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

SingleInstanceGuard::SingleInstanceGuard(const QString &instanceKey, QObject *parent)
    : QObject(parent)
    , m_instanceKey(instanceKey)
{
}

SingleInstanceGuard::~SingleInstanceGuard()
{
    unlock();
}

bool SingleInstanceGuard::tryLock()
{
    if (m_locked) {
        return true;
    }

#ifdef Q_OS_WIN
    const QString mutexName = QStringLiteral("Local\\") + m_instanceKey + QStringLiteral("_Mutex");
    HANDLE hMutex = CreateMutexW(nullptr, FALSE, reinterpret_cast<const wchar_t *>(mutexName.utf16()));
    if (!hMutex) {
        return true; /* Fail open if OS cannot create mutex */
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(hMutex);
        notifyPrimaryInstance();
        return false;
    }
    m_mutexHandle = hMutex;
#endif

    const QString pipeName = m_instanceKey + QStringLiteral("_IPC");
    QLocalServer::removeServer(pipeName);
    m_server = new QLocalServer(this);
    connect(m_server, &QLocalServer::newConnection, this, &SingleInstanceGuard::onIncomingConnection);
    if (!m_server->listen(pipeName)) {
#ifndef Q_OS_WIN
        /* Non-Windows fallback: if server already active, ping it and decline */
        delete m_server;
        m_server = nullptr;
        notifyPrimaryInstance();
        return false;
#endif
    }

    m_locked = true;
    return true;
}

void SingleInstanceGuard::unlock()
{
    if (m_server) {
        m_server->close();
        delete m_server;
        m_server = nullptr;
    }
#ifdef Q_OS_WIN
    if (m_mutexHandle) {
        CloseHandle(static_cast<HANDLE>(m_mutexHandle));
        m_mutexHandle = nullptr;
    }
#endif
    m_locked = false;
}

void SingleInstanceGuard::notifyPrimaryInstance() const
{
    const QString pipeName = m_instanceKey + QStringLiteral("_IPC");
    QLocalSocket sock;
    sock.connectToServer(pipeName, QIODevice::ReadWrite);
    if (sock.waitForConnected(800)) {
        sock.write("RAISE\n");
        sock.flush();
        sock.waitForBytesWritten(500);
        sock.disconnectFromServer();
    }
}

void SingleInstanceGuard::onIncomingConnection()
{
    while (m_server && m_server->hasPendingConnections()) {
        QLocalSocket *client = m_server->nextPendingConnection();
        if (!client) {
            continue;
        }
        auto handled = std::make_shared<bool>(false);
        auto handlePayload = [this, client, handled]() {
            if (*handled) {
                return;
            }
            const QByteArray payload = client->readAll();
            if (payload.contains("RAISE")) {
                *handled = true;
                emit secondInstanceActivated();
                client->disconnectFromServer();
            }
        };

        connect(client, &QLocalSocket::readyRead, this, handlePayload);
        connect(client, &QLocalSocket::disconnected, this, [this, client, handled, handlePayload]() {
            handlePayload();
            /* If a rapid peer wrote RAISE and closed before Windows Pipe delivered readyRead,
             * any client connecting to this private UserAccessOption IPC pipe is a 2nd instance. */
            if (!*handled) {
                *handled = true;
                emit secondInstanceActivated();
            }
            client->deleteLater();
        });

        /* Drain immediately if bytes are already buffered */
        if (client->bytesAvailable() > 0) {
            handlePayload();
        } else if (client->state() == QLocalSocket::UnconnectedState) {
            if (!*handled) {
                *handled = true;
                emit secondInstanceActivated();
            }
            client->deleteLater();
        }
    }
}
