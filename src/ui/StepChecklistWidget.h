#pragma once

#include "core/FlashController.h"
#include <QWidget>
#include <QElapsedTimer>
#include <array>

class QLabel;

class StepChecklistWidget : public QWidget {
    Q_OBJECT
public:
    explicit StepChecklistWidget(QWidget *parent = nullptr);

    void resetAll();
    void updateStep(int stepIndex, StepStatus status, const QString &detail);

private:
    struct RowWidgets {
        QLabel *iconLabel = nullptr;
        QLabel *titleLabel = nullptr;
        QLabel *detailLabel = nullptr;
        QLabel *timeLabel = nullptr;
        QElapsedTimer timer;
        bool running = false;
    };
    std::array<RowWidgets, kFlashStepCount> m_rows;
};
