#pragma once

#include <QSerialPort>
#include <QWidget>

QT_BEGIN_NAMESPACE
namespace Ui {
class UartMonitorWidget;
}
QT_END_NAMESPACE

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
    Ui::UartMonitorWidget *ui = nullptr;
    QSerialPort *m_serial = nullptr;

    void updateUiState(bool connected);
    void appendSystemNote(const QString &note);
};
