#include "MainWindow.h"
#include "DriverSetupDialog.h"
#include "PortComboBox.h"
#include "StepChecklistWidget.h"
#include "ThemeLoader.h"
#include "UartMonitorWidget.h"
#include "ui_MainWindow.h"

#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMetaType>
#include <QPushButton>
#include <QSerialPortInfo>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QStyle>
#include <QTextBrowser>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbt.h>
#endif

namespace {

/* Unified VS Code signature blue callout style shared identically across
 * Test JTAG PASS, Flash In Progress, Flash PASS, Verify-Only PASS, Erase-Only PASS */
QString vsCodeBlueBannerStyle()
{
    return QStringLiteral(
        "background: #183049; color: #FFFFFF; border: 1px solid #007ACC; border-left: 3px solid #3794FF; "
        "border-radius: 3px; font-family: 'Segoe UI', sans-serif; font-size: 12px; font-weight: 600;");
}

QString formatHumanBytes(qint64 bytes)
{
    if (bytes >= 1024LL * 1024LL) {
        return QStringLiteral("%1 MB").arg(static_cast<double>(bytes) / (1024.0 * 1024.0), 0, 'f', 2);
    }
    if (bytes >= 1024LL) {
        return QStringLiteral("%1 KB").arg(static_cast<double>(bytes) / 1024.0, 0, 'f', 1);
    }
    return QStringLiteral("%1 bytes").arg(bytes);
}
} // namespace

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , ui(new Ui::MainWindow)
{
    qRegisterMetaType<FlashJobConfig>("FlashJobConfig");
    qRegisterMetaType<FlashHistoryEntry>("FlashHistoryEntry");

    m_workerThread = new QThread(this);
    m_controller = new FlashController();
    m_controller->moveToThread(m_workerThread);

    connect(m_controller, &FlashController::stepUpdated, this, &MainWindow::onStepUpdated);
    connect(m_controller, &FlashController::progressUpdated, this, &MainWindow::onProgressUpdated);
    connect(m_controller, &FlashController::logMessage, this, &MainWindow::onLogMessage);
    connect(m_controller, &FlashController::flashHistoryReady, this, &MainWindow::onFlashHistoryReady);
    connect(m_controller, &FlashController::flashFinished, this, &MainWindow::onFlashFinished);
    connect(m_controller, &FlashController::jtagTestFinished, this, &MainWindow::onJtagTestFinished);
    connect(m_workerThread, &QThread::finished, m_controller, &QObject::deleteLater);

    m_workerThread->start();

    m_usbHotplugTimer = new QTimer(this);
    m_usbHotplugTimer->setSingleShot(true);
    m_usbHotplugTimer->setInterval(350);
    connect(m_usbHotplugTimer, &QTimer::timeout, this, &MainWindow::onUsbDeviceChanged);

    ui->setupUi(this);
    setupConnections();
    setupStatusBar();
    applyStyleSheet();
    loadSettings();
    refreshComPortList(m_config.uartPortName);
    probeJtagAndUpdateBanner(false);
    updateActionButtons();
}

MainWindow::~MainWindow()
{
    if (m_controller) {
        m_controller->requestAbort();
    }
    if (ui && ui->uartMonitor) {
        ui->uartMonitor->disconnectPort();
    }
    if (m_workerThread && m_workerThread->isRunning()) {
        m_workerThread->quit();
        m_workerThread->wait(5000);
    }
    delete ui;
}

bool MainWindow::isPortSelectorEnabled() const
{
    return ui && ui->portCombo && ui->portCombo->isEnabled();
}

void MainWindow::openPortDropdownForTest()
{
    if (ui && ui->portCombo) {
        ui->portCombo->showPopup();
        ui->portCombo->hidePopup();
    }
}

void MainWindow::setJtagConnectedForTest(bool connected, JtagDriverState jtagState)
{
    m_lastJtagProbe.state = jtagState;
    if (jtagState == JtagDriverState::ReadyWinUsb) {
        m_lastJtagProbe.summaryText = QStringLiteral("FT4232H Interface 0 (WinUSB Ready)");
        ui->driverAlertBar->setVisible(false);
    } else {
        ui->driverAlertBar->setVisible(true);
    }
    m_connected = connected;
    updateConnectionBadge();
    updateActionButtons();
}

bool MainWindow::isDriverAlertVisible() const
{
    return ui && ui->driverAlertBar && !ui->driverAlertBar->isHidden();
}

QString MainWindow::connectionStatusText() const
{
    return (ui && ui->connStatusBadge) ? ui->connStatusBadge->text() : QString();
}

QString MainWindow::flashPackageDisplayName() const
{
    return (ui && ui->pkgEdit) ? ui->pkgEdit->text() : QString();
}

QString MainWindow::flashPackageMetaText() const
{
    return (ui && ui->pkgMetaLabel) ? ui->pkgMetaLabel->text() : QString();
}

bool MainWindow::isStartFlashEnabled() const
{
    return ui && ui->startBtn && ui->startBtn->isEnabled();
}

bool MainWindow::isTestJtagEnabled() const
{
    return ui && ui->testJtagBtn && ui->testJtagBtn->isEnabled();
}

bool MainWindow::loadFlashPackage(const QString &flashPath, bool showErrorDialog)
{
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const FlashPackageInfo info = FlashPackage::inspectPackage(flashPath);
    QApplication::restoreOverrideCursor();

    if (!info.valid) {
        m_flashPkg = FlashPackageInfo{};
        ui->pkgEdit->clear();
        updatePackageDisplay();
        updateActionButtons();

        if (showErrorDialog) {
            QMessageBox::warning(
                this,
                QStringLiteral("Invalid Firmware Package"),
                QStringLiteral("This file is not a valid K26 .flash firmware file.\n"
                               "Please select another .flash file."));
        }
        return false;
    }

    m_flashPkg = info;
    /* Display ONLY package filename — never expose any internal/temp paths */
    ui->pkgEdit->setText(m_flashPkg.packageFileName);
    ui->pkgEdit->setToolTip(QDir::toNativeSeparators(m_flashPkg.packagePath));
    updatePackageDisplay();
    updateActionButtons();
    return true;
}

