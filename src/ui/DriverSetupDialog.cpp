#include "DriverSetupDialog.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

DriverSetupDialog::DriverSetupDialog(uint16_t preferredPid, QWidget *parent)
    : QDialog(parent)
    , m_preferredPid(preferredPid)
{
    setWindowTitle(QStringLiteral("Install JTAG IC Driver (Interface 0)"));
    setMinimumWidth(600);
    setStyleSheet(QStringLiteral(
        "QDialog { background-color: #1E1E1E; color: #D4D4D4; font-family: 'Segoe UI', sans-serif; }"
        "QLabel { background: transparent; color: #CCCCCC; }"
        "QComboBox { background: #3C3C3C; color: #CCCCCC; border: 1px solid #474747; border-radius: 3px; padding: 4px 8px; }"
        "QComboBox QAbstractItemView { background: #252526; color: #CCCCCC; selection-background-color: #094771; selection-color: #FFFFFF; border: 1px solid #454545; }"
        "QPushButton { background: #3C3C3C; color: #CCCCCC; border: 1px solid #474747; border-radius: 3px; padding: 6px 14px; font-weight: 500; }"
        "QPushButton:hover { background: #4B4B4D; color: #FFFFFF; }"
        "QPushButton:disabled { background: #2D2D30; color: #8C8C8C; border-color: #3E3E42; }"
    ));

    auto *root = new QVBoxLayout(this);
    root->setSpacing(12);
    root->setContentsMargins(18, 16, 18, 16);

    auto *title = new QLabel(QStringLiteral("One-Time JTAG IC Driver Setup (Safe Interface 0 Only)"), this);
    title->setStyleSheet(QStringLiteral("font-size: 14px; font-weight: 700; color: #FFFFFF;"));
    root->addWidget(title);

    m_statusBanner = new QLabel(this);
    m_statusBanner->setWordWrap(true);
    m_statusBanner->setMargin(10);
    root->addWidget(m_statusBanner);

    m_detailLabel = new QLabel(this);
    m_detailLabel->setWordWrap(true);
    m_detailLabel->setStyleSheet(QStringLiteral("color: #CCCCCC; font-size: 12px;"));
    root->addWidget(m_detailLabel);

    /* Safe 1-Click Interface 0 Installer box */
    auto *chipRow = new QHBoxLayout();
    chipRow->setSpacing(8);
    auto *chipLbl = new QLabel(QStringLiteral("Target FTDI JTAG IC:"), this);
    chipLbl->setStyleSheet(QStringLiteral("font-weight: 600; color: #D4D4D4;"));
    m_chipCombo = new QComboBox(this);
    m_chipCombo->addItem(QStringLiteral("FT4232H — Kria KV260 / KR260 (VID:0403 PID:6011, Interface 0)"), 0x6011);
    m_chipCombo->addItem(QStringLiteral("FT2232H — Generic K26 Carrier (VID:0403 PID:6010, Interface 0)"), 0x6010);
    if (m_preferredPid == 0x6010U) {
        m_chipCombo->setCurrentIndex(1);
    }
    chipRow->addWidget(chipLbl);
    chipRow->addWidget(m_chipCombo, 1);
    root->addLayout(chipRow);

    auto *safetyNote = new QLabel(QStringLiteral(
        "<b>Recommended: 1-Click Safe Install</b><br/>"
        "Installs Windows inbox <b>WinUSB</b> strictly to <code>VID_0403&amp;PID_6011/6010&amp;MI_00</code> (<b>Interface 0 ONLY</b>).<br/>"
        "<span style='color:#9CDCFE;'>UART COM ports (Interface 1 / 2 / 3) are never modified.</span><br/><br/>"
        "<b>Manual Fallback (Zadig):</b> Only needed if your custom carrier uses a non-standard USB ID. "
        "In Zadig, select <b>Interface 0 ONLY</b>, choose <b>WinUSB</b>, and click <b>Replace Driver</b>."
    ), this);
    safetyNote->setWordWrap(true);
    safetyNote->setStyleSheet(QStringLiteral(
        "background: #252526; border: 1px solid #3E3E42; border-radius: 4px; padding: 10px; color: #CCCCCC;"));
    root->addWidget(safetyNote);

    auto *btnRow = new QHBoxLayout();
    btnRow->setSpacing(8);

    m_autoInstallBtn = new QPushButton(QStringLiteral("1-Click Install JTAG Driver (Interface 0)"), this);
    m_autoInstallBtn->setStyleSheet(QStringLiteral(
        "QPushButton { background: #0E639C; color: #FFFFFF; border: 1px solid #1177BB; font-weight: 600; padding: 8px 16px; border-radius: 3px; }"
        "QPushButton:hover { background: #1177BB; }"
        "QPushButton:disabled { background: #2D2D30; color: #8C8C8C; border-color: #3E3E42; }"));

    m_zadigBtn = new QPushButton(QStringLiteral("Manual (Zadig)..."), this);
    auto *recheckBtn = new QPushButton(QStringLiteral("Re-check"), this);
    auto *closeBtn = new QPushButton(QStringLiteral("Close"), this);

    btnRow->addWidget(m_autoInstallBtn);
    btnRow->addWidget(m_zadigBtn);
    btnRow->addWidget(recheckBtn);
    btnRow->addStretch();
    btnRow->addWidget(closeBtn);
    root->addLayout(btnRow);

    connect(m_autoInstallBtn, &QPushButton::clicked, this, &DriverSetupDialog::onAutoInstallInterface0);
    connect(m_zadigBtn, &QPushButton::clicked, this, &DriverSetupDialog::onLaunchZadig);
    connect(recheckBtn, &QPushButton::clicked, this, &DriverSetupDialog::refreshStatus);
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);

    m_pollTimer = new QTimer(this);
    m_pollTimer->setInterval(1500);
    connect(m_pollTimer, &QTimer::timeout, this, &DriverSetupDialog::refreshStatus);
    m_pollTimer->start();

    refreshStatus();
}

