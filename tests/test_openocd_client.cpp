#include <QtTest>
#include <QTcpServer>
#include <QTcpSocket>
#include <QElapsedTimer>
#include <atomic>
#include "core/OpenOcdClient.h"

class MockTclServer : public QObject {
    Q_OBJECT
public:
    explicit MockTclServer(QObject *parent = nullptr)
        : QObject(parent)
        , m_server(new QTcpServer(this))
    {
        connect(m_server, &QTcpServer::newConnection, this, &MockTclServer::onNewConn);
    }

    bool start() { return m_server->listen(QHostAddress::LocalHost, 0); }
    quint16 port() const { return m_server->serverPort(); }

private slots:
    void onNewConn()
    {
        QTcpSocket *sock = m_server->nextPendingConnection();
        connect(sock, &QTcpSocket::readyRead, this, [this, sock]() {
            m_buf.append(sock->readAll());
            int idx = -1;
            while ((idx = m_buf.indexOf('\x1a')) >= 0) {
                const QString cmd = QString::fromUtf8(m_buf.left(idx)).trimmed();
                m_buf.remove(0, idx + 1);
                if (cmd == QLatin1String("stall_forever")) {
                    /* Intentionally never reply to test instant abort! */
                    continue;
                }
                const QString reply = handleCmd(cmd);
                QByteArray out = reply.toUtf8();
                out.append('\x1a');
                sock->write(out);
                sock->flush();
            }
        });
    }

private:
    QString handleCmd(const QString &cmd)
    {
        if (cmd == QLatin1String("trigger_tcl_err")) {
            return QStringLiteral("ERR: JTAG-DP STICKY ERROR");
        }
        if (cmd.startsWith(QLatin1String("k26_write32 "))) {
            const QStringList parts = cmd.split(QLatin1Char(' '), Qt::SkipEmptyParts);
            if (parts.size() == 3) {
                m_mem[parts[1].toUInt(nullptr, 0)] = parts[2].toUInt(nullptr, 0);
            }
            return QStringLiteral("OK");
        }
        if (cmd.startsWith(QLatin1String("k26_read32 "))) {
            const QStringList parts = cmd.split(QLatin1Char(' '), Qt::SkipEmptyParts);
            const uint32_t addr = parts.value(1).toUInt(nullptr, 0);
            return QStringLiteral("0x%1").arg(m_mem.value(addr, 0U), 8, 16, QLatin1Char('0'));
        }
        return QStringLiteral("ECHO:") + cmd;
    }

    QTcpServer *m_server = nullptr;
    QByteArray m_buf;
    QHash<uint32_t, uint32_t> m_mem;
};

class TestOpenOcdClient : public QObject {
    Q_OBJECT
private slots:
    void testFreeLocalPort()
    {
        const quint16 p = OpenOcdClient::findFreeLocalPort();
        QVERIFY(p >= 1024);
    }

    void testTclFramingReadWriteHighBitAndErrPrefix()
    {
        MockTclServer server;
        QVERIFY(server.start());

        QThread clientThread;
        OpenOcdClient client;
        client.moveToThread(&clientThread);
        clientThread.start();

        bool ok = false;
        bool errRejected = false;
        QString err, errMsg, resp;
        uint32_t readBack = 0;
        QEventLoop loop;

        QMetaObject::invokeMethod(&client, [&]() {
            ok = client.connectToExisting(QStringLiteral("127.0.0.1"), server.port(), 2000, &err);
            if (ok) ok = client.execute(QStringLiteral("k26_force_jtag_boot"), &resp, 2000, &err);
            /* High bit set (0xDEADBEEF) tests unsigned 32-bit parsing */
            if (ok) ok = client.writeU32(0xFFFE0008U, 0xDEADBEEFU, &err);
            if (ok) ok = client.readU32(0xFFFE0008U, &readBack, &err);
            if (ok) {
                QString dummy;
                errRejected = !client.execute(QStringLiteral("trigger_tcl_err"), &dummy, 2000, &errMsg);
            }
            client.disconnectAndStop();
            QMetaObject::invokeMethod(&loop, "quit", Qt::QueuedConnection);
        }, Qt::QueuedConnection);

        QTimer::singleShot(5000, &loop, &QEventLoop::quit);
        loop.exec();

        clientThread.quit();
        clientThread.wait();

        QVERIFY2(ok, qPrintable(err));
        QCOMPARE(resp, QStringLiteral("ECHO:k26_force_jtag_boot"));
        QCOMPARE(readBack, 0xDEADBEEFU);
        QVERIFY(errRejected);
        QVERIFY(errMsg.contains(QLatin1String("STICKY ERROR")));
    }

    void testInstantAbortDuringBlockedExecute()
    {
        MockTclServer server;
        QVERIFY(server.start());

        std::atomic<bool> abortFlag{false};
        QThread clientThread;
        OpenOcdClient client;
        client.setAbortFlag(&abortFlag);
        client.moveToThread(&clientThread);
        clientThread.start();

        bool execOk = true;
        QString err;
        qint64 elapsedMs = 0;
        QEventLoop loop;

        QTimer::singleShot(150, this, [&]() { abortFlag.store(true); });

        QMetaObject::invokeMethod(&client, [&]() {
            QElapsedTimer t;
            t.start();
            if (client.connectToExisting(QStringLiteral("127.0.0.1"), server.port(), 2000, &err)) {
                QString resp;
                execOk = client.execute(QStringLiteral("stall_forever"), &resp, 15000, &err);
                client.disconnectAndStop();
            }
            elapsedMs = t.elapsed();
            QMetaObject::invokeMethod(&loop, "quit", Qt::QueuedConnection);
        }, Qt::QueuedConnection);

        QTimer::singleShot(5000, &loop, &QEventLoop::quit);
        loop.exec();

        clientThread.quit();
        clientThread.wait();

        QVERIFY(!execOk);
        QVERIFY(err.contains(QLatin1String("aborted")));
        QVERIFY2(elapsedMs < 1500, qPrintable(QStringLiteral("Abort took too long: %1 ms").arg(elapsedMs)));
    }
};

QTEST_MAIN(TestOpenOcdClient)
#include "test_openocd_client.moc"
