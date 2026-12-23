#pragma once

#include "core/FlashController.h"
#include <QWidget>
#include <QElapsedTimer>
#include <array>

class QLabel;
class QTimer;

class StepChecklistWidget : public QWidget {
    Q_OBJECT
public:
    explicit StepChecklistWidget(QWidget *parent = nullptr);

    void setTargetMedia(FlashTargetMedia target);
    void resetAll();
    void updateStep(int stepIndex, StepStatus status, const QString &detail);

private:
    void advanceRunningAnimation();
    void syncAnimationTimer();

    struct RowWidgets {
        QLabel *iconLabel = nullptr;
        QLabel *titleLabel = nullptr;
        QLabel *detailLabel = nullptr;
        QLabel *timeLabel = nullptr;
        QElapsedTimer timer;
        bool running = false;
    };
    std::array<RowWidgets, kFlashStepCount> m_rows;
    QTimer *m_animTimer = nullptr;
    int m_animFrame = 0;
};
