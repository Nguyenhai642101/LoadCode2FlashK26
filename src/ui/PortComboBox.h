#pragma once

#include <QComboBox>

/* Custom QComboBox promoted in MainWindow.ui:
 * Automatically emits aboutToShowPopup() when opened while enabled (disconnected),
 * allowing MainWindow to refresh COM ports and JTAG status without a Refresh button. */
class PortComboBox : public QComboBox {
    Q_OBJECT
public:
    explicit PortComboBox(QWidget *parent = nullptr)
        : QComboBox(parent)
    {}

    void showPopup() override
    {
        if (!isEnabled()) {
            return;
        }
        emit aboutToShowPopup();
        QComboBox::showPopup();
    }

signals:
    void aboutToShowPopup();
};