void MainWindow::triggerUsbHotplugRefresh()
{
    onUsbDeviceChanged();
}

void MainWindow::setTestTclEndpoint(quint16 port, const QString &flasherElfOverride, int pollIntervalMs)
{
    m_testTclPort = port;
    m_testFlasherElfOverride = flasherElfOverride;
    m_testPollIntervalMs = qMax(10, pollIntervalMs);
}

void MainWindow::startOperationForTest(FlashOperationMode mode, uint32_t eraseLengthBytes)
{
    launchQspiOperation(mode, eraseLengthBytes);
}

void MainWindow::startTestJtagForTest()
{
    onTestJtag();
}

void MainWindow::setDrawerTabIndex(int index)
{
    if (ui && ui->drawerTabs && index >= 0 && index < ui->drawerTabs->count()) {
        ui->drawerTabs->setCurrentIndex(index);
    }
}

QString MainWindow::flashLogText() const
{
    return (ui && ui->flashLog) ? ui->flashLog->toPlainText() : QString();
}

QString MainWindow::resultBannerText() const
{
    return (ui && ui->resultBanner) ? ui->resultBanner->text() : QString();
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (m_flashing) {
        const auto ans = QMessageBox::question(
            this, QStringLiteral("Operation In Progress"),
            QStringLiteral("A QSPI flash operation is currently active. Abort and exit?"),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (ans != QMessageBox::Yes) {
            event->ignore();
            return;
        }
        m_controller->requestAbort();
    }
    saveSettings();
    event->accept();
}

bool MainWindow::nativeEvent(const QByteArray &eventType, void *message, qintptr *result)
{
#ifdef Q_OS_WIN
    if (eventType == "windows_generic_MSG" || eventType == "windows_dispatcher_MSG") {
        auto *msg = static_cast<MSG *>(message);
        if (msg && msg->message == WM_DEVICECHANGE) {
            const WPARAM ev = msg->wParam;
            if (ev == DBT_DEVICEARRIVAL ||
                ev == DBT_DEVICEREMOVECOMPLETE ||
                ev == DBT_DEVNODES_CHANGED) {
                if (m_usbHotplugTimer && !m_flashing && !m_testingJtag) {
                    m_usbHotplugTimer->start();
                }
            }
        }
    }
#else
    Q_UNUSED(eventType);
    Q_UNUSED(message);
    Q_UNUSED(result);
#endif
    return QMainWindow::nativeEvent(eventType, message, result);
}

void MainWindow::setupConnections()
{
    ui->driverAlertBar->setVisible(false);

    QFont mono;
    mono.setFamilies({QStringLiteral("Consolas"), QStringLiteral("Courier New")});
    mono.setPointSize(9);
    mono.setStyleHint(QFont::Monospace);
    ui->flashLog->setFont(mono);

    /* Menu bar actions (defined visually in MainWindow.ui) */
    connect(ui->actionTestJtag, &QAction::triggered, this, &MainWindow::onTestJtag);
    connect(ui->actionVerifyOnly, &QAction::triggered, this, &MainWindow::onVerifyFlashOnly);
    connect(ui->actionEraseOnly, &QAction::triggered, this, &MainWindow::onEraseFlashOnly);
    connect(ui->actionInstallDriver, &QAction::triggered, this, &MainWindow::onOpenDriverSetup);
    connect(ui->actionOpenLogs, &QAction::triggered, this, &MainWindow::onOpenFlashLogsFolder);
    connect(ui->actionAdvancedSettings, &QAction::triggered, this, &MainWindow::onOpenAdvancedSettings);
    connect(ui->actionUserGuide, &QAction::triggered, this, &MainWindow::onOpenUserGuide);
    connect(ui->actionAbout, &QAction::triggered, this, &MainWindow::onAbout);

    /* Connection bar & UART monitor */
    connect(ui->portCombo, &PortComboBox::aboutToShowPopup, this, &MainWindow::onPortDropdownAboutToShow);
    connect(ui->connectBtn, &QPushButton::clicked, this, &MainWindow::onToggleConnect);
    connect(ui->testJtagBtn, &QPushButton::clicked, this, &MainWindow::onTestJtag);
    connect(ui->driverBtn, &QPushButton::clicked, this, &MainWindow::onOpenDriverSetup);
    connect(ui->uartMonitor, &UartMonitorWidget::connectionStateChanged,
            this, &MainWindow::onUartConnectionChanged);

    /* Firmware package card */
    connect(ui->browsePkgBtn, &QPushButton::clicked, this, &MainWindow::onBrowseFlashPackage);

    /* Flashing action buttons */
    connect(ui->startBtn, &QPushButton::clicked, this, &MainWindow::onStartFlash);
    connect(ui->abortBtn, &QPushButton::clicked, this, &MainWindow::onAbortFlash);

    /* Flash Log toolbar */
    connect(ui->openLogsBtn, &QPushButton::clicked, this, &MainWindow::onOpenFlashLogsFolder);
    connect(ui->copyLogBtn, &QPushButton::clicked, this, &MainWindow::onCopyFlashLog);
    connect(ui->saveLogBtn, &QPushButton::clicked, this, &MainWindow::onSaveFlashLog);
    connect(ui->clearLogBtn, &QPushButton::clicked, ui->flashLog, &QPlainTextEdit::clear);
}

void MainWindow::setupStatusBar()
{
    QStatusBar *sb = ui->statusbar;
    sb->setSizeGripEnabled(false);
    sb->setFixedHeight(24);

    m_statusLeftLbl = new QLabel(QStringLiteral("  K26 SOM QSPI Flasher  |  XCK26 QSPI (Offset 0x200000)"), sb);
    m_statusLeftLbl->setObjectName(QStringLiteral("statusBarLabel"));
    m_statusRightLbl = new QLabel(QStringLiteral("USB Hot-Plug: Auto  |  QSPI 512 Mb (64 MB)  |  Auto-Verify: CRC32  "), sb);
    m_statusRightLbl->setObjectName(QStringLiteral("statusBarLabel"));

    sb->addWidget(m_statusLeftLbl);
    sb->addPermanentWidget(m_statusRightLbl);
}

void MainWindow::applyStyleSheet()
{
    /* Load centralized VS Code Dark+ theme from src/resources/theme.qss */
    setStyleSheet(UiTheme::loadVsCodeDarkStyleSheet());
}

void MainWindow::loadSettings()
{
    m_config = AppSettings::load();

    if (!m_config.flashPackagePath.isEmpty() && QFileInfo::exists(m_config.flashPackagePath)) {
        const FlashPackageInfo info = FlashPackage::inspectPackage(m_config.flashPackagePath);
        if (info.valid) {
            m_flashPkg = info;
            ui->pkgEdit->setText(m_flashPkg.packageFileName);
            ui->pkgEdit->setToolTip(QDir::toNativeSeparators(m_flashPkg.packagePath));
        }
    }
    updatePackageDisplay();
}

void MainWindow::saveSettings()
{
    m_config.flashPackagePath = m_flashPkg.valid ? m_flashPkg.packagePath : QString();
    const QString portData = ui->portCombo->currentData().toString();
    if (!portData.isEmpty()) {
        m_config.uartPortName = portData;
    }
    AppSettings::save(m_config);
}

void MainWindow::refreshComPortList(const QString &preferredPort)
{
    const QSignalBlocker blocker(ui->portCombo);
    const QString prev = preferredPort.isEmpty() ? ui->portCombo->currentData().toString() : preferredPort;
    ui->portCombo->clear();

    const QList<QSerialPortInfo> ports = QSerialPortInfo::availablePorts();
    int selectIdx = -1;
    int firstFtdiIdx = -1;

    for (const QSerialPortInfo &info : ports) {
        const bool isFtdi = (info.hasVendorIdentifier() && info.vendorIdentifier() == 0x0403U) ||
                            info.manufacturer().contains(QLatin1String("FTDI"), Qt::CaseInsensitive) ||
                            info.description().contains(QLatin1String("USB Serial"), Qt::CaseInsensitive);
        QString label = info.portName();
        if (!info.description().isEmpty()) {
            label += QStringLiteral(" — ") + info.description();
        }
        if (isFtdi) {
            label += QStringLiteral(" [K26/FTDI]");
        }
        const int idx = ui->portCombo->count();
        ui->portCombo->addItem(label, info.portName());
        if (isFtdi && firstFtdiIdx < 0) {
            firstFtdiIdx = idx;
        }
        if (!prev.isEmpty() && info.portName().compare(prev, Qt::CaseInsensitive) == 0) {
            selectIdx = idx;
        }
    }

    if (ui->portCombo->count() == 0) {
        ui->portCombo->addItem(QStringLiteral("(No COM port detected)"), QString());
    } else if (selectIdx >= 0) {
        ui->portCombo->setCurrentIndex(selectIdx);
    } else if (firstFtdiIdx >= 0) {
        ui->portCombo->setCurrentIndex(firstFtdiIdx);
    }
}

void MainWindow::onPortDropdownAboutToShow()
{
    if (m_connected || m_flashing || m_testingJtag) {
        return;
    }
    ++m_portRefreshCount;
    refreshComPortList();
    probeJtagAndUpdateBanner(false);
    updateActionButtons();
}

void MainWindow::onUsbDeviceChanged()
{
    if (m_flashing || m_testingJtag) {
        return;
    }

    if (ui->uartMonitor && ui->uartMonitor->isConnected()) {
        const QString activePort = ui->uartMonitor->connectedPortName();
        bool stillPresent = false;
        const QList<QSerialPortInfo> ports = QSerialPortInfo::availablePorts();
        for (const QSerialPortInfo &info : ports) {
            if (info.portName().compare(activePort, Qt::CaseInsensitive) == 0) {
                stillPresent = true;
                break;
            }
        }
        if (!stillPresent) {
            appendLog(QStringLiteral("[USB] Cable unplugged — %1 removed, closing UART session cleanly.").arg(activePort), true);
            ui->uartMonitor->disconnectPort();
            m_connected = false;
        }
    }

    const JtagDriverState prevState = m_lastJtagProbe.state;
    const QString keepPort = (ui->uartMonitor && ui->uartMonitor->isConnected())
                                 ? ui->uartMonitor->connectedPortName()
                                 : QString();
    refreshComPortList(keepPort);
    probeJtagAndUpdateBanner(false);

    if (m_connected && m_lastJtagProbe.state != JtagDriverState::ReadyWinUsb &&
        !(ui->uartMonitor && ui->uartMonitor->isConnected())) {
        m_connected = false;
    }

    if (prevState != m_lastJtagProbe.state) {
        appendLog(QStringLiteral("[USB] Device state updated: %1").arg(m_lastJtagProbe.summaryText),
                  m_lastJtagProbe.state != JtagDriverState::ReadyWinUsb);
    }

    updateConnectionBadge();
    updateActionButtons();
}

void MainWindow::probeJtagAndUpdateBanner(bool showPopupIfMissing)
{
    m_lastJtagProbe = DriverHelper::probeFtdiJtagDriver(m_config.ftdi.expectedPid());

    const bool jtagReady = (m_lastJtagProbe.state == JtagDriverState::ReadyWinUsb);
    if (jtagReady) {
        ui->driverAlertBar->setVisible(false);
    } else {
        if (m_lastJtagProbe.state == JtagDriverState::NeedsWinUsbDriver) {
            ui->driverAlertLabel->setText(QStringLiteral(
                "JTAG driver missing — JTAG IC driver is not installed yet. Click 'Install JTAG Driver' for 1-click Interface 0 setup."));
        } else {
            ui->driverAlertLabel->setText(QStringLiteral(
                "JTAG port not detected — connect K26 USB cable or click 'Install JTAG Driver' for Interface 0 setup."));
        }
        ui->driverAlertBar->setVisible(true);
        if (showPopupIfMissing) {
            showMissingDriverPopup();
        }
    }
    updateConnectionBadge();
}

void MainWindow::showMissingDriverPopup()
{
    QMessageBox box(this);
    box.setIcon(QMessageBox::Warning);
    box.setWindowTitle(QStringLiteral("JTAG Driver Required"));
    if (m_lastJtagProbe.state == JtagDriverState::NeedsWinUsbDriver) {
        box.setText(QStringLiteral("JTAG IC driver is not installed."));
        box.setInformativeText(QStringLiteral(
            "The K26 board was detected, but the JTAG IC (Interface 0) does not have the required WinUSB driver installed.\n\n"
            "Click 'Install JTAG Driver' for safe 1-click setup locked strictly to Interface 0 (UART COM ports will not be touched)."));
    } else {
        box.setText(QStringLiteral("JTAG port not detected."));
        box.setInformativeText(QStringLiteral(
            "No K26 JTAG interface was found. Please check that the USB cable is connected and powered on, "
            "or install the driver for the JTAG IC (Interface 0)."));
    }
    QPushButton *installBtn = box.addButton(QStringLiteral("Install JTAG Driver"), QMessageBox::AcceptRole);
    box.addButton(QMessageBox::Close);
    box.exec();

    if (box.clickedButton() == installBtn) {
        onOpenDriverSetup();
    }
}

void MainWindow::onToggleConnect()
{
    if (m_connected) {
        ui->uartMonitor->disconnectPort();
        m_connected = false;
        updateConnectionBadge();
        updateActionButtons();
        return;
    }

    probeJtagAndUpdateBanner(false);

    const QString selectedPort = ui->portCombo->currentData().toString();
    QString uartErr;
    bool uartOk = false;
    if (!selectedPort.isEmpty()) {
        uartOk = ui->uartMonitor->connectToPort(selectedPort, m_config.uartBaudRate, &uartErr);
        if (!uartOk && !uartErr.isEmpty()) {
            appendLog(QStringLiteral("[UART] %1").arg(uartErr), true);
        }
    }

    const bool jtagReady = (m_lastJtagProbe.state == JtagDriverState::ReadyWinUsb);
    m_connected = (uartOk || jtagReady);

    updateConnectionBadge();
    updateActionButtons();
    saveSettings();

    if (!jtagReady) {
        showMissingDriverPopup();
    } else if (uartOk) {
        appendLog(QStringLiteral("[Connect] Connected to %1 (%2 8N1) & JTAG Ready.")
                      .arg(selectedPort).arg(m_config.uartBaudRate), false);
    } else {
        appendLog(QStringLiteral("[Connect] JTAG Ready (no UART COM port opened)."), false);
    }
}

void MainWindow::onTestJtag()
{
    if (m_flashing || m_testingJtag) {
        return;
    }

    if (m_testTclPort == 0 && m_config.ftdi.preset != FtdiPreset::CustomCfg) {
        probeJtagAndUpdateBanner(false);
        if (m_lastJtagProbe.state != JtagDriverState::ReadyWinUsb) {
            showMissingDriverPopup();
            return;
        }
    }

    m_testingJtag = true;
    ui->resultBanner->setText(QStringLiteral("Testing JTAG connection & reading XCK26 IDCODE..."));
    ui->resultBanner->setStyleSheet(vsCodeBlueBannerStyle());
    ui->drawerTabs->setCurrentIndex(1);
    updateActionButtons();

    FlashJobConfig job;
    job.ftdi = m_config.ftdi;
    if (m_testTclPort != 0) {
        job.useExternalTclEndpoint = true;
        job.externalTclPort = m_testTclPort;
    }
    QMetaObject::invokeMethod(m_controller, "testJtagConnection", Qt::QueuedConnection,
                              Q_ARG(FlashJobConfig, job));
}

void MainWindow::onVerifyFlashOnly()
{
    if (m_flashing || m_testingJtag) {
        return;
    }
    if (!m_flashPkg.isReadyToFlash()) {
        QMessageBox::warning(this, QStringLiteral("Firmware Required"),
                             QStringLiteral("Please select a valid .flash package first so CRC32 can be compared against QSPI Flash (offset 0x200000)."));
        return;
    }
    launchQspiOperation(FlashOperationMode::VerifyOnly);
}

void MainWindow::onEraseFlashOnly()
{
    if (m_flashing || m_testingJtag) {
        return;
    }
    if (!m_flashPkg.isReadyToFlash()) {
        QMessageBox::warning(this, QStringLiteral("Firmware Package Required"),
                             QStringLiteral("Please select a valid .flash package first so the K26 QSPI controller can be initialized before erasing."));
        return;
    }

    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("Erase QSPI Flash (Offset 0x200000)"));
    dlg.setMinimumWidth(460);
    dlg.setStyleSheet(styleSheet());

    auto *lay = new QVBoxLayout(&dlg);
    lay->setContentsMargins(16, 16, 16, 16);
    lay->setSpacing(10);

    auto *warn = new QLabel(QStringLiteral(
        "<b>Warning:</b> This will erase the K26 SOM / KV260 QSPI Flash starting at offset <code>0x200000</code> back to <code>0xFF</code>.<br/>"
        "The boot image region at <code>0x200000</code> will remain blank until new firmware is flashed."), &dlg);
    warn->setWordWrap(true);
    warn->setStyleSheet(QStringLiteral(
        "background: #3A1D1D; color: #FFADA3; border: 1px solid #BE1100; border-radius: 3px; padding: 8px;"));
    lay->addWidget(warn);

    auto *form = new QFormLayout();
    auto *sizeCombo = new QComboBox(&dlg);
    sizeCombo->addItem(QStringLiteral("First 16 MB from 0x200000 (Quick Test — ~20 s)"), 16U * 1024U * 1024U);
    sizeCombo->addItem(QStringLiteral("First 32 MB from 0x200000"), 32U * 1024U * 1024U);
    sizeCombo->addItem(QStringLiteral("All Remaining Flash from 0x200000 to End (~62 MB)"), 0U);
    form->addRow(QStringLiteral("Erase Region:"), sizeCombo);
    lay->addLayout(form);

    auto *btns = new QDialogButtonBox(QDialogButtonBox::Cancel, &dlg);
    QPushButton *eraseBtn = btns->addButton(QStringLiteral("Erase QSPI Flash"), QDialogButtonBox::AcceptRole);
    eraseBtn->setObjectName(QStringLiteral("abortBtn"));
    connect(btns, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(btns, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    lay->addWidget(btns);

    if (dlg.exec() == QDialog::Accepted) {
        const uint32_t eraseBytes = sizeCombo->currentData().toUInt();
        launchQspiOperation(FlashOperationMode::EraseOnly, eraseBytes);
    }
}

void MainWindow::onJtagTestFinished(bool success, const QString &idcodeHex, const QString &detail)
{
    m_testingJtag = false;
    updateActionButtons();

    if (success) {
        ui->resultBanner->setText(QStringLiteral("JTAG OK — XCK26 IDCODE %1").arg(idcodeHex));
        ui->resultBanner->setStyleSheet(vsCodeBlueBannerStyle());
        if (m_testTclPort == 0) {
            QMessageBox::information(this, QStringLiteral("Test JTAG — PASS"), detail);
        }
    } else {
        ui->resultBanner->setText(QStringLiteral("JTAG TEST FAILED — %1").arg(detail.section(QLatin1Char('\n'), 0, 0)));
        ui->resultBanner->setStyleSheet(QStringLiteral(
            "background: #3A1D1D; color: #FFFFFF; border: 1px solid #BE1100; border-left: 3px solid #F14C4C; "
            "border-radius: 3px; font-family: 'Segoe UI', sans-serif; font-size: 12px; font-weight: 600;"));
        if (m_testTclPort == 0) {
            QMessageBox::warning(this, QStringLiteral("Test JTAG — FAIL"), detail);
        }
    }
}

void MainWindow::onUartConnectionChanged(bool connected, const QString &portName, const QString &errorMsg)
{
    if (!connected && m_connected && !errorMsg.isEmpty()) {
        appendLog(QStringLiteral("[UART] %1").arg(errorMsg), true);
        if (m_lastJtagProbe.state != JtagDriverState::ReadyWinUsb) {
            m_connected = false;
        }
    }
    Q_UNUSED(portName);
    updateConnectionBadge();
    updateActionButtons();
}

void MainWindow::updateConnectionBadge()
{
    const bool jtagReady = (m_lastJtagProbe.state == JtagDriverState::ReadyWinUsb);
    const bool uartOpen = ui->uartMonitor && ui->uartMonitor->isConnected();

    ui->connectBtn->setText(m_connected ? QStringLiteral("Disconnect") : QStringLiteral("Connect"));
    ui->connectBtn->setProperty("connected", m_connected);
    ui->connectBtn->style()->unpolish(ui->connectBtn);
    ui->connectBtn->style()->polish(ui->connectBtn);

    const bool portSelectable = !m_connected && !m_flashing && !m_testingJtag;
    ui->portCombo->setEnabled(portSelectable);
    if (m_connected) {
        ui->portCombo->setToolTip(QStringLiteral("COM port selection locked while connected — click Disconnect to change port"));
    } else if (m_flashing || m_testingJtag) {
        ui->portCombo->setToolTip(QStringLiteral("COM port selection locked during active operation"));
    } else {
        ui->portCombo->setToolTip(QStringLiteral("Click to automatically refresh and select COM / JTAG port"));
    }

    if (m_connected && jtagReady && uartOpen) {
        ui->connStatusBadge->setText(QStringLiteral("Connected (%1) — JTAG & UART Ready")
                                         .arg(ui->uartMonitor->connectedPortName()));
        ui->connStatusBadge->setStyleSheet(QStringLiteral(
            "background: #183049; color: #FFFFFF; border: 1px solid #007ACC; border-left: 3px solid #3794FF; "
            "border-radius: 3px; font-family: 'Segoe UI', sans-serif; font-size: 12px; font-weight: 500;"));
    } else if (m_connected && jtagReady) {
        ui->connStatusBadge->setText(QStringLiteral("Connected — JTAG Ready"));
        ui->connStatusBadge->setStyleSheet(QStringLiteral(
            "background: #183049; color: #FFFFFF; border: 1px solid #007ACC; border-left: 3px solid #3794FF; "
            "border-radius: 3px; font-family: 'Segoe UI', sans-serif; font-size: 12px; font-weight: 500;"));
    } else if (!jtagReady) {
        if (uartOpen) {
            ui->connStatusBadge->setText(QStringLiteral("UART Connected (%1) — JTAG Driver Missing")
                                             .arg(ui->uartMonitor->connectedPortName()));
        } else {
            ui->connStatusBadge->setText(QStringLiteral("JTAG Driver Missing / Not Detected"));
        }
        ui->connStatusBadge->setStyleSheet(QStringLiteral(
            "background: #3A1D1D; color: #FFADA3; border: 1px solid #BE1100; border-radius: 3px; font-weight: 600;"));
    } else {
        ui->connStatusBadge->setText(QStringLiteral("JTAG Ready — Click Connect"));
        ui->connStatusBadge->setStyleSheet(QStringLiteral(
            "background: #183049; color: #FFFFFF; border: 1px solid #007ACC; border-left: 3px solid #3794FF; "
            "border-radius: 3px; font-family: 'Segoe UI', sans-serif; font-size: 12px; font-weight: 500;"));
    }
}

void MainWindow::onOpenDriverSetup()
{
    DriverSetupDialog dlg(m_config.ftdi.expectedPid(), this);
    dlg.exec();
    const QString keepPort = (ui->uartMonitor && ui->uartMonitor->isConnected())
                                 ? ui->uartMonitor->connectedPortName()
                                 : QString();
    refreshComPortList(keepPort);
    probeJtagAndUpdateBanner(false);
    updateActionButtons();
}

void MainWindow::onOpenFlashLogsFolder()
{
    const QString dirPath = FlashHistoryLogger::defaultLogsDirectory();
    QDir().mkpath(dirPath);
    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(dirPath))) {
        QMessageBox::information(this, QStringLiteral("Flash History Logs"),
                                 QStringLiteral("Flash logs directory:\n%1").arg(QDir::toNativeSeparators(dirPath)));
    }
}

