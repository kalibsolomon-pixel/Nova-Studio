// SPDX-License-Identifier: GPL-3.0-or-later
#include "changeset_review.h"
#include "changeset.h"
#include "theme.h"
#include <QCheckBox>
#include <QPainter>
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
    const auto size = image.size().scaled(Shown, Shown, Qt::KeepAspectRatio);
    QPixmap preview(size);
    QPainter painter(&preview);
    painter.fillRect(preview.rect(), ui::checkerBrush(6));
    painter.setRenderHint(QPainter::SmoothPixmapTransform, image.width() > Shown || image.height() > Shown);
    painter.drawImage(preview.rect(), image);
    painter.end();
    label->setText({});
    label->setPixmap(preview);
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
    summary->setTextFormat(Qt::PlainText);
    summary->setWordWrap(true);
    layout->addWidget(summary);
    auto filters = new QHBoxLayout;
    pendingOnly = new QCheckBox("Pending only");
    pendingOnly->setObjectName("changesetPendingOnly");
    pendingOnly->setToolTip("Keep earlier decisions when accepting or rejecting the remaining assets.");
    filters->addWidget(pendingOnly);
    filters->addStretch();
    openButton = new QPushButton("Open asset");
    openButton->setObjectName("changesetOpen");
    openButton->setAutoDefault(false);
    filters->addWidget(openButton);
    layout->addLayout(filters);
    entries = new QListWidget;
    entries->setObjectName("changesetEntries");
    entries->setAccessibleName("Assets the agent changed");
    entries->setMinimumHeight(80);
    entries->setTextElideMode(Qt::ElideMiddle);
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
    undoButton = button("Undo group", "changesetUndo", "Roll back every asset of the last applied changeset");
    redoButton = button("Redo group", "changesetRedo", "Apply the last undone changeset again");
    auto decisions = new QHBoxLayout;
    decisions->setSpacing(ui::SpaceM);
    decisions->addWidget(acceptButton);
    decisions->addWidget(rejectButton);
    decisions->addWidget(acceptAll);
    decisions->addWidget(rejectAll);
    layout->addLayout(decisions);
    auto finish = new QHBoxLayout;
    finish->setSpacing(ui::SpaceM);
    finish->addWidget(undoButton);
    finish->addWidget(redoButton);
    finish->addStretch();
    finish->addWidget(applyButton);
    layout->addLayout(finish);

    connect(entries, &QListWidget::currentRowChanged, this, &ChangesetReviewPanel::showEntry);
    connect(pendingOnly, &QCheckBox::toggled, this, &ChangesetReviewPanel::refresh);
    auto open = [this] {
        if (const int index = selected(); index >= 0)
            emit openAsset(queue->current().entries[index].path);
    };
    connect(entries, &QListWidget::itemActivated, this, open);
    connect(openButton, &QPushButton::clicked, this, open);
    connect(acceptButton, &QPushButton::clicked, this, [this] { decide(true); });
    connect(rejectButton, &QPushButton::clicked, this, [this] { decide(false); });
    connect(acceptAll, &QPushButton::clicked, this, [this] {
        QStringList errors;
        queue->acceptAll(&errors, pendingOnly->isChecked());
        report(errors.isEmpty(), pendingOnly->isChecked() ? "Accepted pending changes" : "Accepted all changes", errors.join(' '));
    });
    connect(rejectAll, &QPushButton::clicked, this, [this] {
        QStringList errors;
        queue->rejectAll(&errors, pendingOnly->isChecked());
        report(errors.isEmpty(), pendingOnly->isChecked() ? "Rejected pending changes" : "Rejected all changes", errors.join(' '));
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

void ChangesetReviewPanel::selectAsset(const QString &path) {
    const auto select = [&] {
        for (int row = 0; row < entries->count(); ++row)
            if (entries->item(row)->data(Qt::UserRole + 1).toString() == path) {
                entries->setCurrentRow(row);
                entries->scrollToItem(entries->item(row));
                return true;
            }
        return false;
    };
    if (!select() && pendingOnly->isChecked()) {
        pendingOnly->setChecked(false);
        select();
    }
}

int ChangesetReviewPanel::selected() const {
    const int row = entries->currentItem() ? entries->currentItem()->data(Qt::UserRole).toInt() : -1;
    return row >= 0 && row < queue->current().entries.size() ? row : -1;
}

void ChangesetReviewPanel::decide(bool keep) {
    const int index = selected();
    if (index < 0)
        return;
    const auto &entry = queue->current().entries.at(index);
    if (!keep && entry.newDocument() && !entry.proposal()) {
        emit queue->closeDraft(entry.path, entry.after.draft);
        return;
    }
    QString error;
    const bool ok = keep ? queue->accept(index, &error) : queue->reject(index, &error);
    report(ok, keep ? "Accepted" : "Rejected", error);
    if (!ok)
        return;
    const auto &all = queue->current().entries;
    const int rows = entries->count();
    int first = -1;
    for (int i = 0; i < rows; ++i) {
        const int next = entries->item(i)->data(Qt::UserRole).toInt();
        if (all.at(next).status != ChangeEntry::Status::Pending)
            continue;
        if (first < 0)
            first = i;
        if (next > index) {
            first = i;
            break;
        }
    }
    if (first >= 0)
        entries->setCurrentRow(first);
}

void ChangesetReviewPanel::report(bool ok, const QString &done, const QString &error) {
    emit reported(ok ? "Agent Changes · " + done : "Agent Changes · " + error);
    refresh();
}

void ChangesetReviewPanel::refresh() {
    const auto &set = queue->current();
    const auto keep = entries->currentItem() ? entries->currentItem()->data(Qt::UserRole + 1).toString() : QString{};
    const int prior = entries->currentRow();
    const bool filtered = pendingOnly->isChecked();
    int active = -1;
    bool proposal = false;
    bool newDocuments = false;
    const QSignalBlocker block(entries);
    entries->clear();
    const auto &t = ui::current();
    for (int i = 0; i < set.entries.size(); ++i) {
        const auto &entry = set.entries.at(i);
        if (filtered && entry.status != ChangeEntry::Status::Pending)
            continue;
        if (entry.path == keep)
            active = entries->count();
        proposal |= entry.proposal();
        newDocuments |= entry.newDocument();
        const auto status = entry.proposal() ? QString("Permission requested") : mcp::statusText(entry.status);
        const auto text = status + "  ·  " + entry.path;
        auto item = new QListWidgetItem(text, entries);
        item->setData(Qt::UserRole, i);
        item->setData(Qt::UserRole + 1, entry.path);
        item->setForeground(entry.status == ChangeEntry::Status::Accepted   ? t.success
                            : entry.status == ChangeEntry::Status::Rejected ? t.danger
                            : entry.error.isEmpty()                          ? t.text
                                                                             : t.warning);
        item->setToolTip((entry.path + '\n' + (entry.error.isEmpty() ? entry.summary : entry.error)).trimmed());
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
    if (active < 0 && entries->count())
        active = qBound(0, prior, entries->count() - 1);
    entries->setCurrentRow(active);
    const bool any = !set.entries.isEmpty();
    pendingOnly->setEnabled(any);
    acceptAll->setText(filtered ? "Accept pending" : "Accept All");
    rejectAll->setText(filtered ? "Reject pending" : "Reject All");
    acceptAll->setEnabled(entries->count() && !proposal);
    rejectAll->setEnabled(entries->count() && !proposal && !newDocuments);
    acceptAll->setToolTip(proposal ? "Decide permission requests individually first." : filtered ?
        "Accept the pending changes and keep earlier decisions." : "Accept every change, including earlier rejections.");
    rejectAll->setToolTip(proposal ? "Decide permission requests individually first." : newDocuments ?
        "Review new documents separately. Close unsaved drafts to discard them." : filtered ?
        "Reject the pending changes and keep earlier decisions." : "Reject every change, including earlier acceptances.");
    applyButton->setEnabled(any && !set.count(ChangeEntry::Status::Pending));
    undoButton->setEnabled(queue->canUndo());
    redoButton->setEnabled(queue->canRedo());
    showEntry();
}

void ChangesetReviewPanel::showEntry() {
    const int index = selected();
    openButton->setEnabled(index >= 0);
    acceptButton->setEnabled(index >= 0);
    rejectButton->setEnabled(index >= 0);
    if (index < 0) {
        for (auto label : {before, after, modelBefore, modelAfter})
            display(label, {}, {});
        modelBefore->hide();
        modelAfter->hide();
        acceptButton->setText("Accept");
        rejectButton->setText("Reject");
        detail->setText(queue->current().entries.isEmpty() ? QString{} :
            QString("All changes reviewed. Apply decisions or turn off Pending only to revisit them."));
        return;
    }
    const auto &entry = queue->current().entries[index];
    const bool created = entry.newDocument() && !entry.proposal();
    const bool saved = entry.after.exists || entry.savedSinceCreation;
    rejectButton->setEnabled(!created || (!saved && entry.path.endsWith(".png")));
    rejectButton->setText(created && !saved && entry.path.endsWith(".png") ? "Close draft…" : "Reject");
    rejectButton->setToolTip(created ? "New documents are managed in the editor. Close a draft to discard it." :
        "Put this asset back as it was before the agent's edits");
    display(before, entry.beforeImage, entry.before.exists || !entry.before.draft.isNull() ? "No preview" : "Absent");
    display(after, entry.afterImage, entry.edits ? (entry.after.exists ? "No preview" : "Absent") : "Not edited yet");
    const bool model = !entry.modelBefore.isNull() || !entry.modelAfter.isNull();
    modelBefore->setVisible(model);
    modelAfter->setVisible(model);
    display(modelBefore, entry.modelBefore, "No model");
    display(modelAfter, entry.modelAfter, "No model");
    QStringList lines{entry.path};
    if (created)
        lines << (saved ? "New file saved in the pack. Undo group leaves new files in place." :
            "New draft. Close it and choose Discard to remove it. Undo group leaves new drafts open.");
    if (!entry.summary.isEmpty())
        lines << (entry.edits > 1 ? QString("%1 edits · Latest change · ").arg(entry.edits) : QString{}) + entry.summary;
    if (entry.proposal())
        lines << "Allow runs this tool call once. Reject refuses it.";
    detail->setToolTip(entry.tools.join(", "));
    if (!entry.contiguous)
        lines << "This asset also has other edits. Review it in the editor.";
    if (!entry.error.isEmpty())
        lines << entry.error;
    detail->setText(lines.join('\n'));
    acceptButton->setText(entry.proposal() ? "Allow" : "Accept");
}

} // namespace nova
