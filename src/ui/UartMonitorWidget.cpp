#include "UartMonitorWidget.h"
#include "ui_UartMonitorWidget.h"

#include <QDateTime>
#include <QFile>
#include <QFileDialog>
#include <QFont>
#include <QMessageBox>
#include <QRegularExpression>
#include <QTextCursor>

UartMonitorWidget::UartMonitorWidget(QWidget *parent)
    : QWidget(parent)
    , ui(new Ui::UartMonitorWidget)
    , m_serial(new QSerialPort(this))
{
    ui->setupUi(this);

    QFont mono;
    mono.setFamilies({QStringLiteral("Consolas"), QStringLiteral("Courier New")});
    mono.setPointSize(9);
    mono.setStyleHint(QFont::Monospace);
    ui->consoleEdit->setFont(mono);
    ui->txEdit->setFont(mono);

    connect(ui->clearBtn, &QPushButton::clicked, ui->consoleEdit, &QPlainTextEdit::clear);
    connect(ui->saveBtn, &QPushButton::clicked, this, &UartMonitorWidget::onSaveLog);
    connect(ui->sendBtn, &QPushButton::clicked, this, &UartMonitorWidget::onSendLine);
    connect(ui->txEdit, &QLineEdit::returnPressed, this, &UartMonitorWidget::onSendLine);

    connect(m_serial, &QSerialPort::readyRead, this, &UartMonitorWidget::onReadyRead);
    connect(m_serial, &QSerialPort::errorOccurred, this, &UartMonitorWidget::onPortError);

    updateUiState(false);
}

UartMonitorWidget::~UartMonitorWidget()
{
    disconnectPort();
    delete ui;
}

QString UartMonitorWidget::sanitizeSerialText(const QByteArray &raw)
{
    /* Strip embedded NUL bytes (common during board reset) before UTF-8 decode */
    QByteArray cleaned;
    cleaned.reserve(raw.size());
    for (char c : raw) {
        if (c != '\0' && c != '\r') {
            cleaned.append(c);
        }
    }
    QString text = QString::fromUtf8(cleaned);
    /* Strip ANSI CSI terminal escape sequences (e.g. U-Boot/Linux color codes) */
    static const QRegularExpression ansiRe(QStringLiteral("\\x1b\\[[0-9;?]*[ -/]*[@-~]"));
    text.remove(ansiRe);
    return text;
}

bool UartMonitorWidget::connectToPort(const QString &portName, int baudRate, QString *outError)
{
    if (m_serial->isOpen()) {
        if (m_serial->portName().compare(portName, Qt::CaseInsensitive) == 0 &&
            m_serial->baudRate() == baudRate) {
            return true;
        }
        m_serial->close();
    }

    if (portName.isEmpty()) {
        const QString err = QStringLiteral("No COM port selected.");
        if (outError) *outError = err;
        updateUiState(false);
        emit connectionStateChanged(false, QString(), err);
        return false;
    }

    m_serial->setPortName(portName);
    m_serial->setBaudRate(baudRate > 0 ? baudRate : 115200);
    m_serial->setDataBits(QSerialPort::Data8);
    m_serial->setParity(QSerialPort::NoParity);
    m_serial->setStopBits(QSerialPort::OneStop);
    m_serial->setFlowControl(QSerialPort::NoFlowControl);

    if (!m_serial->open(QIODevice::ReadWrite)) {
        const QString err = QStringLiteral("Unable to open %1: %2").arg(portName, m_serial->errorString());
        if (outError) *outError = err;
        appendSystemNote(err);
        updateUiState(false);
        emit connectionStateChanged(false, portName, err);
        return false;
    }

    appendSystemNote(QStringLiteral("Connected to %1 (%2 8N1).").arg(portName).arg(m_serial->baudRate()));
    updateUiState(true);
    emit connectionStateChanged(true, portName, QString());
    return true;
}

void UartMonitorWidget::disconnectPort()
{
    if (m_serial->isOpen()) {
        const QString name = m_serial->portName();
        m_serial->close();
        appendSystemNote(QStringLiteral("Disconnected from %1.").arg(name));
        updateUiState(false);
        emit connectionStateChanged(false, name, QString());
    } else {
        updateUiState(false);
    }
}

bool UartMonitorWidget::isConnected() const
{
    return m_serial && m_serial->isOpen();
}

QString UartMonitorWidget::connectedPortName() const
{
    return isConnected() ? m_serial->portName() : QString();
}

QString UartMonitorWidget::consoleText() const
{
    return ui->consoleEdit->toPlainText();
}

void UartMonitorWidget::onReadyRead()
{
    const QByteArray data = m_serial->readAll();
    if (data.isEmpty()) {
        return;
    }
    const QString text = sanitizeSerialText(data);
    if (text.isEmpty()) {
        return;
    }
    ui->consoleEdit->moveCursor(QTextCursor::End);
    ui->consoleEdit->insertPlainText(text);
    ui->consoleEdit->moveCursor(QTextCursor::End);
}

void UartMonitorWidget::onPortError(QSerialPort::SerialPortError err)
{
    if (err == QSerialPort::NoError || err == QSerialPort::TimeoutError) {
        return;
    }
    if (m_serial->isOpen()) {
        const QString name = m_serial->portName();
        const QString msg = QStringLiteral("Serial connection lost (%1): %2").arg(name, m_serial->errorString());
        appendSystemNote(msg);
        m_serial->close();
        updateUiState(false);
        emit connectionStateChanged(false, name, msg);
    }
}

void UartMonitorWidget::onSendLine()
{
    if (!m_serial->isOpen()) {
        return;
    }
    QByteArray out = ui->txEdit->text().toUtf8();
    out.append("\r\n");
    m_serial->write(out);
    ui->txEdit->clear();
}

void UartMonitorWidget::onSaveLog()
{
    QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("Save UART Console Log"),
        QStringLiteral("k26_uart_%1.txt").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss"))),
        QStringLiteral("Text Files (*.txt)"));
    if (path.isEmpty()) {
        return;
    }
    if (path.endsWith(QLatin1String(".log"), Qt::CaseInsensitive)) {
        path.chop(4);
    }
    if (!path.endsWith(QLatin1String(".txt"), Qt::CaseInsensitive)) {
        path += QStringLiteral(".txt");
    }
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        QMessageBox::warning(this, QStringLiteral("Save Failed"), f.errorString());
        return;
    }
    f.write(ui->consoleEdit->toPlainText().toUtf8());
}

void UartMonitorWidget::updateUiState(bool connected)
{
    ui->txEdit->setEnabled(connected);
    ui->sendBtn->setEnabled(connected);
    if (connected) {
        ui->statusLabel->setText(QStringLiteral("UART Console: Connected (%1 @ %2 8N1)")
                                     .arg(m_serial->portName()).arg(m_serial->baudRate()));
        ui->statusLabel->setStyleSheet(QStringLiteral("background: transparent; color: #9CDCFE; font-weight: 500;"));
    } else {
        ui->statusLabel->setText(QStringLiteral("UART Console: Not Connected (select port & click Connect above)"));
        ui->statusLabel->setStyleSheet(QStringLiteral("background: transparent; color: #A6A6A6; font-weight: 500;"));
    }
}

void UartMonitorWidget::appendSystemNote(const QString &note)
{
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss"));
    ui->consoleEdit->appendPlainText(QStringLiteral("[%1] --- %2 ---").arg(stamp, note));
}