void MainWindow::onOpenAdvancedSettings()
{
    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("Advanced JTAG / UART Settings"));
    dlg.setMinimumWidth(480);
    dlg.setStyleSheet(styleSheet());

    auto *form = new QFormLayout(&dlg);
    form->setContentsMargins(16, 16, 16, 16);
    form->setSpacing(10);

    auto *presetCombo = new QComboBox(&dlg);
    presetCombo->addItem(QStringLiteral("Auto-detect (FT4232H / FT2232H)"), static_cast<int>(FtdiPreset::Auto));
    presetCombo->addItem(QStringLiteral("KV260/KR260 FT4232H (0403:6011 Ch A)"), static_cast<int>(FtdiPreset::Kv260Ft4232h));
    presetCombo->addItem(QStringLiteral("Generic FT2232H (0403:6010 Ch A)"), static_cast<int>(FtdiPreset::GenericFt2232h));
    presetCombo->addItem(QStringLiteral("Custom OpenOCD Interface (.cfg)"), static_cast<int>(FtdiPreset::CustomCfg));
    const int pIdx = presetCombo->findData(static_cast<int>(m_config.ftdi.preset));
    if (pIdx >= 0) presetCombo->setCurrentIndex(pIdx);
    form->addRow(QStringLiteral("JTAG Adapter Mode:"), presetCombo);

    auto *cfgRow = new QHBoxLayout();
    auto *cfgEdit = new QLineEdit(m_config.ftdi.customCfgPath, &dlg);
    auto *cfgBtn = new QPushButton(QStringLiteral("Browse..."), &dlg);
    cfgRow->addWidget(cfgEdit, 1);
    cfgRow->addWidget(cfgBtn);
    form->addRow(QStringLiteral("Custom .cfg File:"), cfgRow);

    auto *speedCombo = new QComboBox(&dlg);
    speedCombo->addItem(QStringLiteral("1 MHz"), 1000);
    speedCombo->addItem(QStringLiteral("2 MHz"), 2000);
    speedCombo->addItem(QStringLiteral("5 MHz"), 5000);
    speedCombo->addItem(QStringLiteral("10 MHz"), 10000);
    const int sIdx = speedCombo->findData(m_config.ftdi.adapterSpeedKhz);
    if (sIdx >= 0) speedCombo->setCurrentIndex(sIdx);
    form->addRow(QStringLiteral("JTAG Clock Speed:"), speedCombo);

    auto *baudCombo = new QComboBox(&dlg);
    baudCombo->addItems({QStringLiteral("9600"), QStringLiteral("57600"),
                         QStringLiteral("115200"), QStringLiteral("230400"), QStringLiteral("921600")});
    baudCombo->setCurrentText(QString::number(m_config.uartBaudRate));
    form->addRow(QStringLiteral("UART Console Baud:"), baudCombo);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    form->addRow(buttons);

    auto updateCustomEnable = [=]() {
        const bool custom = (static_cast<FtdiPreset>(presetCombo->currentData().toInt()) == FtdiPreset::CustomCfg);
        cfgEdit->setEnabled(custom);
        cfgBtn->setEnabled(custom);
    };
    updateCustomEnable();
    connect(presetCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), &dlg, updateCustomEnable);
    connect(cfgBtn, &QPushButton::clicked, &dlg, [&]() {
        const QString p = QFileDialog::getOpenFileName(&dlg, QStringLiteral("Select OpenOCD Interface Config"),
                                                       cfgEdit->text(), QStringLiteral("OpenOCD Config (*.cfg *.tcl);;All Files (*)"));
        if (!p.isEmpty()) cfgEdit->setText(p);
    });
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

    if (dlg.exec() == QDialog::Accepted) {
        m_config.ftdi.preset = static_cast<FtdiPreset>(presetCombo->currentData().toInt());
        m_config.ftdi.customCfgPath = cfgEdit->text().trimmed();
        m_config.ftdi.adapterSpeedKhz = speedCombo->currentData().toInt();
        m_config.uartBaudRate = baudCombo->currentText().toInt();
        saveSettings();
        probeJtagAndUpdateBanner(false);
        updateActionButtons();
    }
}

