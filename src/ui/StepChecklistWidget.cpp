#include "StepChecklistWidget.h"

#include <QGridLayout>
#include <QLabel>

StepChecklistWidget::StepChecklistWidget(QWidget *parent)
    : QWidget(parent)
{
    setStyleSheet(QStringLiteral("StepChecklistWidget { background-color: #252526; }"));

    auto *grid = new QGridLayout(this);
    grid->setContentsMargins(8, 6, 8, 6);
    grid->setHorizontalSpacing(10);
    grid->setVerticalSpacing(6);
    grid->setColumnStretch(1, 2);
    grid->setColumnStretch(2, 3);

    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

    for (int i = 0; i < kFlashStepCount; ++i) {
        auto &row = m_rows[static_cast<size_t>(i)];

        row.iconLabel = new QLabel(this);
        row.iconLabel->setFixedSize(22, 20);
        row.iconLabel->setAlignment(Qt::AlignCenter);

        row.titleLabel = new QLabel(
            QStringLiteral("%1. %2").arg(i + 1).arg(FlashController::stepTitle(static_cast<FlashStep>(i))),
            this);
        row.titleLabel->setMinimumHeight(20);

        row.detailLabel = new QLabel(this);
        row.detailLabel->setMinimumHeight(20);
        row.detailLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);

        row.timeLabel = new QLabel(this);
        row.timeLabel->setFixedSize(56, 20);
        row.timeLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);

        grid->addWidget(row.iconLabel, i, 0);
        grid->addWidget(row.titleLabel, i, 1);
        grid->addWidget(row.detailLabel, i, 2);
        grid->addWidget(row.timeLabel, i, 3);
    }

    resetAll();
}

void StepChecklistWidget::resetAll()
{
    for (int i = 0; i < kFlashStepCount; ++i) {
        updateStep(i, StepStatus::Pending, QString());
        m_rows[static_cast<size_t>(i)].timeLabel->clear();
        m_rows[static_cast<size_t>(i)].running = false;
    }
}

void StepChecklistWidget::updateStep(int stepIndex, StepStatus status, const QString &detail)
{
    if (stepIndex < 0 || stepIndex >= kFlashStepCount) {
        return;
    }
    auto &row = m_rows[static_cast<size_t>(stepIndex)];

    /* VS Code Dark+ semantic step colors */
    switch (status) {
    case StepStatus::Pending:
        row.iconLabel->setText(QString::fromUtf8("\xE2\x97\x8B")); /* ○ */
        row.iconLabel->setStyleSheet(QStringLiteral("background: transparent; color: #6E7681; font-weight: bold;"));
        row.titleLabel->setStyleSheet(QStringLiteral("background: transparent; color: #9D9D9D;"));
        row.detailLabel->setStyleSheet(QStringLiteral("background: transparent; color: #858585;"));
        row.running = false;
        break;

    case StepStatus::Running:
        row.iconLabel->setText(QString::fromUtf8("\xE2\x96\xB6")); /* ▶ */
        row.iconLabel->setStyleSheet(QStringLiteral("background: transparent; color: #3794FF; font-weight: bold;"));
        row.titleLabel->setStyleSheet(QStringLiteral("background: transparent; color: #FFFFFF; font-weight: 600;"));
        row.detailLabel->setStyleSheet(QStringLiteral("background: transparent; color: #4FC1FF;"));
        if (!row.running) {
            row.timer.start();
            row.running = true;
            row.timeLabel->setText(QStringLiteral("..."));
            row.timeLabel->setStyleSheet(QStringLiteral("background: transparent; color: #4FC1FF;"));
        }
        break;

    case StepStatus::Done:
        row.iconLabel->setText(QString::fromUtf8("\xE2\x9C\x94")); /* ✔ */
        row.iconLabel->setStyleSheet(QStringLiteral("background: transparent; color: #89D185; font-weight: bold;"));
        row.titleLabel->setStyleSheet(QStringLiteral("background: transparent; color: #D4D4D4;"));
        row.detailLabel->setStyleSheet(QStringLiteral("background: transparent; color: #89D185;"));
        if (row.running) {
            row.timeLabel->setText(QStringLiteral("%1 s").arg(row.timer.elapsed() / 1000.0, 0, 'f', 1));
            row.timeLabel->setStyleSheet(QStringLiteral("background: transparent; color: #858585;"));
            row.running = false;
        }
        break;

    case StepStatus::Failed:
        row.iconLabel->setText(QString::fromUtf8("\xE2\x9C\x96")); /* ✖ */
        row.iconLabel->setStyleSheet(QStringLiteral("background: transparent; color: #F14C4C; font-weight: bold;"));
        row.titleLabel->setStyleSheet(QStringLiteral("background: transparent; color: #F48771; font-weight: 600;"));
        row.detailLabel->setStyleSheet(QStringLiteral("background: transparent; color: #F14C4C; font-weight: 500;"));
        if (row.running) {
            row.timeLabel->setText(QStringLiteral("%1 s").arg(row.timer.elapsed() / 1000.0, 0, 'f', 1));
            row.timeLabel->setStyleSheet(QStringLiteral("background: transparent; color: #F14C4C;"));
            row.running = false;
        }
        break;

    case StepStatus::Skipped:
        row.iconLabel->setText(QStringLiteral("-"));
        row.iconLabel->setStyleSheet(QStringLiteral("background: transparent; color: #6E7681;"));
        row.titleLabel->setStyleSheet(QStringLiteral("background: transparent; color: #6E7681;"));
        row.detailLabel->setStyleSheet(QStringLiteral("background: transparent; color: #6E7681;"));
        row.running = false;
        break;
    }

    row.detailLabel->setText(detail);
}
