#pragma once

#include "core/DriverHelper.h"
#include <QDialog>
#include <cstdint>

class QComboBox;
class QLabel;
class QPushButton;
class QTimer;

class DriverSetupDialog : public QDialog {
    Q_OBJECT
public:
    explicit DriverSetupDialog(uint16_t preferredPid, QWidget *parent = nullptr);

private slots:
    void refreshStatus();
    void onAutoInstallInterface0();
    void onLaunchZadig();

private:
    uint16_t m_preferredPid = 0;
    DriverProbeResult m_lastProbe;
    QLabel *m_statusBanner = nullptr;
    QLabel *m_detailLabel = nullptr;
    QComboBox *m_chipCombo = nullptr;
    QPushButton *m_autoInstallBtn = nullptr;
    QPushButton *m_zadigBtn = nullptr;
    QTimer *m_pollTimer = nullptr;

    uint16_t selectedTargetPid() const;
};