void MainWindow::onOpenUserGuide()
{
    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("K26 SOM QSPI Flasher — Quick Start Guide"));
    dlg.resize(720, 560);
    dlg.setStyleSheet(styleSheet());
    auto *lay = new QVBoxLayout(&dlg);
    auto *viewer = new QTextBrowser(&dlg);

    QFile f(AppPaths::userGuidePath());
    if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        viewer->setMarkdown(QString::fromUtf8(f.readAll()));
    } else {
        viewer->setMarkdown(QStringLiteral(
            "# K26 SOM QSPI Flasher — Quick Start\n\n"
            "1. Connect USB cable from PC to K26 carrier board / KV260 kit and power on (USB hot-plug auto-refreshes ports).\n"
            "2. Click the **Port (COM / JTAG)** dropdown (auto-refreshes when opened), choose the board COM port, and click **Connect**.\n"
            "3. First time only: if warned that the JTAG IC driver is missing, click **Install JTAG Driver** for 1-click Interface 0 setup.\n"
            "4. Select the `.flash` firmware package (check **Modified** date & **MD5**), then click **Start Flash** (flashes to QSPI offset `0x200000`).\n"
            "5. Optional diagnostics in **Tools**: **Test JTAG**, **Verify Flash Only**, **Erase QSPI Flash...**, and **Open Flash Logs Folder...**.\n"));
    }

    lay->addWidget(viewer);
    auto *closeBtn = new QPushButton(QStringLiteral("Close"), &dlg);
    connect(closeBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
    lay->addWidget(closeBtn, 0, Qt::AlignRight);
    dlg.exec();
}

