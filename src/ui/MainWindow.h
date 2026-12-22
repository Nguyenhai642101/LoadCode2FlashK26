#pragma once

#include "core/AppSettings.h"
#include "core/DriverHelper.h"
#include "core/FlashController.h"
#include "core/FlashHistoryLogger.h"
#include "core/FlashPackage.h"

#include <QMainWindow>
#include <QThread>

class QLabel;
class QTimer;

QT_BEGIN_NAMESPACE
namespace Ui {
class MainWindow;
}
QT_END_NAMESPACE

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

    /* Public inspection helpers for automated GUI tests */
    bool isDeviceConnected() const { return m_connected; }
    bool isPortSelectorEnabled() const;
    int portDropdownRefreshCount() const { return m_portRefreshCount; }
    void openPortDropdownForTest();
    void setJtagConnectedForTest(bool connected, JtagDriverState jtagState = JtagDriverState::ReadyWinUsb);
    bool isDriverAlertVisible() const;
    QString connectionStatusText() const;
    QString flashPackageDisplayName() const;
    QString flashPackageMetaText() const;
    bool isStartFlashEnabled() const;
    bool isTestJtagEnabled() const;
    bool loadFlashPackage(const QString &flashPath, bool showErrorDialog = false);
    void triggerUsbHotplugRefresh();
    void setTestTclEndpoint(quint16 port, const QString &flasherElfOverride, int pollIntervalMs = 20);
    void startOperationForTest(FlashOperationMode mode, uint32_t eraseLengthBytes = 0U);
    void startTestJtagForTest();
    void setDrawerTabIndex(int index);
    bool isOperationActive() const { return m_flashing || m_testingJtag; }
    QString flashLogText() const;
    QString resultBannerText() const;

protected:
    void closeEvent(QCloseEvent *event) override;
    bool nativeEvent(const QByteArray &eventType, void *message, qintptr *result) override;

private slots:
    void onPortDropdownAboutToShow();
    void onUsbDeviceChanged();
    void onToggleConnect();
    void onTestJtag();
    void onVerifyFlashOnly();
    void onEraseFlashOnly();
    void onJtagTestFinished(bool success, const QString &idcodeHex, const QString &detail);
    void onUartConnectionChanged(bool connected, const QString &portName, const QString &errorMsg);
    void onOpenDriverSetup();
    void onOpenFlashLogsFolder();
    void onOpenAdvancedSettings();
    void onOpenUserGuide();
    void onAbout();

    void onBrowseFlashPackage();
    void onStartFlash();
    void onAbortFlash();

    void onStepUpdated(int stepIndex, int statusInt, const QString &detail);
    void onProgressUpdated(int percent, const QString &phaseText, double speedKBps, int etaSec);
    void onLogMessage(const QString &msg, bool isError);
    void onFlashHistoryReady(const FlashHistoryEntry &entry);
    void onFlashFinished(bool success, const QString &summary);

    void onCopyFlashLog();
    void onSaveFlashLog();

private:
    Ui::MainWindow *ui = nullptr;
    AppConfig m_config;
    FlashPackageInfo m_flashPkg;
    DriverProbeResult m_lastJtagProbe;
    bool m_flashing = false;
    bool m_testingJtag = false;
    bool m_connected = false;
    int m_portRefreshCount = 0;
    FlashOperationMode m_activeOpMode = FlashOperationMode::FullFlash;
    quint16 m_testTclPort = 0;
    QString m_testFlasherElfOverride;
    int m_testPollIntervalMs = 100;

    QThread *m_workerThread = nullptr;
    FlashController *m_controller = nullptr;
    QTimer *m_usbHotplugTimer = nullptr;

    QLabel *m_statusLeftLbl = nullptr;
    QLabel *m_statusRightLbl = nullptr;

    void setupConnections();
    void setupStatusBar();
    void applyStyleSheet();
    void loadSettings();
    void saveSettings();
    void refreshComPortList(const QString &preferredPort = QString());
    void probeJtagAndUpdateBanner(bool showPopupIfMissing);
    void showMissingDriverPopup();
    void updatePackageDisplay();
    void launchQspiOperation(FlashOperationMode mode, uint32_t eraseLengthBytes = 0U);
    void updateActionButtons();
    void updateConnectionBadge();
    void appendLog(const QString &text, bool isError);
};
