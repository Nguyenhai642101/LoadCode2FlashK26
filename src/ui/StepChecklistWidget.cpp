#include "StepChecklistWidget.h"

#include <QGridLayout>
#include <QLabel>
#include <QTimer>

namespace {
QString runningDotsForFrame(int frame)
{
    switch (frame % 3) {
    case 0:  return QStringLiteral(".  ");
    case 1:  return QStringLiteral(".. ");
    default: return QStringLiteral("...");
    }
}
} // namespace

StepChecklistWidget::StepChecklistWidget(QWidget *parent)
    : QWidget(parent)
{
    setStyleSheet(QStringLiteral("StepChecklistWidget { background-color: #252526; }"));

    m_animTimer = new QTimer(this);
    m_animTimer->setInterval(300);
    connect(m_animTimer, &QTimer::timeout, this, &StepChecklistWidget::advanceRunningAnimation);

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

void StepChecklistWidget::setTargetMedia(FlashTargetMedia target)
{
    for (int i = 0; i < kFlashStepCount; ++i) {
        auto &row = m_rows[static_cast<size_t>(i)];
        if (row.titleLabel) {
            row.titleLabel->setText(
                QStringLiteral("%1. %2")
                    .arg(i + 1)
                    .arg(FlashController::stepTitle(static_cast<FlashStep>(i), target)));
        }
    }
}

void StepChecklistWidget::resetAll()
{
    for (int i = 0; i < kFlashStepCount; ++i) {
        updateStep(i, StepStatus::Pending, QString());
        m_rows[static_cast<size_t>(i)].timeLabel->clear();
        m_rows[static_cast<size_t>(i)].running = false;
    }
    m_animFrame = 0;
    syncAnimationTimer();
}

void StepChecklistWidget::advanceRunningAnimation()
{
    m_animFrame = (m_animFrame + 1) % 3;
    const QString dots = runningDotsForFrame(m_animFrame);
    for (auto &row : m_rows) {
        if (row.running && row.timeLabel) {
            row.timeLabel->setText(dots);
        }
    }
}

void StepChecklistWidget::syncAnimationTimer()
{
    bool anyRunning = false;
    for (const auto &row : m_rows) {
        if (row.running) {
            anyRunning = true;
            break;
        }
    }
    if (anyRunning) {
        if (!m_animTimer->isActive()) {
            m_animTimer->start();
        }
    } else if (m_animTimer->isActive()) {
        m_animTimer->stop();
        m_animFrame = 0;
    }
}

void StepChecklistWidget::updateStep(int stepIndex, StepStatus status, const QString &detail)
{
    if (stepIndex < 0 || stepIndex >= kFlashStepCount) {
        return;
    }
    auto &row = m_rows[static_cast<size_t>(stepIndex)];

    /* Official VS Code Dark+ semantic step colors (all readable text >= WCAG AA/AAA on #252526):
     * - Pending : muted gray (#858585 icon / #A6A6A6 title / #9D9D9D detail)
     * - Running : warm VS Code Amber (#E2C08D = gitDecoration.modifiedResourceForeground) + bright white title
     * - Done    : VS Code accent blue checkmark (#3794FF) + high-contrast Ice Blue text (#9CDCFE, 10.3:1 AAA)
     * - Failed  : VS Code Red icon (#F14C4C) + crisp errorForeground text (#FFADA3 title / #F48771 detail)
     * - Skipped : readable muted slate (#8E9299, 4.9:1 AA) */
    switch (status) {
    case StepStatus::Pending:
        row.iconLabel->setText(QString::fromUtf8("\xE2\x97\x8B")); /* ○ */
        row.iconLabel->setStyleSheet(QStringLiteral("background: transparent; color: #858585; font-weight: bold;"));
        row.titleLabel->setStyleSheet(QStringLiteral("background: transparent; color: #A6A6A6;"));
        row.detailLabel->setStyleSheet(QStringLiteral("background: transparent; color: #9D9D9D;"));
        row.running = false;
        break;

    case StepStatus::Running:
        row.iconLabel->setText(QString::fromUtf8("\xE2\x96\xB6")); /* ▶ */
        row.iconLabel->setStyleSheet(QStringLiteral("background: transparent; color: #E2C08D; font-weight: 600;"));
        row.titleLabel->setStyleSheet(QStringLiteral("background: transparent; color: #FFFFFF; font-weight: 600;"));
        row.detailLabel->setStyleSheet(QStringLiteral("background: transparent; color: #E2C08D; font-weight: 500;"));
        if (!row.running) {
            row.timer.start();
            row.running = true;
            m_animFrame = 0;
            row.timeLabel->setText(runningDotsForFrame(m_animFrame));
            row.timeLabel->setStyleSheet(QStringLiteral(
                "background: transparent; color: #E2C08D; font-family: 'Consolas', 'Courier New', monospace; font-size: 11px; font-weight: 600;"));
        }
        break;

    case StepStatus::Done:
        row.iconLabel->setText(QString::fromUtf8("\xE2\x9C\x94")); /* ✔ */
        row.iconLabel->setStyleSheet(QStringLiteral("background: transparent; color: #3794FF; font-weight: 600;"));
        row.titleLabel->setStyleSheet(QStringLiteral("background: transparent; color: #CCCCCC;"));
        row.detailLabel->setStyleSheet(QStringLiteral("background: transparent; color: #9CDCFE;"));
        if (row.running) {
            row.timeLabel->setText(QStringLiteral("%1 s").arg(row.timer.elapsed() / 1000.0, 0, 'f', 1));
            row.timeLabel->setStyleSheet(QStringLiteral(
                "background: transparent; color: #A6A6A6; font-family: 'Consolas', 'Courier New', monospace; font-size: 11px;"));
            row.running = false;
        }
        break;

    case StepStatus::Failed:
        row.iconLabel->setText(QString::fromUtf8("\xE2\x9C\x96")); /* ✖ */
        row.iconLabel->setStyleSheet(QStringLiteral("background: transparent; color: #F14C4C; font-weight: 600;"));
        row.titleLabel->setStyleSheet(QStringLiteral("background: transparent; color: #FFADA3; font-weight: 600;"));
        row.detailLabel->setStyleSheet(QStringLiteral("background: transparent; color: #F48771; font-weight: 500;"));
        if (row.running) {
            row.timeLabel->setText(QStringLiteral("%1 s").arg(row.timer.elapsed() / 1000.0, 0, 'f', 1));
            row.timeLabel->setStyleSheet(QStringLiteral(
                "background: transparent; color: #F48771; font-family: 'Consolas', 'Courier New', monospace; font-size: 11px;"));
            row.running = false;
        }
        break;

    case StepStatus::Skipped:
        row.iconLabel->setText(QStringLiteral("-"));
        row.iconLabel->setStyleSheet(QStringLiteral("background: transparent; color: #8E9299;"));
        row.titleLabel->setStyleSheet(QStringLiteral("background: transparent; color: #8E9299;"));
        row.detailLabel->setStyleSheet(QStringLiteral("background: transparent; color: #8E9299;"));
        row.running = false;
        break;
    }

    row.detailLabel->setText(detail);
    syncAnimationTimer();
}