void MainWindow::onAbout()
{
    QMessageBox::about(
        this, QStringLiteral("About K26 SOM QSPI Flasher"),
        QStringLiteral("<b>K26 SOM QSPI Flasher v1.0.0</b><br/><br/>"
                       "Standalone QSPI Flash programming utility for AMD Kria K26 SOM.<br/><br/>"
                       "<b>K26 SOM Onboard QSPI Flash Specifications:</b><br/>"
                       "&bull; <b>Memory Device:</b> 512 Mb (64 MB) Quad-SPI NOR Flash (MT25QU512 / MT25QL512)<br/>"
                       "&bull; <b>Bus Mode:</b> Single Quad-SPI (x4, 1.8V MIO)<br/>"
                       "&bull; <b>Addressing:</b> 32-bit (4-Byte) Addressing<br/>"
                       "&bull; <b>Sector / Page Size:</b> 64 KB Sector / 256-Byte Page<br/>"
                       "&bull; <b>Target Boot Offset:</b> <code>0x00200000</code> (K26 / KV260 QSPI Image Region)"));
}

void MainWindow::onBrowseFlashPackage()
{
    const QString startDir = !m_flashPkg.packagePath.isEmpty()
        ? QFileInfo(m_flashPkg.packagePath).absolutePath()
        : QDir::homePath();
    const QString file = QFileDialog::getOpenFileName(
        this, QStringLiteral("Select K26 Firmware Package (.flash)"),
        startDir, QStringLiteral("K26 Firmware Package (*.flash);;All Files (*)"));
    if (file.isEmpty()) {
        return;
    }
    if (loadFlashPackage(file, true)) {
        saveSettings();
    }
}

