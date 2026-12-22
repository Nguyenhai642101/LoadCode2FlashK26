#include "DriverSetupDialog.h"
#include "ThemeLoader.h"
#include "ui_DriverSetupDialog.h"

#include <QMessageBox>
#include <QTimer>

DriverSetupDialog::DriverSetupDialog(uint16_t preferredPid, QWidget *parent)
    : QDialog(parent)
    , ui(new Ui::DriverSetupDialog)
    , m_preferredPid(preferredPid)
{
    ui->setupUi(this);
    setStyleSheet(UiTheme::loadVsCodeDarkStyleSheet());

    ui->chipCombo->addItem(QStringLiteral("FT4232H — Kria KV260 / KR260 (VID:0403 PID:6011, Interface 0)"), 0x6011);
    ui->chipCombo->addItem(QStringLiteral("FT2232H — Generic K26 Carrier (VID:0403 PID:6010, Interface 0)"), 0x6010);
    if (m_preferredPid == 0x6010U) {
        ui->chipCombo->setCurrentIndex(1);
    }

    connect(ui->autoInstallBtn, &QPushButton::clicked, this, &DriverSetupDialog::onAutoInstallInterface0);
    connect(ui->zadigBtn, &QPushButton::clicked, this, &DriverSetupDialog::onLaunchZadig);
    connect(ui->recheckBtn, &QPushButton::clicked, this, &DriverSetupDialog::refreshStatus);
    connect(ui->closeBtn, &QPushButton::clicked, this, &QDialog::accept);

    m_pollTimer = new QTimer(this);
    m_pollTimer->setInterval(1500);
    connect(m_pollTimer, &QTimer::timeout, this, &DriverSetupDialog::refreshStatus);
    m_pollTimer->start();

    refreshStatus();
}

DriverSetupDialog::~DriverSetupDialog()
{
    delete ui;
}

uint16_t DriverSetupDialog::selectedTargetPid() const
{
    if (m_lastProbe.pid == 0x6010U || m_lastProbe.pid == 0x6011U) {
        return m_lastProbe.pid;
    }
    return static_cast<uint16_t>(ui->chipCombo->currentData().toUInt());
}

void DriverSetupDialog::refreshStatus()
{
    m_lastProbe = DriverHelper::probeFtdiJtagDriver(m_preferredPid);
    if (m_lastProbe.pid == 0x6011U) {
        ui->chipCombo->setCurrentIndex(0);
    } else if (m_lastProbe.pid == 0x6010U) {
        ui->chipCombo->setCurrentIndex(1);
    }

    switch (m_lastProbe.state) {
    case JtagDriverState::ReadyWinUsb:
        ui->statusBanner->setText(QStringLiteral("READY — %1").arg(m_lastProbe.summaryText));
        ui->statusBanner->setStyleSheet(QStringLiteral(
            "background: #183049; color: #FFFFFF; border: 1px solid #007ACC; border-left: 3px solid #3794FF; "
            "border-radius: 4px; font-family: 'Segoe UI', sans-serif; font-size: 12px; font-weight: 600;"));
        ui->detailLabel->setText(QStringLiteral(
            "JTAG IC Interface 0 already has WinUSB installed and ready. You can close this dialog and start flashing."));
        break;

    case JtagDriverState::NeedsWinUsbDriver: {
        const QString pidHex = QString::number(m_lastProbe.pid, 16).rightJustified(4, QLatin1Char('0')).toUpper();
        ui->statusBanner->setText(QStringLiteral("DRIVER MISSING — %1").arg(m_lastProbe.summaryText));
        ui->statusBanner->setStyleSheet(QStringLiteral(
            "background: #3A3012; color: #F5D06B; border: 1px solid #9E7C14; border-radius: 4px; font-weight: 600;"));
        ui->detailLabel->setText(QStringLiteral(
            "Detected FTDI JTAG IC (VID:0403 PID:%1, Interface 0). Click '1-Click Install JTAG Driver (Interface 0)' below.")
            .arg(pidHex));
        break;
    }

    case JtagDriverState::BoardNotDetected:
    case JtagDriverState::UnsupportedPlatform:
        ui->statusBanner->setText(m_lastProbe.summaryText);
        ui->statusBanner->setStyleSheet(QStringLiteral(
            "background: #3A1D1D; color: #FFADA3; border: 1px solid #BE1100; border-radius: 4px; font-weight: 600;"));
        ui->detailLabel->setText(QStringLiteral(
            "Connect the K26 board USB cable and power on, or choose your FTDI chip above to pre-install the Interface 0 driver."));
        break;
    }
}

void DriverSetupDialog::onAutoInstallInterface0()
{
    m_pollTimer->stop();
    ui->autoInstallBtn->setEnabled(false);
    ui->zadigBtn->setEnabled(false);
    ui->autoInstallBtn->setText(QStringLiteral("Installing WinUSB (Interface 0)..."));

    QString msg;
    const uint16_t targetPid = selectedTargetPid();
    const bool ok = DriverHelper::installWinUsbInterface0Elevated(targetPid, &msg);

    ui->autoInstallBtn->setText(QStringLiteral("1-Click Install JTAG Driver (Interface 0)"));
    ui->autoInstallBtn->setEnabled(true);
    ui->zadigBtn->setEnabled(true);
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