uint16_t DriverSetupDialog::selectedTargetPid() const
{
    if (m_lastProbe.pid == 0x6010U || m_lastProbe.pid == 0x6011U) {
        return m_lastProbe.pid;
    }
    return static_cast<uint16_t>(m_chipCombo->currentData().toUInt());
}

void DriverSetupDialog::refreshStatus()
{
    m_lastProbe = DriverHelper::probeFtdiJtagDriver(m_preferredPid);
    if (m_lastProbe.pid == 0x6011U) {
        m_chipCombo->setCurrentIndex(0);
    } else if (m_lastProbe.pid == 0x6010U) {
        m_chipCombo->setCurrentIndex(1);
    }

    switch (m_lastProbe.state) {
    case JtagDriverState::ReadyWinUsb:
        m_statusBanner->setText(QStringLiteral("READY — %1").arg(m_lastProbe.summaryText));
        m_statusBanner->setStyleSheet(QStringLiteral(
            "background: #183049; color: #FFFFFF; border: 1px solid #007ACC; border-left: 3px solid #3794FF; "
            "border-radius: 4px; font-family: 'Segoe UI', sans-serif; font-size: 12px; font-weight: 600;"));
        m_detailLabel->setText(QStringLiteral(
            "JTAG IC Interface 0 already has WinUSB installed and ready. You can close this dialog and start flashing."));
        break;

    case JtagDriverState::NeedsWinUsbDriver: {
        const QString pidHex = QString::number(m_lastProbe.pid, 16).rightJustified(4, QLatin1Char('0')).toUpper();
        m_statusBanner->setText(QStringLiteral("DRIVER MISSING — %1").arg(m_lastProbe.summaryText));
        m_statusBanner->setStyleSheet(QStringLiteral(
            "background: #3A3012; color: #F5D06B; border: 1px solid #9E7C14; border-radius: 4px; font-weight: 600;"));
        m_detailLabel->setText(QStringLiteral(
            "Detected FTDI JTAG IC (VID:0403 PID:%1, Interface 0). Click '1-Click Install JTAG Driver (Interface 0)' below.")
            .arg(pidHex));
        break;
    }

    case JtagDriverState::BoardNotDetected:
    case JtagDriverState::UnsupportedPlatform:
        m_statusBanner->setText(m_lastProbe.summaryText);
        m_statusBanner->setStyleSheet(QStringLiteral(
            "background: #3A1D1D; color: #FFADA3; border: 1px solid #BE1100; border-radius: 4px; font-weight: 600;"));
        m_detailLabel->setText(QStringLiteral(
            "Connect the K26 board USB cable and power on, or choose your FTDI chip above to pre-install the Interface 0 driver."));
        break;
    }
}

void DriverSetupDialog::onAutoInstallInterface0()
{
    m_pollTimer->stop();
    m_autoInstallBtn->setEnabled(false);
    m_zadigBtn->setEnabled(false);
    m_autoInstallBtn->setText(QStringLiteral("Installing WinUSB (Interface 0)..."));

    QString msg;
    const uint16_t targetPid = selectedTargetPid();
    const bool ok = DriverHelper::installWinUsbInterface0Elevated(targetPid, &msg);

    m_autoInstallBtn->setText(QStringLiteral("1-Click Install JTAG Driver (Interface 0)"));
    m_autoInstallBtn->setEnabled(true);
    m_zadigBtn->setEnabled(true);
    refreshStatus();
    m_pollTimer->start();

    if (ok) {
        QMessageBox::information(this, QStringLiteral("JTAG Driver Installed"), msg);
    } else {
        QMessageBox::warning(this, QStringLiteral("JTAG Driver Installer"),
                             msg + QStringLiteral("\n\nTip: You can also use 'Manual (Zadig)...' as a fallback."));
    }
}

void DriverSetupDialog::onLaunchZadig()
{
    QString err;
    if (!DriverHelper::launchZadigElevated(&err)) {
        QMessageBox::warning(this, QStringLiteral("Manual Driver Installer (Zadig)"), err);
    }
}