void MainWindow::updatePackageDisplay()
{
    if (m_flashPkg.valid) {
        QString labelText = QStringLiteral("Valid .flash Package");
        if (!m_flashPkg.manifestVersion.isEmpty()) {
            labelText += QStringLiteral(" (v%1)").arg(m_flashPkg.manifestVersion.toHtmlEscaped());
        }
        const QString statusHtml = QStringLiteral(
            "<span style='color:#3794FF;'>&#10004;</span> "
            "<span style='color:#FFFFFF;'>%1</span>").arg(labelText);
        ui->pkgStatusBadge->setText(statusHtml);
        ui->pkgStatusBadge->setStyleSheet(QStringLiteral(
            "background: transparent; color: #FFFFFF; font-family: 'Consolas', 'Courier New', monospace; font-size: 11px; font-weight: 500;"));

        const QString modStr = m_flashPkg.lastModified.isValid()
            ? m_flashPkg.lastModified.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))
            : QStringLiteral("Unknown");
        ui->pkgMetaLabel->setText(QStringLiteral("Size: %1   |   Modified: %2   |   MD5: %3")
                                      .arg(formatHumanBytes(m_flashPkg.packageSizeBytes),
                                           modStr,
                                           m_flashPkg.md5Hex));
    } else {
        ui->pkgStatusBadge->setText(QStringLiteral("No valid .flash package selected"));
        ui->pkgStatusBadge->setStyleSheet(QStringLiteral(
            "background: transparent; color: #A6A6A6; font-family: 'Consolas', 'Courier New', monospace; font-size: 11px; font-weight: 500;"));
        ui->pkgMetaLabel->setText(QStringLiteral("Size: —   |   Modified: —   |   MD5: —"));
    }
}

