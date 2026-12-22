#include "UartMonitorWidget.h"

#include <QDateTime>
#include <QFile>
#include <QFileDialog>
#include <QFont>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QTextCursor>
#include <QVBoxLayout>

UartMonitorWidget::UartMonitorWidget(QWidget *parent)
    : QWidget(parent)
    , m_serial(new QSerialPort(this))
{
    setStyleSheet(QStringLiteral("UartMonitorWidget { background-color: #1E1E1E; }"));
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(8, 8, 8, 8);
    root->setSpacing(6);

    /* Minimal VS Code terminal toolbar — COM port connection is handled by the unified top bar */
    auto *bar = new QHBoxLayout();
    bar->setSpacing(8);

    m_statusLabel = new QLabel(QStringLiteral("UART Console: Not Connected (use the Connect button above)"), this);
    m_statusLabel->setStyleSheet(QStringLiteral("background: transparent; color: #A6A6A6; font-weight: 500;"));
    bar->addWidget(m_statusLabel);

    bar->addStretch();

    m_clearBtn = new QPushButton(QStringLiteral("Clear"), this);
    m_saveBtn = new QPushButton(QStringLiteral("Save Log..."), this);
    bar->addWidget(m_clearBtn);
    bar->addWidget(m_saveBtn);
    root->addLayout(bar);

    m_console = new QPlainTextEdit(this);
    m_console->setReadOnly(true);
    m_console->setMaximumBlockCount(10000);
    QFont mono;
    mono.setFamilies({QStringLiteral("Consolas"), QStringLiteral("Courier New")});
    mono.setPointSize(9);
    mono.setStyleHint(QFont::Monospace);
    m_console->setFont(mono);
    m_console->setStyleSheet(QStringLiteral(
        "QPlainTextEdit { background-color: #181818; color: #CCCCCC; border: 1px solid #3E3E42; border-radius: 3px; "
        "font-family: 'Consolas', 'Courier New', monospace; font-size: 12px; "
        "selection-background-color: #264F78; selection-color: #FFFFFF; }"));
    root->addWidget(m_console, 1);

    auto *txRow = new QHBoxLayout();
    m_txEdit = new QLineEdit(this);
    m_txEdit->setFont(mono);
    m_txEdit->setStyleSheet(QStringLiteral(
        "QLineEdit { font-family: 'Consolas', 'Courier New', monospace; font-size: 12px; }"));
    m_txEdit->setPlaceholderText(QStringLiteral("Type command and press Enter to send to board UART console..."));
    m_sendBtn = new QPushButton(QStringLiteral("Send"), this);
    txRow->addWidget(m_txEdit, 1);
    txRow->addWidget(m_sendBtn);
    root->addLayout(txRow);

    connect(m_clearBtn, &QPushButton::clicked, m_console, &QPlainTextEdit::clear);
    connect(m_saveBtn, &QPushButton::clicked, this, &UartMonitorWidget::onSaveLog);
    connect(m_sendBtn, &QPushButton::clicked, this, &UartMonitorWidget::onSendLine);
    connect(m_txEdit, &QLineEdit::returnPressed, this, &UartMonitorWidget::onSendLine);

    connect(m_serial, &QSerialPort::readyRead, this, &UartMonitorWidget::onReadyRead);
    connect(m_serial, &QSerialPort::errorOccurred, this, &UartMonitorWidget::onPortError);

    updateUiState(false);
}

UartMonitorWidget::~UartMonitorWidget()
{
    disconnectPort();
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
    return m_console->toPlainText();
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
    m_console->moveCursor(QTextCursor::End);
    m_console->insertPlainText(text);
    m_console->moveCursor(QTextCursor::End);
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
    QByteArray out = m_txEdit->text().toUtf8();
    out.append("\r\n");
    m_serial->write(out);
    m_txEdit->clear();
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
    f.write(m_console->toPlainText().toUtf8());
}

void UartMonitorWidget::updateUiState(bool connected)
{
    m_txEdit->setEnabled(connected);
    m_sendBtn->setEnabled(connected);
    if (connected) {
        m_statusLabel->setText(QStringLiteral("UART Console: Connected (%1 @ %2 8N1)")
                                   .arg(m_serial->portName()).arg(m_serial->baudRate()));
        m_statusLabel->setStyleSheet(QStringLiteral("background: transparent; color: #9CDCFE; font-weight: 500;"));
    } else {
        m_statusLabel->setText(QStringLiteral("UART Console: Not Connected (select port & click Connect above)"));
        m_statusLabel->setStyleSheet(QStringLiteral("background: transparent; color: #A6A6A6; font-weight: 500;"));
    }
}

void UartMonitorWidget::appendSystemNote(const QString &note)
{
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss"));
    m_console->appendPlainText(QStringLiteral("[%1] --- %2 ---").arg(stamp, note));
}
