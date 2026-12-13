// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Agent Changes: the review queue for what an MCP client or ACP agent changed. Each asset shows its
// state before and after the agent's edits (and a rendered model when it is one); the user accepts
// or rejects it, then applies the decisions as one undoable changeset.
#include <QWidget>

class QLabel;
class QCheckBox;
class QListWidget;
class QPushButton;
namespace nova {
namespace mcp {
class ChangesetQueue;
}

class ChangesetReviewPanel : public QWidget {
    Q_OBJECT
  public:
    explicit ChangesetReviewPanel(mcp::ChangesetQueue *queue, QWidget *parent = nullptr);
    void refresh();
    void selectAsset(const QString &path);

  signals:
    void openAsset(const QString &path);
    void reported(const QString &message); // for the status bar

  private:
    void showEntry();
    void decide(bool keep);
    int selected() const;
    void report(bool ok, const QString &done, const QString &error);
    mcp::ChangesetQueue *queue;
    QLabel *summary, *detail, *before, *after, *modelBefore, *modelAfter;
    QListWidget *entries;
    QCheckBox *pendingOnly;
    QPushButton *openButton;
    QPushButton *acceptButton, *rejectButton, *acceptAll, *rejectAll, *applyButton, *undoButton, *redoButton;
};

} // namespace nova