void MainWindow::updateActionButtons()
{
    const bool busy = m_flashing || m_testingJtag;
    const bool cfgOk = (m_config.ftdi.preset != FtdiPreset::CustomCfg) ||
                       QFileInfo::exists(m_config.ftdi.customCfgPath);
    const bool pkgReady = m_flashPkg.isReadyToFlash();

    ui->startBtn->setEnabled(!busy && pkgReady && cfgOk);
    ui->abortBtn->setEnabled(m_flashing);

    ui->browsePkgBtn->setEnabled(!busy);
    ui->connectBtn->setEnabled(!busy);
    ui->testJtagBtn->setEnabled(!busy && cfgOk);
    ui->portCombo->setEnabled(!m_connected && !busy);
    if (m_connected) {
        ui->portCombo->setToolTip(QStringLiteral("COM port selection locked while connected — click Disconnect to change port"));
    } else if (busy) {
        ui->portCombo->setToolTip(QStringLiteral("COM port selection locked during active operation"));
    } else {
        ui->portCombo->setToolTip(QStringLiteral("Click to automatically refresh and select COM / JTAG port"));
    }
    ui->driverBtn->setEnabled(!busy);

    ui->actionTestJtag->setEnabled(!busy && cfgOk);
    ui->actionVerifyOnly->setEnabled(!busy && pkgReady && cfgOk);
    ui->actionEraseOnly->setEnabled(!busy && pkgReady && cfgOk);
}

void MainWindow::onStartFlash()
{
    launchQspiOperation(FlashOperationMode::FullFlash);
}

