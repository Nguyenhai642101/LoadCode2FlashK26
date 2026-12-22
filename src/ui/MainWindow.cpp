#include "MainWindow.h"
#include "DriverSetupDialog.h"
#include "StepChecklistWidget.h"
#include "UartMonitorWidget.h"

#include <QAction>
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
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMetaType>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QSerialPortInfo>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QStyle>
#include <QTabWidget>
#include <QTextBrowser>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <functional>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbt.h>
#endif

namespace {

/* Custom QComboBox that auto-refreshes COM/JTAG ports when opened while disconnected */
class PortComboBox : public QComboBox {
public:
    explicit PortComboBox(QWidget *parent = nullptr)
        : QComboBox(parent)
    {}

    std::function<void()> beforeShowPopup;

protected:
    void showPopup() override
    {
        if (!isEnabled()) {
            return;
        }
        if (beforeShowPopup) {
            beforeShowPopup();
        }
        QComboBox::showPopup();
    }
};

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
{
    qRegisterMetaType<FlashJobConfig>("FlashJobConfig");
    qRegisterMetaType<FlashHistoryEntry>("FlashHistoryEntry");

    setWindowTitle(QStringLiteral("K26 SOM QSPI Flasher v1.0.0"));
    resize(1000, 840);
    setMinimumSize(860, 740);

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

    setupMenuBar();
    setupUi();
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
    if (m_uartMonitor) {
        m_uartMonitor->disconnectPort();
    }
    if (m_workerThread && m_workerThread->isRunning()) {
        m_workerThread->quit();
        m_workerThread->wait(5000);
    }
}

bool MainWindow::isPortSelectorEnabled() const
{
    return m_portCombo && m_portCombo->isEnabled();
}

void MainWindow::openPortDropdownForTest()
{
    if (m_portCombo) {
        m_portCombo->showPopup();
        m_portCombo->hidePopup();
    }
}

void MainWindow::setJtagConnectedForTest(bool connected, JtagDriverState jtagState)
{
    m_lastJtagProbe.state = jtagState;
    if (jtagState == JtagDriverState::ReadyWinUsb) {
        m_lastJtagProbe.summaryText = QStringLiteral("FT4232H Interface 0 (WinUSB Ready)");
        m_driverAlertBar->setVisible(false);
    } else {
        m_driverAlertBar->setVisible(true);
    }
    m_connected = connected;
    updateConnectionBadge();
    updateActionButtons();
}

bool MainWindow::isDriverAlertVisible() const
{
    return m_driverAlertBar && !m_driverAlertBar->isHidden();
}

QString MainWindow::connectionStatusText() const
{
    return m_connStatusBadge ? m_connStatusBadge->text() : QString();
}

QString MainWindow::flashPackageDisplayName() const
{
    return m_pkgEdit ? m_pkgEdit->text() : QString();
}

QString MainWindow::flashPackageMetaText() const
{
    return m_pkgMetaLabel ? m_pkgMetaLabel->text() : QString();
}

bool MainWindow::isStartFlashEnabled() const
{
    return m_startBtn && m_startBtn->isEnabled();
}

bool MainWindow::isTestJtagEnabled() const
{
    return m_testJtagBtn && m_testJtagBtn->isEnabled();
}

bool MainWindow::loadFlashPackage(const QString &flashPath, bool showErrorDialog)
{
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const FlashPackageInfo info = FlashPackage::inspectPackage(flashPath);
    QApplication::restoreOverrideCursor();

    if (!info.valid) {
        m_flashPkg = FlashPackageInfo{};
        m_pkgEdit->clear();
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
    m_pkgEdit->setText(m_flashPkg.packageFileName);
    m_pkgEdit->setToolTip(QDir::toNativeSeparators(m_flashPkg.packagePath));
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
    if (m_drawerTabs && index >= 0 && index < m_drawerTabs->count()) {
        m_drawerTabs->setCurrentIndex(index);
    }
}

QString MainWindow::flashLogText() const
{
    return m_flashLog ? m_flashLog->toPlainText() : QString();
}

QString MainWindow::resultBannerText() const
{
    return m_resultBanner ? m_resultBanner->text() : QString();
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

void MainWindow::setupMenuBar()
{
    QMenu *toolsMenu = menuBar()->addMenu(QStringLiteral("&Tools"));
    m_testJtagAct = toolsMenu->addAction(QStringLiteral("Test JTAG Connection (Read XCK26 IDCODE)"));
    m_verifyOnlyAct = toolsMenu->addAction(QStringLiteral("Verify Flash Only (CRC32)"));
    m_eraseOnlyAct = toolsMenu->addAction(QStringLiteral("Erase QSPI Flash..."));
    toolsMenu->addSeparator();
    QAction *driverAct = toolsMenu->addAction(QStringLiteral("Install JTAG IC Driver (Interface 0)..."));
    QAction *logsAct = toolsMenu->addAction(QStringLiteral("Open Flash Logs Folder..."));
    toolsMenu->addSeparator();
    QAction *advAct = toolsMenu->addAction(QStringLiteral("Advanced JTAG / UART Settings..."));

    connect(m_testJtagAct, &QAction::triggered, this, &MainWindow::onTestJtag);
    connect(m_verifyOnlyAct, &QAction::triggered, this, &MainWindow::onVerifyFlashOnly);
    connect(m_eraseOnlyAct, &QAction::triggered, this, &MainWindow::onEraseFlashOnly);
    connect(driverAct, &QAction::triggered, this, &MainWindow::onOpenDriverSetup);
    connect(logsAct, &QAction::triggered, this, &MainWindow::onOpenFlashLogsFolder);
    connect(advAct, &QAction::triggered, this, &MainWindow::onOpenAdvancedSettings);

    QMenu *helpMenu = menuBar()->addMenu(QStringLiteral("&Help"));
    QAction *guideAct = helpMenu->addAction(QStringLiteral("Quick Start Guide"));
    QAction *aboutAct = helpMenu->addAction(QStringLiteral("About K26 QSPI Flasher"));
    connect(guideAct, &QAction::triggered, this, &MainWindow::onOpenUserGuide);
    connect(aboutAct, &QAction::triggered, this, &MainWindow::onAbout);
}

void MainWindow::setupStatusBar()
{
    QStatusBar *sb = statusBar();
    sb->setSizeGripEnabled(false);
    sb->setFixedHeight(24);

    m_statusLeftLbl = new QLabel(QStringLiteral("  K26 SOM QSPI Flasher  |  XCK26 QSPI (Offset 0x200000)"), sb);
    m_statusLeftLbl->setObjectName(QStringLiteral("statusBarLabel"));
    m_statusRightLbl = new QLabel(QStringLiteral("USB Hot-Plug: Auto  |  QSPI 512 Mb (64 MB)  |  Auto-Verify: CRC32  "), sb);
    m_statusRightLbl->setObjectName(QStringLiteral("statusBarLabel"));

    sb->addWidget(m_statusLeftLbl);
    sb->addPermanentWidget(m_statusRightLbl);
}

void MainWindow::setupUi()
{
    auto *central = new QWidget(this);
    setCentralWidget(central);

    auto *root = new QVBoxLayout(central);
    root->setContentsMargins(12, 10, 12, 10);
    root->setSpacing(10);

    /* =====================================================================
     * Compact Unified Connection Panel: Port (COM / JTAG) + Connect + Test JTAG
     * ===================================================================== */
    auto *connCard = new QFrame(central);
    connCard->setObjectName(QStringLiteral("connCard"));
    auto *connVBox = new QVBoxLayout(connCard);
    connVBox->setContentsMargins(12, 10, 12, 10);
    connVBox->setSpacing(8);

    auto *connRow = new QHBoxLayout();
    connRow->setSpacing(8);

    auto *portLbl = new QLabel(QStringLiteral("Port (COM / JTAG):"), connCard);
    portLbl->setStyleSheet(QStringLiteral("background: transparent; font-weight: 600; color: #FFFFFF;"));
    connRow->addWidget(portLbl);

    auto *portCombo = new PortComboBox(connCard);
    portCombo->setMinimumWidth(270);
    portCombo->setToolTip(QStringLiteral("Click to automatically refresh and select COM / JTAG port"));
    portCombo->beforeShowPopup = [this]() { onPortDropdownAboutToShow(); };
    m_portCombo = portCombo;
    connRow->addWidget(m_portCombo);

    m_connectBtn = new QPushButton(QStringLiteral("Connect"), connCard);
    m_connectBtn->setObjectName(QStringLiteral("connectBtn"));
    m_connectBtn->setMinimumWidth(100);
    connRow->addWidget(m_connectBtn);

    m_testJtagBtn = new QPushButton(QStringLiteral("Test JTAG"), connCard);
    m_testJtagBtn->setObjectName(QStringLiteral("testJtagBtn"));
    m_testJtagBtn->setToolTip(QStringLiteral("Quick hardware check: verify JTAG connection & read XCK26 IDCODE"));
    m_testJtagBtn->setMinimumWidth(92);
    connRow->addWidget(m_testJtagBtn);

    connRow->addStretch();

    m_connStatusBadge = new QLabel(QStringLiteral("Not Connected"), connCard);
    m_connStatusBadge->setMargin(5);
    connRow->addWidget(m_connStatusBadge);

    connVBox->addLayout(connRow);

    /* Alert banner shown whenever JTAG port/driver is missing */
    m_driverAlertBar = new QFrame(connCard);
    m_driverAlertBar->setObjectName(QStringLiteral("driverAlertBar"));
    auto *alertRow = new QHBoxLayout(m_driverAlertBar);
    alertRow->setContentsMargins(10, 6, 10, 6);
    alertRow->setSpacing(10);

    m_driverAlertLabel = new QLabel(m_driverAlertBar);
    m_driverAlertLabel->setWordWrap(true);
    m_driverAlertLabel->setStyleSheet(QStringLiteral("background: transparent; color: #FFADA3; font-weight: 600;"));
    alertRow->addWidget(m_driverAlertLabel, 1);

    m_installDriverBtn = new QPushButton(QStringLiteral("Install JTAG Driver"), m_driverAlertBar);
    m_installDriverBtn->setObjectName(QStringLiteral("driverBtn"));
    alertRow->addWidget(m_installDriverBtn);

    m_driverAlertBar->setVisible(false);
    connVBox->addWidget(m_driverAlertBar);

    root->addWidget(connCard);

    /* =====================================================================
     * 1. Firmware Package (.flash only — streamlined & secure)
     * ===================================================================== */
    auto *fwGroup = new QGroupBox(QStringLiteral("1. Firmware Package (.flash)"), central);
    auto *fwVBox = new QVBoxLayout(fwGroup);
    fwVBox->setSpacing(8);

    auto *pkgRow = new QHBoxLayout();
    pkgRow->setSpacing(8);
    auto *pkgLbl = new QLabel(QStringLiteral("Firmware (.flash):"), fwGroup);
    pkgLbl->setMinimumWidth(105);
    m_pkgEdit = new QLineEdit(fwGroup);
    m_pkgEdit->setReadOnly(true);
    m_pkgEdit->setFocusPolicy(Qt::ClickFocus);
    m_pkgEdit->setPlaceholderText(QStringLiteral("Select K26 firmware package (.flash)..."));
    m_browsePkgBtn = new QPushButton(QStringLiteral("Select .flash File..."), fwGroup);
    m_browsePkgBtn->setMinimumWidth(145);
    pkgRow->addWidget(pkgLbl);
    pkgRow->addWidget(m_pkgEdit, 1);
    pkgRow->addWidget(m_browsePkgBtn);
    fwVBox->addLayout(pkgRow);

    auto *pkgMetaBox = new QFrame(fwGroup);
    pkgMetaBox->setObjectName(QStringLiteral("pkgMetaBox"));
    pkgMetaBox->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *pkgMetaRow = new QHBoxLayout(pkgMetaBox);
    pkgMetaRow->setContentsMargins(10, 7, 10, 7);
    pkgMetaRow->setSpacing(12);

    m_pkgStatusBadge = new QLabel(QStringLiteral("No .flash package selected"), pkgMetaBox);
    m_pkgStatusBadge->setTextFormat(Qt::RichText);
    m_pkgStatusBadge->setStyleSheet(QStringLiteral(
        "background: transparent; color: #A6A6A6; font-family: 'Consolas', 'Courier New', monospace; font-size: 11px; font-weight: 500;"));
    m_pkgMetaLabel = new QLabel(QStringLiteral("Size: —   |   Modified: —   |   MD5: —"), pkgMetaBox);
    m_pkgMetaLabel->setStyleSheet(QStringLiteral(
        "background: transparent; color: #9CDCFE; font-family: 'Consolas', 'Courier New', monospace; font-size: 11px;"));
    m_pkgMetaLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    pkgMetaRow->addWidget(m_pkgStatusBadge);
    pkgMetaRow->addStretch();
    pkgMetaRow->addWidget(m_pkgMetaLabel);
    fwVBox->addWidget(pkgMetaBox);

    auto *targetStrip = new QLabel(
        QStringLiteral("Target: K26 SOM / KV260 QSPI Flash (Offset: 0x00200000)   |   Auto-Verify: CRC32   |   Auto BP Unlock"),
        fwGroup);
    targetStrip->setStyleSheet(QStringLiteral("background: transparent; color: #A6A6A6; font-size: 11px; padding-top: 2px;"));
    fwVBox->addWidget(targetStrip);

    root->addWidget(fwGroup);

    /* =====================================================================
     * 2. Flashing Progress & 8-Step Checklist
     * ===================================================================== */
    auto *progGroup = new QGroupBox(QStringLiteral("2. Flashing Progress"), central);
    auto *progLayout = new QVBoxLayout(progGroup);
    progLayout->setSpacing(8);

    auto *actionRow = new QHBoxLayout();
    m_startBtn = new QPushButton(QStringLiteral("Start Flash"), progGroup);
    m_startBtn->setObjectName(QStringLiteral("startBtn"));
    m_startBtn->setMinimumHeight(36);
    m_startBtn->setMinimumWidth(160);

    m_abortBtn = new QPushButton(QStringLiteral("Abort"), progGroup);
    m_abortBtn->setObjectName(QStringLiteral("abortBtn"));
    m_abortBtn->setMinimumHeight(36);
    m_abortBtn->setMinimumWidth(96);
    m_abortBtn->setEnabled(false);

    m_resultBanner = new QLabel(QStringLiteral("Ready — Connect device, select firmware package (.flash), and click Start Flash"), progGroup);
    m_resultBanner->setAlignment(Qt::AlignVCenter | Qt::AlignLeft);
    m_resultBanner->setWordWrap(true);
    m_resultBanner->setMargin(8);
    m_resultBanner->setStyleSheet(QStringLiteral(
        "background: #252526; color: #E0E0E0; border: 1px solid #3E3E42; border-left: 3px solid #007ACC; "
        "border-radius: 3px; font-family: 'Segoe UI', sans-serif; font-size: 12px; font-weight: 500;"));

    actionRow->addWidget(m_startBtn);
    actionRow->addWidget(m_abortBtn);
    actionRow->addWidget(m_resultBanner, 1);
    progLayout->addLayout(actionRow);

    auto *barInfoRow = new QHBoxLayout();
    m_phaseLabel = new QLabel(QStringLiteral("Idle"), progGroup);
    m_phaseLabel->setStyleSheet(QStringLiteral("background: transparent; font-weight: 600; color: #D4D4D4;"));
    m_metricsLabel = new QLabel(QString(), progGroup);
    m_metricsLabel->setStyleSheet(QStringLiteral(
        "background: transparent; color: #9CDCFE; font-family: 'Consolas', 'Courier New', monospace; font-size: 11px;"));
    barInfoRow->addWidget(m_phaseLabel);
    barInfoRow->addStretch();
    barInfoRow->addWidget(m_metricsLabel);
    progLayout->addLayout(barInfoRow);

    m_progressBar = new QProgressBar(progGroup);
    m_progressBar->setRange(0, 100);
    m_progressBar->setValue(0);
    m_progressBar->setMinimumHeight(20);
    progLayout->addWidget(m_progressBar);

    m_checklist = new StepChecklistWidget(progGroup);
    progLayout->addWidget(m_checklist);

    root->addWidget(progGroup);

    /* =====================================================================
     * Bottom Panel (VS Code Integrated Terminal Style): UART Console & Flash Log
     * ===================================================================== */
    m_drawerTabs = new QTabWidget(central);
    m_drawerTabs->setMinimumHeight(180);

    m_uartMonitor = new UartMonitorWidget(m_drawerTabs);
    m_drawerTabs->addTab(m_uartMonitor, QStringLiteral("UART Console"));

    auto *logTab = new QWidget(m_drawerTabs);
    logTab->setStyleSheet(QStringLiteral("background-color: #1E1E1E;"));
    auto *logLayout = new QVBoxLayout(logTab);
    logLayout->setContentsMargins(8, 8, 8, 8);
    logLayout->setSpacing(6);

    auto *logTools = new QHBoxLayout();
    auto *openLogsBtn = new QPushButton(QStringLiteral("Open Logs Folder"), logTab);
    openLogsBtn->setToolTip(QStringLiteral("Open daily production flash history CSV logs (%APPDATA%/K26Flasher/logs)"));
    auto *copyLogBtn = new QPushButton(QStringLiteral("Copy Log"), logTab);
    auto *saveLogBtn = new QPushButton(QStringLiteral("Save Log..."), logTab);
    auto *clearLogBtn = new QPushButton(QStringLiteral("Clear"), logTab);
    logTools->addWidget(openLogsBtn);
    logTools->addStretch();
    logTools->addWidget(copyLogBtn);
    logTools->addWidget(saveLogBtn);
    logTools->addWidget(clearLogBtn);
    logLayout->addLayout(logTools);

    m_flashLog = new QPlainTextEdit(logTab);
    m_flashLog->setReadOnly(true);
    m_flashLog->setMaximumBlockCount(10000);
    QFont mono;
    mono.setFamilies({QStringLiteral("Consolas"), QStringLiteral("Courier New")});
    mono.setPointSize(9);
    mono.setStyleHint(QFont::Monospace);
    m_flashLog->setFont(mono);
    logLayout->addWidget(m_flashLog, 1);

    m_drawerTabs->addTab(logTab, QStringLiteral("Flash Log"));

    root->addWidget(m_drawerTabs, 1);

    /* Signals */
    connect(m_connectBtn, &QPushButton::clicked, this, &MainWindow::onToggleConnect);
    connect(m_testJtagBtn, &QPushButton::clicked, this, &MainWindow::onTestJtag);
    connect(m_installDriverBtn, &QPushButton::clicked, this, &MainWindow::onOpenDriverSetup);
    connect(m_uartMonitor, &UartMonitorWidget::connectionStateChanged,
            this, &MainWindow::onUartConnectionChanged);

    connect(m_browsePkgBtn, &QPushButton::clicked, this, &MainWindow::onBrowseFlashPackage);

    connect(m_startBtn, &QPushButton::clicked, this, &MainWindow::onStartFlash);
    connect(m_abortBtn, &QPushButton::clicked, this, &MainWindow::onAbortFlash);

    connect(openLogsBtn, &QPushButton::clicked, this, &MainWindow::onOpenFlashLogsFolder);
    connect(copyLogBtn, &QPushButton::clicked, this, &MainWindow::onCopyFlashLog);
    connect(saveLogBtn, &QPushButton::clicked, this, &MainWindow::onSaveFlashLog);
    connect(clearLogBtn, &QPushButton::clicked, m_flashLog, &QPlainTextEdit::clear);
}

void MainWindow::applyStyleSheet()
{
    /* Authentic Visual Studio Code Dark+ Theme */
    setStyleSheet(QStringLiteral(
        "QMainWindow, QWidget { background-color: #1E1E1E; color: #D4D4D4; font-family: 'Segoe UI', sans-serif; }"
        "QMenuBar { background-color: #323233; color: #CCCCCC; border-bottom: 1px solid #252526; padding: 2px 6px; }"
        "QMenuBar::item { background: transparent; color: #CCCCCC; padding: 4px 10px; border-radius: 3px; }"
        "QMenuBar::item:selected { background: #454646; color: #FFFFFF; }"
        "QMenu { background-color: #252526; color: #CCCCCC; border: 1px solid #454545; padding: 4px 0; }"
        "QMenu::item { padding: 5px 24px; color: #CCCCCC; }"
        "QMenu::item:selected { background-color: #094771; color: #FFFFFF; }"
        "QMenu::item:disabled { color: #8C8C8C; }"
        "QMenu::separator { height: 1px; background: #454545; margin: 4px 8px; }"
        "QStatusBar { background-color: #007ACC; color: #FFFFFF; border-top: 1px solid #0062A3; }"
        "QStatusBar::item { border: none; }"
        "QLabel#statusBarLabel { background: transparent; color: #FFFFFF; font-size: 11px; font-weight: 500; }"
        "QLabel { background: transparent; color: #CCCCCC; }"
        "QFrame#connCard { background-color: #252526; border: 1px solid #3E3E42; border-radius: 4px; }"
        "QFrame#pkgMetaBox { background-color: #1E1E1E; border: 1px solid #3E3E42; border-radius: 3px; }"
        "QFrame#driverAlertBar { background-color: #3A1D1D; border: 1px solid #BE1100; border-radius: 3px; }"
        "QGroupBox { background-color: #252526; border: 1px solid #3E3E42; border-radius: 4px; "
        "            margin-top: 10px; padding: 14px 10px 10px 10px; font-weight: 600; color: #E0E0E0; }"
        "QGroupBox::title { subcontrol-origin: margin; left: 10px; padding: 0 6px; color: #E0E0E0; background-color: #1E1E1E; }"
        "QLineEdit, QComboBox { background: #3C3C3C; border: 1px solid #474747; border-radius: 3px; "
        "                       padding: 4px 8px; color: #D4D4D4; selection-background-color: #264F78; selection-color: #FFFFFF; }"
        "QComboBox:hover:enabled { border: 1px solid #007ACC; }"
        "QLineEdit:focus, QComboBox:focus { border: 1px solid #007FD4; }"
        "QLineEdit:read-only { background: #2D2D30; color: #CCCCCC; border: 1px solid #3E3E42; }"
        "QLineEdit:disabled, QComboBox:disabled { background: #2D2D30; color: #8C8C8C; border: 1px solid #3E3E42; }"
        "QComboBox QAbstractItemView { background: #252526; color: #CCCCCC; selection-background-color: #094771; selection-color: #FFFFFF; border: 1px solid #454545; }"
        "QPushButton { background: #3C3C3C; border: 1px solid #474747; border-radius: 3px; "
        "              padding: 5px 12px; color: #CCCCCC; font-weight: 500; }"
        "QPushButton:hover { background: #4B4B4D; border-color: #5A5A5C; color: #FFFFFF; }"
        "QPushButton:pressed { background: #333336; }"
        "QPushButton:disabled { background: #2D2D30; color: #8C8C8C; border-color: #3E3E42; }"
        "QPushButton#connectBtn { background: #0E639C; color: #FFFFFF; border: 1px solid #1177BB; font-weight: 500; }"
        "QPushButton#connectBtn:hover { background: #1177BB; }"
        "QPushButton#connectBtn[connected=\"true\"] { background: #3C3C3C; color: #FFFFFF; border: 1px solid #3794FF; font-weight: 500; }"
        "QPushButton#connectBtn[connected=\"true\"]:hover { background: #5A2525; border-color: #F14C4C; color: #FFFFFF; }"
        "QPushButton#connectBtn:disabled { background: #2D2D30; color: #8C8C8C; border-color: #3E3E42; }"
        "QPushButton#testJtagBtn { background: #2D2D30; color: #9CDCFE; border: 1px solid #007ACC; font-weight: 500; }"
        "QPushButton#testJtagBtn:hover { background: #183049; color: #FFFFFF; }"
        "QPushButton#testJtagBtn:disabled { background: #2D2D30; color: #8C8C8C; border-color: #3E3E42; }"
        "QPushButton#driverBtn { background: #C72E2E; color: #FFFFFF; border: 1px solid #F14C4C; font-weight: 500; padding: 5px 14px; }"
        "QPushButton#driverBtn:hover { background: #D93838; }"
        "QPushButton#startBtn { background: #0E639C; color: #FFFFFF; border: 1px solid #1177BB; "
        "                       font-family: 'Segoe UI', sans-serif; font-size: 12px; font-weight: 500; }"
        "QPushButton#startBtn:hover { background: #1177BB; }"
        "QPushButton#startBtn:pressed { background: #0D5689; }"
        "QPushButton#startBtn:disabled { background: #2D2D30; color: #8C8C8C; border-color: #3E3E42; }"
        "QPushButton#abortBtn { background: #A1260D; color: #FFFFFF; border: 1px solid #C72E2E; "
        "                       font-family: 'Segoe UI', sans-serif; font-size: 12px; font-weight: 500; }"
        "QPushButton#abortBtn:hover { background: #C72E2E; }"
        "QPushButton#abortBtn:disabled { background: #2D2D30; color: #8C8C8C; border-color: #3E3E42; }"
        "QProgressBar { border: 1px solid #3E3E42; border-radius: 3px; text-align: center; "
        "               background: #1E1E1E; color: #FFFFFF; font-weight: 600; }"
        "QProgressBar::chunk { background-color: #007ACC; border-radius: 2px; }"
        "QTabWidget::pane { background: #1E1E1E; border: 1px solid #3E3E42; border-radius: 0px; top: -1px; }"
        "QTabBar::tab { background: #2D2D30; color: #B4B4B4; border: 1px solid #252526; border-bottom: none; "
        "               padding: 6px 16px; margin-right: 1px; font-weight: 500; }"
        "QTabBar::tab:hover { background: #333336; color: #D4D4D4; }"
        "QTabBar::tab:selected { background: #1E1E1E; color: #FFFFFF; font-weight: 600; "
        "                        border-top: 2px solid #007ACC; border-left: 1px solid #3E3E42; border-right: 1px solid #3E3E42; }"
        "QPlainTextEdit { background-color: #181818; color: #CCCCCC; border: 1px solid #3E3E42; border-radius: 3px; "
        "                 font-family: 'Consolas', 'Courier New', monospace; font-size: 12px; "
        "                 selection-background-color: #264F78; selection-color: #FFFFFF; }"
        "QScrollBar:vertical { background: #1E1E1E; width: 10px; margin: 0; }"
        "QScrollBar::handle:vertical { background: #424242; min-height: 24px; border-radius: 3px; }"
        "QScrollBar::handle:vertical:hover { background: #555555; }"
        "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0px; }"
        "QScrollBar:horizontal { background: #1E1E1E; height: 10px; margin: 0; }"
        "QScrollBar::handle:horizontal { background: #424242; min-width: 24px; border-radius: 3px; }"
        "QScrollBar::handle:horizontal:hover { background: #555555; }"
        "QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0px; }"
    ));
}

void MainWindow::loadSettings()
{
    m_config = AppSettings::load();

    if (!m_config.flashPackagePath.isEmpty() && QFileInfo::exists(m_config.flashPackagePath)) {
        const FlashPackageInfo info = FlashPackage::inspectPackage(m_config.flashPackagePath);
        if (info.valid) {
            m_flashPkg = info;
            m_pkgEdit->setText(m_flashPkg.packageFileName);
            m_pkgEdit->setToolTip(QDir::toNativeSeparators(m_flashPkg.packagePath));
        }
    }
    updatePackageDisplay();
}

void MainWindow::saveSettings()
{
    m_config.flashPackagePath = m_flashPkg.valid ? m_flashPkg.packagePath : QString();
    const QString portData = m_portCombo->currentData().toString();
    if (!portData.isEmpty()) {
        m_config.uartPortName = portData;
    }
    AppSettings::save(m_config);
}

void MainWindow::refreshComPortList(const QString &preferredPort)
{
    const QSignalBlocker blocker(m_portCombo);
    const QString prev = preferredPort.isEmpty() ? m_portCombo->currentData().toString() : preferredPort;
    m_portCombo->clear();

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
        const int idx = m_portCombo->count();
        m_portCombo->addItem(label, info.portName());
        if (isFtdi && firstFtdiIdx < 0) {
            firstFtdiIdx = idx;
        }
        if (!prev.isEmpty() && info.portName().compare(prev, Qt::CaseInsensitive) == 0) {
            selectIdx = idx;
        }
    }

    if (m_portCombo->count() == 0) {
        m_portCombo->addItem(QStringLiteral("(No COM port detected)"), QString());
    } else if (selectIdx >= 0) {
        m_portCombo->setCurrentIndex(selectIdx);
    } else if (firstFtdiIdx >= 0) {
        m_portCombo->setCurrentIndex(firstFtdiIdx);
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

    if (m_uartMonitor && m_uartMonitor->isConnected()) {
        const QString activePort = m_uartMonitor->connectedPortName();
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
            m_uartMonitor->disconnectPort();
            m_connected = false;
        }
    }

    const JtagDriverState prevState = m_lastJtagProbe.state;
    const QString keepPort = (m_uartMonitor && m_uartMonitor->isConnected())
                                 ? m_uartMonitor->connectedPortName()
                                 : QString();
    refreshComPortList(keepPort);
    probeJtagAndUpdateBanner(false);

    if (m_connected && m_lastJtagProbe.state != JtagDriverState::ReadyWinUsb &&
        !(m_uartMonitor && m_uartMonitor->isConnected())) {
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
        m_driverAlertBar->setVisible(false);
    } else {
        if (m_lastJtagProbe.state == JtagDriverState::NeedsWinUsbDriver) {
            m_driverAlertLabel->setText(QStringLiteral(
                "JTAG driver missing — JTAG IC driver is not installed yet. Click 'Install JTAG Driver' for 1-click Interface 0 setup."));
        } else {
            m_driverAlertLabel->setText(QStringLiteral(
                "JTAG port not detected — connect K26 USB cable or click 'Install JTAG Driver' for Interface 0 setup."));
        }
        m_driverAlertBar->setVisible(true);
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
        m_uartMonitor->disconnectPort();
        m_connected = false;
        updateConnectionBadge();
        updateActionButtons();
        return;
    }

    probeJtagAndUpdateBanner(false);

    const QString selectedPort = m_portCombo->currentData().toString();
    QString uartErr;
    bool uartOk = false;
    if (!selectedPort.isEmpty()) {
        uartOk = m_uartMonitor->connectToPort(selectedPort, m_config.uartBaudRate, &uartErr);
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
    m_resultBanner->setText(QStringLiteral("Testing JTAG connection & reading XCK26 IDCODE..."));
    m_resultBanner->setStyleSheet(vsCodeBlueBannerStyle());
    m_drawerTabs->setCurrentIndex(1);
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
        m_resultBanner->setText(QStringLiteral("JTAG OK — XCK26 IDCODE %1").arg(idcodeHex));
        m_resultBanner->setStyleSheet(vsCodeBlueBannerStyle());
        if (m_testTclPort == 0) {
            QMessageBox::information(this, QStringLiteral("Test JTAG — PASS"), detail);
        }
    } else {
        m_resultBanner->setText(QStringLiteral("JTAG TEST FAILED — %1").arg(detail.section(QLatin1Char('\n'), 0, 0)));
        m_resultBanner->setStyleSheet(QStringLiteral(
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
    const bool uartOpen = m_uartMonitor && m_uartMonitor->isConnected();

    m_connectBtn->setText(m_connected ? QStringLiteral("Disconnect") : QStringLiteral("Connect"));
    m_connectBtn->setProperty("connected", m_connected);
    m_connectBtn->style()->unpolish(m_connectBtn);
    m_connectBtn->style()->polish(m_connectBtn);
    const bool portSelectable = !m_connected && !m_flashing && !m_testingJtag;
    m_portCombo->setEnabled(portSelectable);
    if (m_connected) {
        m_portCombo->setToolTip(QStringLiteral("COM port selection locked while connected — click Disconnect to change port"));
    } else if (m_flashing || m_testingJtag) {
        m_portCombo->setToolTip(QStringLiteral("COM port selection locked during active operation"));
    } else {
        m_portCombo->setToolTip(QStringLiteral("Click to automatically refresh and select COM / JTAG port"));
    }

    if (m_connected && jtagReady && uartOpen) {
        m_connStatusBadge->setText(QStringLiteral("Connected (%1) — JTAG & UART Ready")
                                       .arg(m_uartMonitor->connectedPortName()));
        m_connStatusBadge->setStyleSheet(QStringLiteral(
            "background: #183049; color: #FFFFFF; border: 1px solid #007ACC; border-left: 3px solid #3794FF; "
            "border-radius: 3px; font-family: 'Segoe UI', sans-serif; font-size: 12px; font-weight: 500;"));
    } else if (m_connected && jtagReady) {
        m_connStatusBadge->setText(QStringLiteral("Connected — JTAG Ready"));
        m_connStatusBadge->setStyleSheet(QStringLiteral(
            "background: #183049; color: #FFFFFF; border: 1px solid #007ACC; border-left: 3px solid #3794FF; "
            "border-radius: 3px; font-family: 'Segoe UI', sans-serif; font-size: 12px; font-weight: 500;"));
    } else if (!jtagReady) {
        if (uartOpen) {
            m_connStatusBadge->setText(QStringLiteral("UART Connected (%1) — JTAG Driver Missing")
                                           .arg(m_uartMonitor->connectedPortName()));
        } else {
            m_connStatusBadge->setText(QStringLiteral("JTAG Driver Missing / Not Detected"));
        }
        m_connStatusBadge->setStyleSheet(QStringLiteral(
            "background: #3A1D1D; color: #FFADA3; border: 1px solid #BE1100; border-radius: 3px; font-weight: 600;"));
    } else {
        m_connStatusBadge->setText(QStringLiteral("JTAG Ready — Click Connect"));
        m_connStatusBadge->setStyleSheet(QStringLiteral(
            "background: #183049; color: #FFFFFF; border: 1px solid #007ACC; border-left: 3px solid #3794FF; "
            "border-radius: 3px; font-family: 'Segoe UI', sans-serif; font-size: 12px; font-weight: 500;"));
    }
}

void MainWindow::onOpenDriverSetup()
{
    DriverSetupDialog dlg(m_config.ftdi.expectedPid(), this);
    dlg.exec();
    const QString keepPort = (m_uartMonitor && m_uartMonitor->isConnected())
                                 ? m_uartMonitor->connectedPortName()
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
    viewer->setStyleSheet(QStringLiteral(
        "QTextBrowser { background-color: #1E1E1E; color: #D4D4D4; border: 1px solid #3E3E42; padding: 10px; }"));

    QFile f(AppPaths::userGuidePath());
    if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        viewer->setMarkdown(QString::fromUtf8(f.readAll()));
    } else {
        viewer->setMarkdown(QStringLiteral(
            "# K26 SOM QSPI Flasher — Quick Start\n\n"
            "1. Connect USB cable from PC to K26 carrier board / KV260 kit and power on (USB hot-plug auto-refreshes ports).\n"
            "2. Select the board COM port at the top and click **Connect**.\n"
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
        m_pkgStatusBadge->setText(statusHtml);
        m_pkgStatusBadge->setStyleSheet(QStringLiteral(
            "background: transparent; color: #FFFFFF; font-family: 'Consolas', 'Courier New', monospace; font-size: 11px; font-weight: 500;"));

        const QString modStr = m_flashPkg.lastModified.isValid()
            ? m_flashPkg.lastModified.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))
            : QStringLiteral("Unknown");
        m_pkgMetaLabel->setText(QStringLiteral("Size: %1   |   Modified: %2   |   MD5: %3")
                                    .arg(formatHumanBytes(m_flashPkg.packageSizeBytes),
                                         modStr,
                                         m_flashPkg.md5Hex));
    } else {
        m_pkgStatusBadge->setText(QStringLiteral("No valid .flash package selected"));
        m_pkgStatusBadge->setStyleSheet(QStringLiteral(
            "background: transparent; color: #A6A6A6; font-family: 'Consolas', 'Courier New', monospace; font-size: 11px; font-weight: 500;"));
        m_pkgMetaLabel->setText(QStringLiteral("Size: —   |   Modified: —   |   MD5: —"));
    }
}

void MainWindow::updateActionButtons()
{
    const bool busy = m_flashing || m_testingJtag;
    const bool cfgOk = (m_config.ftdi.preset != FtdiPreset::CustomCfg) ||
                       QFileInfo::exists(m_config.ftdi.customCfgPath);
    const bool pkgReady = m_flashPkg.isReadyToFlash();

    m_startBtn->setEnabled(!busy && pkgReady && cfgOk);
    m_abortBtn->setEnabled(m_flashing);

    m_browsePkgBtn->setEnabled(!busy);
    m_connectBtn->setEnabled(!busy);
    m_testJtagBtn->setEnabled(!busy && cfgOk);
    m_portCombo->setEnabled(!m_connected && !busy);
    if (m_connected) {
        m_portCombo->setToolTip(QStringLiteral("COM port selection locked while connected — click Disconnect to change port"));
    } else if (busy) {
        m_portCombo->setToolTip(QStringLiteral("COM port selection locked during active operation"));
    } else {
        m_portCombo->setToolTip(QStringLiteral("Click to automatically refresh and select COM / JTAG port"));
    }
    m_installDriverBtn->setEnabled(!busy);

    if (m_testJtagAct)   m_testJtagAct->setEnabled(!busy && cfgOk);
    if (m_verifyOnlyAct) m_verifyOnlyAct->setEnabled(!busy && pkgReady && cfgOk);
    if (m_eraseOnlyAct)  m_eraseOnlyAct->setEnabled(!busy && pkgReady && cfgOk);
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

    if (!m_uartMonitor->isConnected()) {
        const QString port = m_portCombo->currentData().toString();
        if (!port.isEmpty()) {
            if (m_uartMonitor->connectToPort(port, m_config.uartBaudRate, nullptr)) {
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
    m_checklist->resetAll();
    m_progressBar->setValue(0);
    m_phaseLabel->setText(QStringLiteral("Starting..."));
    m_metricsLabel->clear();

    QString opBanner;
    if (mode == FlashOperationMode::VerifyOnly) {
        opBanner = QStringLiteral("VERIFYING QSPI FLASH (OFFSET 0x200000, READ-ONLY) — Do not unplug USB or power off board");
    } else if (mode == FlashOperationMode::EraseOnly) {
        opBanner = QStringLiteral("ERASING QSPI FLASH (OFFSET 0x200000) — Do not unplug USB or power off board");
    } else {
        opBanner = QStringLiteral("FLASHING IN PROGRESS (OFFSET 0x200000) — Do not unplug USB or power off board");
    }
    m_resultBanner->setText(opBanner);
    m_resultBanner->setStyleSheet(vsCodeBlueBannerStyle());
    m_drawerTabs->setCurrentIndex(1);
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
    m_abortBtn->setEnabled(false);
    m_phaseLabel->setText(QStringLiteral("Aborting..."));
    appendLog(QStringLiteral("[WARN] Abort requested by operator..."), true);
    m_controller->requestAbort();
}

void MainWindow::onStepUpdated(int stepIndex, int statusInt, const QString &detail)
{
    m_checklist->updateStep(stepIndex, static_cast<StepStatus>(statusInt), detail);
}

void MainWindow::onProgressUpdated(int percent, const QString &phaseText, double speedKBps, int etaSec)
{
    m_progressBar->setValue(qBound(0, percent, 100));
    m_phaseLabel->setText(phaseText);

    QStringList metrics;
    if (speedKBps > 0.5) {
        metrics << QStringLiteral("%1 KB/s").arg(speedKBps, 0, 'f', 1);
    }
    if (etaSec > 0) {
        metrics << QStringLiteral("ETA: %1 s").arg(etaSec);
    }
    m_metricsLabel->setText(metrics.join(QStringLiteral("   |   ")));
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
        m_resultBanner->setText(QStringLiteral("PASS — %1").arg(summary));
        m_resultBanner->setStyleSheet(vsCodeBlueBannerStyle());
        appendLog(summary, false);

        if (m_activeOpMode == FlashOperationMode::FullFlash) {
            m_drawerTabs->setCurrentIndex(0);
        }
    } else {
        const QString hint = FlashController::formatFriendlyErrorHint(summary);
        QString bannerText = QStringLiteral("FAIL — %1").arg(summary);
        if (!hint.isEmpty()) {
            bannerText += QStringLiteral("\n") + hint;
        }
        m_resultBanner->setText(bannerText);
        m_resultBanner->setStyleSheet(QStringLiteral(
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
    m_flashLog->appendPlainText(QStringLiteral("[%1] %2%3").arg(stamp, prefix, text));
}

void MainWindow::onCopyFlashLog()
{
    QApplication::clipboard()->setText(m_flashLog->toPlainText());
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
    f.write(m_flashLog->toPlainText().toUtf8());
}
