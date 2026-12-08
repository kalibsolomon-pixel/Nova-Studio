// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Live Sync & Compare results: Nova's preview, what Minecraft drew after the reload, and the drift
// heatmap for each saved item, with a pass or drift badge. A modeless window that follows the
// closed loop; it never blocks editing.
#include "closed_loop.h"
#include <QDialog>

class QLabel;
class QPushButton;
class QTableWidget;
namespace nova {

class ClosedLoopPanel : public QDialog {
    Q_OBJECT
  public:
    explicit ClosedLoopPanel(testing::ClosedLoop *loop, QWidget *parent = nullptr);
    void showReport(const testing::ClosedLoopReport &report);
    QString badgeText() const; // "Pass", "Drift", ... for the latest report

  private:
    void stageChanged(testing::ClosedLoop::Stage stage);
    testing::ClosedLoop *loop;
    QLabel *badge, *status;
    QTableWidget *results;
    QPushButton *cancelButton;
};

} // namespace nova
