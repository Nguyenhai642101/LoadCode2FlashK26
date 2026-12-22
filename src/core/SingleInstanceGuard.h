#pragma once

#include <QObject>
#include <QString>

class QLocalServer;

class SingleInstanceGuard : public QObject {
    Q_OBJECT
public:
    explicit SingleInstanceGuard(const QString &instanceKey = QStringLiteral("K26Flasher_SingleInstance_v1"),
                                 QObject *parent = nullptr);
    ~SingleInstanceGuard() override;

    SingleInstanceGuard(const SingleInstanceGuard &) = delete;
    SingleInstanceGuard &operator=(const SingleInstanceGuard &) = delete;

    /* Returns true if this is the primary instance; false if another instance is already running
     * (in which case an activation ping is sent to bring the existing window to the foreground). */
    bool tryLock();
    void unlock();
    bool isLocked() const { return m_locked; }

signals:
    void secondInstanceActivated();

private slots:
    void onIncomingConnection();

private:
    QString m_instanceKey;
    QLocalServer *m_server = nullptr;
    void *m_mutexHandle = nullptr;
    bool m_locked = false;

    void notifyPrimaryInstance() const;
};
