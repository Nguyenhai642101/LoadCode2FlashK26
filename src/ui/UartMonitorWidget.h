#pragma once

#include <QWidget>
#include <QSerialPort>

class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;

class UartMonitorWidget : public QWidget {
    Q_OBJECT
public:
    explicit UartMonitorWidget(QWidget *parent = nullptr);
    ~UartMonitorWidget() override;

    static QString sanitizeSerialText(const QByteArray &raw);

    bool connectToPort(const QString &portName, int baudRate = 115200, QString *outError = nullptr);
    void disconnectPort();
    bool isConnected() const;
    QString connectedPortName() const;
    QString consoleText() const;

signals:
    void connectionStateChanged(bool connected, const QString &portName, const QString &errorMsg);

private slots:
    void onReadyRead();
    void onPortError(QSerialPort::SerialPortError err);
    void onSendLine();
    void onSaveLog();

private:
    QSerialPort *m_serial = nullptr;
    QLabel *m_statusLabel = nullptr;
    QPushButton *m_clearBtn = nullptr;
    QPushButton *m_saveBtn = nullptr;
    QPlainTextEdit *m_console = nullptr;
    QLineEdit *m_txEdit = nullptr;
    QPushButton *m_sendBtn = nullptr;

    void updateUiState(bool connected);
    void appendSystemNote(const QString &note);
};
