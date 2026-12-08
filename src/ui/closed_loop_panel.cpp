// SPDX-License-Identifier: GPL-3.0-or-later
#include "closed_loop_panel.h"
#include "theme.h"
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

namespace nova {
using namespace testing;
namespace {
constexpr int Shown = 64; // icons are shown at least this size, nearest-neighbour

QLabel *picture(const QImage &image, const QString &name) {
    auto label = new QLabel;
    label->setAlignment(Qt::AlignCenter);
    label->setAccessibleName(name);
    if (!image.isNull()) {
        const int side = qMax(Shown, image.width());
        label->setPixmap(QPixmap::fromImage(image.scaled(side, side, Qt::KeepAspectRatio, Qt::FastTransformation)));
    }
    return label;
}

QString stageText(ClosedLoop::Stage stage) {
    switch (stage) {
    case ClosedLoop::Stage::Idle: return {};
    case ClosedLoop::Stage::Waiting: return "Waiting for saves to settle…";
    case ClosedLoop::Stage::Syncing: return "Syncing the saved pack…";
    case ClosedLoop::Stage::Reloading: return "Reloading in Minecraft…";
    case ClosedLoop::Stage::Capturing: return "Minecraft is drawing the saved items…";
    }
    return {};
}
} // namespace

ClosedLoopPanel::ClosedLoopPanel(ClosedLoop *closedLoop, QWidget *parent) : QDialog(parent), loop(closedLoop) {
    setObjectName("closedLoopPanel");
    setWindowTitle("Live Sync & Compare");
    setModal(false);
    resize(720, 520);
    auto layout = new QVBoxLayout(this);
    layout->setContentsMargins(ui::PanelPadding, ui::PanelPadding, ui::PanelPadding, ui::PanelPadding);
    layout->setSpacing(ui::SpaceL);
    auto heading = new QHBoxLayout;
    badge = new QLabel;
    badge->setObjectName("closedLoopBadge");
    badge->setProperty("role", "strong");
    heading->addWidget(badge);
    status = ui::hint("Save a pack file while Minecraft runs from Nova's test environment.");
    status->setObjectName("closedLoopStatus");
    status->setWordWrap(true);
    heading->addWidget(status, 1);
    layout->addLayout(heading);
    results = new QTableWidget(0, 5);
    results->setObjectName("closedLoopResults");
    results->setAccessibleName("Drift between Nova's preview and Minecraft");
    results->setHorizontalHeaderLabels({"Item", "Nova Preview", "Live Minecraft", "Drift Heatmap", "Result"});
    results->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    results->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);
    results->verticalHeader()->hide();
    results->setEditTriggers(QAbstractItemView::NoEditTriggers);
    results->setSelectionMode(QAbstractItemView::NoSelection);
    layout->addWidget(results, 1);
    auto buttons = new QHBoxLayout;
    cancelButton = new QPushButton("Cancel Run");
    cancelButton->setObjectName("closedLoopCancel");
    cancelButton->setEnabled(false);
    auto close = new QPushButton("Close");
    buttons->addWidget(cancelButton);
    buttons->addStretch();
    buttons->addWidget(close);
    layout->addLayout(buttons);
    connect(close, &QPushButton::clicked, this, &QDialog::close);
    connect(cancelButton, &QPushButton::clicked, loop, &ClosedLoop::cancel);
    connect(loop, &ClosedLoop::stageChanged, this, &ClosedLoopPanel::stageChanged);
    connect(loop, &ClosedLoop::finished, this, &ClosedLoopPanel::showReport);
}

QString ClosedLoopPanel::badgeText() const { return badge->text(); }

void ClosedLoopPanel::stageChanged(ClosedLoop::Stage stage) {
    cancelButton->setEnabled(stage != ClosedLoop::Stage::Idle);
    if (stage != ClosedLoop::Stage::Idle)
        status->setText(stageText(stage));
}

void ClosedLoopPanel::showReport(const ClosedLoopReport &report) {
    using O = ClosedLoopReport::Outcome;
    if (report.outcome == O::Superseded)
        return; // the follow-up run reports instead
    const auto &t = ui::current();
    badge->setText(outcomeText(report.outcome));
    const QColor ink = report.outcome == O::Passed  ? t.success
                       : report.outcome == O::Drifted ? t.danger
                                                      : t.warning;
    badge->setStyleSheet(QString("color: %1").arg(ink.name()));
    status->setText(report.message + (report.confirmedBy.isEmpty() ? QString()
                                                                    : " · reload confirmed by the " + report.confirmedBy) +
                    QString(" · %1 s").arg(QString::number(double(report.elapsedMs) / 1000.0, 'f', 1)));
    results->setRowCount(0);
    for (const auto &entry : report.results) {
        const auto &drift = entry.drift;
        const int row = results->rowCount();
        results->insertRow(row);
        results->setItem(row, 0, new QTableWidgetItem(entry.item));
        results->setCellWidget(row, 1, picture(drift.expected, "Nova preview of " + entry.item));
        results->setCellWidget(row, 2, picture(drift.actual, "Minecraft's icon of " + entry.item));
        results->setCellWidget(row, 3, picture(drift.heatmap, "Drift heatmap of " + entry.item));
        QString verdict = entry.note;
        QColor color = t.muted;
        if (verdict.isEmpty() && drift.matches()) {
            verdict = "Pass";
            color = t.success;
        } else if (verdict.isEmpty()) {
            verdict = QString("Drift · %1% of pixels changed · max Δ %2 · mean Δ %3")
                          .arg(QString::number(100.0 * drift.changedRatio(), 'f', 1))
                          .arg(drift.maxDelta)
                          .arg(QString::number(drift.meanDelta, 'f', 1));
            color = t.danger;
        }
        auto item = new QTableWidgetItem(verdict);
        item->setForeground(color);
        results->setItem(row, 4, item);
        results->setRowHeight(row, qMax(Shown, 16 * qMax(1, report.guiScale)) + ui::SpaceL);
    }
}

} // namespace nova
