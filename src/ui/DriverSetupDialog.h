#pragma once

#include "core/DriverHelper.h"
#include <QDialog>
#include <cstdint>

class QTimer;

QT_BEGIN_NAMESPACE
namespace Ui {
class DriverSetupDialog;
}
QT_END_NAMESPACE

class DriverSetupDialog : public QDialog {
    Q_OBJECT
public:
    explicit DriverSetupDialog(uint16_t preferredPid, QWidget *parent = nullptr);
    ~DriverSetupDialog() override;

private slots:
    void refreshStatus();
    void onAutoInstallInterface0();
    void onLaunchZadig();

private:
    Ui::DriverSetupDialog *ui = nullptr;
    uint16_t m_preferredPid = 0;
    DriverProbeResult m_lastProbe;
    QTimer *m_pollTimer = nullptr;

    uint16_t selectedTargetPid() const;
};
