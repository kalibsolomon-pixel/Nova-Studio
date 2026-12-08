// SPDX-License-Identifier: GPL-3.0-or-later
#include "changeset_review.h"
#include "changeset.h"
#include "theme.h"
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QVBoxLayout>

namespace nova {
using mcp::ChangeEntry;
namespace {
constexpr int Shown = 96;

QLabel *picture(const QString &name, const QString &accessible) {
    auto label = new QLabel;
    label->setObjectName(name);
    label->setAccessibleName(accessible);
    label->setAlignment(Qt::AlignCenter);
    label->setMinimumSize(Shown, Shown);
    return label;
}

void display(QLabel *label, const QImage &image, const QString &absent) {
    if (image.isNull()) {
        label->setPixmap({});
        label->setText(absent);
        return;
    }
    const int side = qMax(Shown, qMax(image.width(), image.height()));
    label->setText({});
    label->setPixmap(QPixmap::fromImage(image.scaled(side, side, Qt::KeepAspectRatio,
                                                     image.width() <= 32 ? Qt::FastTransformation
                                                                         : Qt::SmoothTransformation)));
}
} // namespace

ChangesetReviewPanel::ChangesetReviewPanel(mcp::ChangesetQueue *changes, QWidget *parent)
    : QWidget(parent), queue(changes) {
    setObjectName("changesetReview");
    auto layout = new QVBoxLayout(this);
    layout->setContentsMargins(ui::PanelPadding, ui::SpaceL, ui::PanelPadding, ui::SpaceL);
    layout->setSpacing(ui::SpaceL);
    summary = ui::hint("No agent changes to review.");
    summary->setObjectName("changesetSummary");
    summary->setWordWrap(true);
    layout->addWidget(summary);
    entries = new QListWidget;
    entries->setObjectName("changesetEntries");
    entries->setAccessibleName("Assets the agent changed");
    entries->setMinimumHeight(80);
    layout->addWidget(entries, 1);

    auto pictures = new QGridLayout;
    pictures->setSpacing(ui::SpaceM);
    before = picture("changesetBefore", "Before the agent's edits");
    after = picture("changesetAfter", "After the agent's edits");
    modelBefore = picture("changesetModelBefore", "Model before the agent's edits");
    modelAfter = picture("changesetModelAfter", "Model after the agent's edits");
    pictures->addWidget(ui::hint("Before"), 0, 0, Qt::AlignHCenter);
    pictures->addWidget(ui::hint("After"), 0, 1, Qt::AlignHCenter);
    pictures->addWidget(before, 1, 0);
    pictures->addWidget(after, 1, 1);
    pictures->addWidget(modelBefore, 2, 0);
    pictures->addWidget(modelAfter, 2, 1);
    layout->addLayout(pictures);
    detail = ui::hint({});
    detail->setObjectName("changesetDetail");
    detail->setWordWrap(true);
    detail->setTextFormat(Qt::PlainText);
    detail->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(detail);

    const auto button = [](const QString &text, const QString &name, const QString &tip) {
        auto b = new QPushButton(text);
        b->setObjectName(name);
        b->setToolTip(tip);
        b->setAutoDefault(false);
        return b;
    };
    acceptButton = button("Accept", "changesetAccept", "Keep the agent's version of this asset");
    rejectButton = button("Reject", "changesetReject", "Put this asset back as it was before the agent's edits");
    acceptAll = button("Accept All", "changesetAcceptAll", "Keep every asset the agent changed");
    rejectAll = button("Reject All", "changesetRejectAll", "Put every asset back as it was");
    applyButton = button("Apply Decisions", "changesetApply",
                         "Finish this review: the accepted assets become one undoable changeset");
    ui::setPrimary(applyButton);
    undoButton = button("Undo Changeset", "changesetUndo", "Roll back every asset of the last applied changeset");
    redoButton = button("Redo Changeset", "changesetRedo", "Apply the last undone changeset again");
    auto decide = new QHBoxLayout;
    decide->setSpacing(ui::SpaceM);
    decide->addWidget(acceptButton);
    decide->addWidget(rejectButton);
    decide->addStretch();
    decide->addWidget(acceptAll);
    decide->addWidget(rejectAll);
    layout->addLayout(decide);
    auto finish = new QHBoxLayout;
    finish->setSpacing(ui::SpaceM);
    finish->addWidget(undoButton);
    finish->addWidget(redoButton);
    finish->addStretch();
    finish->addWidget(applyButton);
    layout->addLayout(finish);

    connect(entries, &QListWidget::currentRowChanged, this, &ChangesetReviewPanel::showEntry);
    connect(entries, &QListWidget::itemActivated, this, [this] {
        if (const int index = selected(); index >= 0)
            emit openAsset(queue->current().entries[index].path);
    });
    connect(acceptButton, &QPushButton::clicked, this, [this] {
        QString error;
        report(queue->accept(selected(), &error), "Accepted", error);
    });
    connect(rejectButton, &QPushButton::clicked, this, [this] {
        QString error;
        report(queue->reject(selected(), &error), "Rejected and restored", error);
    });
    connect(acceptAll, &QPushButton::clicked, this, [this] {
        QStringList errors;
        queue->acceptAll(&errors);
        report(errors.isEmpty(), "Accepted every asset", errors.join(' '));
    });
    connect(rejectAll, &QPushButton::clicked, this, [this] {
        QStringList errors;
        queue->rejectAll(&errors);
        report(errors.isEmpty(), "Rejected and restored every asset", errors.join(' '));
    });
    connect(applyButton, &QPushButton::clicked, this, [this] {
        QString error;
        report(queue->apply(&error), "Changeset applied", error);
    });
    connect(undoButton, &QPushButton::clicked, this, [this] {
        QString error;
        report(queue->undo(&error), "Changeset undone", error);
    });
    connect(redoButton, &QPushButton::clicked, this, [this] {
        QString error;
        report(queue->redo(&error), "Changeset redone", error);
    });
    connect(queue, &mcp::ChangesetQueue::changed, this, &ChangesetReviewPanel::refresh);
    refresh();
}

int ChangesetReviewPanel::selected() const {
    const int row = entries->currentRow();
    return row >= 0 && row < queue->current().entries.size() ? row : -1;
}

void ChangesetReviewPanel::report(bool ok, const QString &done, const QString &error) {
    emit reported(ok ? "Agent Changes · " + done : "Agent Changes · " + error);
    refresh();
}

void ChangesetReviewPanel::refresh() {
    const auto &set = queue->current();
    const int keep = entries->currentRow();
    const QSignalBlocker block(entries);
    entries->clear();
    const auto &t = ui::current();
    for (const auto &entry : set.entries) {
        auto text = entry.path + "  ·  " +
                    (entry.proposal() ? QString("Permission requested") : mcp::statusText(entry.status));
        if (!entry.tools.isEmpty())
            text += "  ·  " + entry.tools.join(", ");
        auto item = new QListWidgetItem(text, entries);
        item->setForeground(entry.status == ChangeEntry::Status::Accepted   ? t.success
                            : entry.status == ChangeEntry::Status::Rejected ? t.danger
                            : entry.error.isEmpty()                          ? t.text
                                                                             : t.warning);
        item->setToolTip(entry.error.isEmpty() ? entry.summary : entry.error);
    }
    if (set.entries.isEmpty())
        summary->setText(queue->canUndo() ? "No agent changes to review. The last changeset can be undone."
                                          : "No agent changes to review.");
    else
        summary->setText(QString("%1 changeset%2 · %3 asset%4 · %5 pending · %6 accepted · %7 rejected")
                             .arg(set.agent.isEmpty() ? set.source : set.source + " · " + set.agent)
                             .arg(set.running ? " (agent still working)" : "")
                             .arg(set.entries.size())
                             .arg(set.entries.size() == 1 ? "" : "s")
                             .arg(set.count(ChangeEntry::Status::Pending))
                             .arg(set.count(ChangeEntry::Status::Accepted))
                             .arg(set.count(ChangeEntry::Status::Rejected)));
    entries->setCurrentRow(set.entries.isEmpty() ? -1 : qBound(0, keep, int(set.entries.size()) - 1));
    const bool any = !set.entries.isEmpty();
    acceptAll->setEnabled(any);
    rejectAll->setEnabled(any);
    applyButton->setEnabled(any && !set.count(ChangeEntry::Status::Pending));
    undoButton->setEnabled(queue->canUndo());
    redoButton->setEnabled(queue->canRedo());
    showEntry();
}

void ChangesetReviewPanel::showEntry() {
    const int index = selected();
    acceptButton->setEnabled(index >= 0);
    rejectButton->setEnabled(index >= 0);
    if (index < 0) {
        for (auto label : {before, after, modelBefore, modelAfter})
            display(label, {}, {});
        modelBefore->hide();
        modelAfter->hide();
        detail->clear();
        return;
    }
    const auto &entry = queue->current().entries[index];
    display(before, entry.beforeImage, entry.before.exists || !entry.before.draft.isNull() ? "No preview" : "Absent");
    display(after, entry.afterImage, entry.edits ? (entry.after.exists ? "No preview" : "Absent") : "Not edited yet");
    const bool model = !entry.modelBefore.isNull() || !entry.modelAfter.isNull();
    modelBefore->setVisible(model);
    modelAfter->setVisible(model);
    display(modelBefore, entry.modelBefore, "No model");
    display(modelAfter, entry.modelAfter, "No model");
    QStringList lines;
    if (!entry.summary.isEmpty())
        lines << entry.summary;
    if (entry.proposal())
        lines << "The agent waits for this decision: Accept allows the tool call once, Reject refuses it.";
    else if (entry.edits)
        lines << QString("%1 edit%2 by %3").arg(entry.edits).arg(entry.edits == 1 ? "" : "s").arg(entry.tools.join(", "));
    if (!entry.contiguous)
        lines << "Also changed outside the agent's edits: reject it in the editor instead.";
    if (!entry.error.isEmpty())
        lines << entry.error;
    detail->setText(lines.join('\n'));
    acceptButton->setText(entry.proposal() ? "Allow" : "Accept");
}

} // namespace nova