void MainWindow::launchQspiOperation(FlashOperationMode mode, uint32_t eraseLengthBytes)
{
    if (!m_flashPkg.isReadyToFlash() || !QFileInfo::exists(m_flashPkg.packagePath)) {
        QMessageBox::warning(this, QStringLiteral("Invalid Firmware Package"),
                             QStringLiteral("Please select a valid K26 .flash package before starting."));
        return;
    }

    if (m_testTclPort == 0 && m_config.ftdi.preset != FtdiPreset::CustomCfg) {
        probeJtagAndUpdateBanner(false);
        if (m_lastJtagProbe.state != JtagDriverState::ReadyWinUsb) {
            showMissingDriverPopup();
            return;
        }
    }

    if (!ui->uartMonitor->isConnected()) {
        const QString port = ui->portCombo->currentData().toString();
        if (!port.isEmpty()) {
            if (ui->uartMonitor->connectToPort(port, m_config.uartBaudRate, nullptr)) {
                m_connected = true;
                updateConnectionBadge();
            }
        }
    }
    if (!m_connected && m_lastJtagProbe.state == JtagDriverState::ReadyWinUsb) {
        m_connected = true;
        updateConnectionBadge();
    }

    saveSettings();
    m_flashing = true;
    m_activeOpMode = mode;
    ui->checklist->resetAll();
    ui->progressBar->setValue(0);
    ui->phaseLabel->setText(QStringLiteral("Starting..."));
    ui->metricsLabel->clear();

    QString opBanner;
    if (mode == FlashOperationMode::VerifyOnly) {
        opBanner = QStringLiteral("VERIFYING QSPI FLASH (OFFSET 0x200000, READ-ONLY) — Do not unplug USB or power off board");
    } else if (mode == FlashOperationMode::EraseOnly) {
        opBanner = QStringLiteral("ERASING QSPI FLASH (OFFSET 0x200000) — Do not unplug USB or power off board");
    } else {
        opBanner = QStringLiteral("FLASHING IN PROGRESS (OFFSET 0x200000) — Do not unplug USB or power off board");
    }
    ui->resultBanner->setText(opBanner);
    ui->resultBanner->setStyleSheet(vsCodeBlueBannerStyle());
    ui->drawerTabs->setCurrentIndex(1);
    updateActionButtons();

    FlashJobConfig job;
    job.mode = mode;
    job.ftdi = m_config.ftdi;
    job.flashOffset = FlashController::kDefaultFlashOffset; /* 0x00200000 */
    job.eraseLengthBytes = eraseLengthBytes;
    job.flashPackagePath = m_flashPkg.packagePath;
    job.displayFirmwareName = m_flashPkg.packageFileName;
    job.bootBinCrc32 = m_flashPkg.bootBin.crc32;
    job.bootBinSize = m_flashPkg.bootBin.fileSize;
    job.fsblEntryAddr = m_flashPkg.fsbl.entryAddress;
    if (m_testTclPort != 0) {
        job.useExternalTclEndpoint = true;
        job.externalTclPort = m_testTclPort;
        job.flasherElfOverride = m_testFlasherElfOverride;
        job.pollIntervalMs = m_testPollIntervalMs;
    }

    appendLog(QStringLiteral("Starting K26 QSPI job (Offset 0x200000) | Package=%1 (%2, MD5=%3)")
                  .arg(m_flashPkg.packageFileName,
                       formatHumanBytes(m_flashPkg.packageSizeBytes),
                       m_flashPkg.md5Hex),
              false);

    QMetaObject::invokeMethod(m_controller, "startFlashing", Qt::QueuedConnection,
                              Q_ARG(FlashJobConfig, job));
}

void MainWindow::onAbortFlash()
{
    if (!m_flashing) {
        return;
    }
    ui->abortBtn->setEnabled(false);
    ui->phaseLabel->setText(QStringLiteral("Aborting..."));
    appendLog(QStringLiteral("[WARN] Abort requested by operator..."), true);
    m_controller->requestAbort();
}

void MainWindow::onStepUpdated(int stepIndex, int statusInt, const QString &detail)
{
    ui->checklist->updateStep(stepIndex, static_cast<StepStatus>(statusInt), detail);
}

void MainWindow::onProgressUpdated(int percent, const QString &phaseText, double speedKBps, int etaSec)
{
    ui->progressBar->setValue(qBound(0, percent, 100));
    ui->phaseLabel->setText(phaseText);

    QStringList metrics;
    if (speedKBps > 0.5) {
        metrics << QStringLiteral("%1 KB/s").arg(speedKBps, 0, 'f', 1);
    }
    if (etaSec > 0) {
        metrics << QStringLiteral("ETA: %1 s").arg(etaSec);
    }
    ui->metricsLabel->setText(metrics.join(QStringLiteral("   |   ")));
}

void MainWindow::onLogMessage(const QString &msg, bool isError)
{
    appendLog(msg, isError);
}

void MainWindow::onFlashHistoryReady(const FlashHistoryEntry &entry)
{
    QString csvPath;
    QString err;
    if (FlashHistoryLogger::appendEntry(entry, QString(), &csvPath, &err)) {
        appendLog(QStringLiteral("[History] Logged result (%1) to %2")
                      .arg(entry.success ? QStringLiteral("PASS") : QStringLiteral("FAIL"),
                           QDir::toNativeSeparators(csvPath)),
                  false);
    } else {
        appendLog(QStringLiteral("[WARN] Could not write flash history CSV: %1").arg(err), true);
    }
}

void MainWindow::onFlashFinished(bool success, const QString &summary)
{
    m_flashing = false;
    updateActionButtons();

    if (success) {
        ui->resultBanner->setText(QStringLiteral("PASS — %1").arg(summary));
        ui->resultBanner->setStyleSheet(vsCodeBlueBannerStyle());
        appendLog(summary, false);

        if (m_activeOpMode == FlashOperationMode::FullFlash) {
            ui->drawerTabs->setCurrentIndex(0);
        }
    } else {
        const QString hint = FlashController::formatFriendlyErrorHint(summary);
        QString bannerText = QStringLiteral("FAIL — %1").arg(summary);
        if (!hint.isEmpty()) {
            bannerText += QStringLiteral("\n") + hint;
        }
        ui->resultBanner->setText(bannerText);
        ui->resultBanner->setStyleSheet(QStringLiteral(
            "background: #3A1D1D; color: #FFFFFF; border: 1px solid #BE1100; border-left: 3px solid #F14C4C; "
            "border-radius: 3px; font-family: 'Segoe UI', sans-serif; font-size: 12px; font-weight: 600;"));
        appendLog(QStringLiteral("FAILED: %1").arg(summary), true);
    }
}

void MainWindow::appendLog(const QString &text, bool isError)
{
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss"));
    const bool hasTag = text.startsWith(QLatin1String("[WARN]")) ||
                        text.startsWith(QLatin1String("[ERROR]")) ||
                        text.startsWith(QLatin1String("[ERR]"));
    const QString prefix = (isError && !hasTag) ? QStringLiteral("[ERR] ") : QString();
    ui->flashLog->appendPlainText(QStringLiteral("[%1] %2%3").arg(stamp, prefix, text));
}

void MainWindow::onCopyFlashLog()
{
    QApplication::clipboard()->setText(ui->flashLog->toPlainText());
}

void MainWindow::onSaveFlashLog()
{
    QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("Save Flash Log"),
        QStringLiteral("k26_flash_%1.txt").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss"))),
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
    f.write(ui->flashLog->toPlainText().toUtf8());
}
