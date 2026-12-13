// SPDX-License-Identifier: GPL-3.0-or-later
#include "resourcetools.h"
#include "theme.h"
#include <QJsonDocument>
#include <QtConcurrent>
#include <QtWidgets>
namespace nova {
namespace {
constexpr int SeverityRole = Qt::UserRole + 1;
constexpr int MinecraftAssetRole = Qt::UserRole + 2;
constexpr int SourceColumn = 5;
constexpr int AllIssues = -1, SafeFixes = -2, MinecraftIssues = -3;
QString reportSummary(const mc::ValidationReport &report) {
    QStringList parts;
    parts << (report.files == 1 ? QString("1 file checked") : QString("%1 files checked").arg(report.files));
    QMap<mc::Severity, int> counts;
    for (const auto &finding : report.diagnostics)
        ++counts[finding.severity];
    const auto add = [&](mc::Severity severity, const QString &singular, const QString &plural) {
        const int n = counts.value(severity);
        if (n)
            parts << QString::number(n) + ' ' + (n == 1 ? singular : plural);
    };
    add(mc::Severity::Error, "error", "errors");
    add(mc::Severity::Warning, "warning", "warnings");
    add(mc::Severity::Information, "note", "notes");
    add(mc::Severity::Unsupported, "unsupported", "unsupported");
    if (report.canceled)
        parts << "Canceled";
    if (report.truncated)
        parts << "Partial results";
    return parts.join(" · ");
}
// Severity reads by colour, a matching dot and its word, never colour alone. Tones come
// from the active theme, so a theme switch re-tones existing rows.
void toneSeverity(QTreeWidgetItem *item) {
    const auto &t = ui::current();
    const auto severity = mc::Severity(item->data(0, SeverityRole).toInt());
    const QColor tone = severity == mc::Severity::Error         ? t.danger
                        : severity == mc::Severity::Warning     ? t.warning
                        : severity == mc::Severity::Information ? t.info
                                                                : t.muted;
    QPixmap pm(QSize(10, 10) * 2);
    pm.setDevicePixelRatio(2);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    // Unsupported is not a fault: a hollow ring, so severity also reads by shape.
    if (severity == mc::Severity::Unsupported) {
        p.setPen(QPen(tone, 1.5));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(QRectF(1.75, 1.75, 6.5, 6.5));
    } else {
        p.setPen(Qt::NoPen);
        p.setBrush(tone);
        p.drawEllipse(QRectF(1, 1, 8, 8));
    }
    item->setForeground(0, tone);
    item->setIcon(0, QIcon(pm));
}
} // namespace
ResourceTools::ResourceTools(QWidget *p) : QWidget(p) {
    setObjectName("resourceTools");
    auto v = new QVBoxLayout(this);
    v->setContentsMargins(ui::SpaceL, ui::SpaceL, ui::SpaceL, ui::SpaceL);
    v->setSpacing(ui::SpaceM);
    auto row = new QHBoxLayout;
    row->setSpacing(ui::SpaceS);
    v->addLayout(row);
    scope = new QComboBox;
    scope->setObjectName("validationScope");
    scope->setAccessibleName("Validation scope");
    scope->addItems({"Current asset", "Current folder", "Namespace", "Entire pack"});
    scope->setCurrentIndex(3);
    row->addWidget(scope);
    run = new QPushButton("Validate");
    run->setObjectName("runValidation");
    ui::setPrimary(run);
    row->addWidget(run);
    cancelButton = new QPushButton("Cancel");
    cancelButton->hide();
    row->addWidget(cancelButton);
    row->addSpacing(ui::SpaceL);
    filter = new QLineEdit;
    filter->setObjectName("problemFilter");
    filter->setAccessibleName("Filter problems");
    filter->setPlaceholderText("Filter by file, message or source");
    filter->addAction(ui::lineIcon("search"), QLineEdit::LeadingPosition)->setProperty("novaIcon", "search");
    filter->setClearButtonEnabled(true);
    row->addWidget(filter, 1);
    issueType = new QComboBox;
    issueType->setObjectName("problemType");
    issueType->setAccessibleName("Show problems");
    issueType->addItem("All issues", AllIssues);
    issueType->addItem("Errors", int(mc::Severity::Error));
    issueType->addItem("Warnings", int(mc::Severity::Warning));
    issueType->addItem("Information", int(mc::Severity::Information));
    issueType->addItem("Unsupported", int(mc::Severity::Unsupported));
    issueType->addItem("Safe fixes", SafeFixes);
    issueType->addItem("Minecraft", MinecraftIssues);
    row->addWidget(issueType);
    matchCount = ui::hint({});
    matchCount->setObjectName("problemCount");
    matchCount->hide();
    row->addWidget(matchCount);
    status = new QLabel("Validate resources to check for missing files and invalid references.");
    status->setObjectName("validationStatus");
    status->setTextFormat(Qt::PlainText);
    status->setProperty("role", "hint");
    status->setWordWrap(true);
    v->addWidget(status);
    progress = new QProgressBar;
    progress->setObjectName("validationProgress");
    progress->hide();
    v->addWidget(progress);
    problems = new QTreeWidget;
    problems->setObjectName("problemsList");
    problems->setColumnCount(6);
    problems->setHeaderLabels(
        {"Severity", "File", "Field / line", "Explanation", "Suggested action", "Source"});
    problems->setRootIsDecorated(false);
    problems->setTextElideMode(Qt::ElideMiddle);
    ui::afterEvents(problems, {QEvent::PaletteChange}, [this] {
        for (int i = 0; i < problems->topLevelItemCount(); ++i)
            toneSeverity(problems->topLevelItem(i));
    });
    problems->setUniformRowHeights(true);
    problems->setAlternatingRowColors(false);
    problems->hideColumn(2);
    problems->hideColumn(4);
    problems->setAccessibleName("Problems");
    problems->header()->setStretchLastSection(false);
    problems->setColumnWidth(0, problems->fontMetrics().horizontalAdvance("Unsupported") + 48);
    problems->setColumnWidth(1, problems->fontMetrics().horizontalAdvance("assets/minecraft/textures/block/stone_bricks.png") + ui::SpaceXL);
    problems->header()->setSectionResizeMode(3, QHeaderView::Stretch);
    problems->header()->setSectionResizeMode(SourceColumn, QHeaderView::ResizeToContents);
    // Enough height for a few findings before the dock gives the canvas its room.
    problems->setMinimumHeight(problems->header()->sizeHint().height() + 4 * ui::RowHeight + 2);
    empty = ui::emptyState("Press F8 to validate resources.");
    empty->setObjectName("problemsEmpty");
    empty->setAttribute(Qt::WA_TransparentForMouseEvents);
    auto emptyLayout = new QVBoxLayout(problems->viewport());
    emptyLayout->setAlignment(Qt::AlignVCenter);
    emptyLayout->addWidget(empty);
    clearFilters = new QPushButton("Clear filters");
    clearFilters->setObjectName("clearProblemFilters");
    clearFilters->setProperty("role", "link");
    clearFilters->hide();
    emptyLayout->addWidget(clearFilters, 0, Qt::AlignHCenter);
    connect(clearFilters, &QPushButton::clicked, this, [this] {
        const QSignalBlocker textBlock(filter), typeBlock(issueType);
        filter->clear();
        issueType->setCurrentIndex(0);
        filterIssues();
        filter->setFocus();
    });
    v->addWidget(problems, 1);
    detail = new QLabel;
    detail->setObjectName("problemDetail");
    detail->hide(); // appears with the first selected finding
    detail->setWordWrap(true);
    detail->setTextFormat(Qt::PlainText);
    detail->setTextInteractionFlags(Qt::TextSelectableByMouse);
    v->addWidget(detail);
    auto actions = new QHBoxLayout;
    actions->setSpacing(ui::SpaceS);
    v->addLayout(actions);
    open = new QPushButton("Open related asset");
    open->setObjectName("openProblemAsset");
    open->setEnabled(false);
    actions->addWidget(open);
    repair = new QPushButton("Preview repair…");
    repair->setObjectName("previewRepair");
    actions->addWidget(repair);
    repair->setEnabled(false);
    fixOne = new QPushButton("Fix");
    fixOne->setObjectName("fixProblem");
    fixOne->setToolTip("Apply this finding's autofix. The original is journaled and can be undone.");
    actions->addWidget(fixOne);
    fixAll = new QPushButton("Fix All Safe");
    fixAll->setObjectName("fixAllSafe");
    fixAll->setToolTip("Apply safe fixes in the filtered list. Hidden issues are left alone.");
    actions->addWidget(fixAll);
    undoFix = new QPushButton("Undo last fix");
    undoFix->setObjectName("undoLastFix");
    actions->addWidget(undoFix);
    fixOne->setEnabled(false);
    fixAll->setEnabled(false);
    undoFix->setEnabled(false);
    actions->addStretch();
    exportButton = new QPushButton("Export report");
    exportButton->setObjectName("exportValidationReport");
    exportButton->setEnabled(false);
    exportButton->setToolTip("Export the entire validation report, including filtered issues.");
    auto formats = new QMenu(exportButton);
    formats->addAction("Export text…", this, [this] { exportReport(false); });
    formats->addAction("Export JSON…", this, [this] { exportReport(true); });
    exportButton->setMenu(formats);
    actions->addWidget(exportButton);
    connect(filter, &QLineEdit::textChanged, this, [this] { filterIssues(); });
    connect(issueType, &QComboBox::currentIndexChanged, this, [this] { filterIssues(); });
    connect(filter, &QLineEdit::returnPressed, this, [this] {
        for (int row = 0; row < problems->topLevelItemCount(); ++row) {
            auto item = problems->topLevelItem(row);
            if (!item->isHidden()) {
                problems->setCurrentItem(item);
                problems->setFocus();
                break;
            }
        }
    });
    QObject::connect(run, &QPushButton::clicked, this, &ResourceTools::validate);
    QObject::connect(cancelButton, &QPushButton::clicked, this, [this] {
        if (cancel)
            cancel->store(true);
    });
    connect(problems, &QTreeWidget::currentItemChanged, this, &ResourceTools::select);
    QObject::connect(open, &QPushButton::clicked, this, [this] {
        auto i = problems->currentItem();
        if (!i || i->isHidden() || !navigate)
            return;
        if (i->data(0, MinecraftAssetRole).isValid()) {
            const auto assets = i->data(0, MinecraftAssetRole).toStringList();
            if (!assets.isEmpty())
                navigate(assets.first(), 0, i->text(3));
        } else if (context && context().root == reportRoot) {
            const auto diagnostic = report.diagnostics[i->data(0, Qt::UserRole).toInt()];
            navigate(diagnostic.file, diagnostic.line, diagnostic.message);
        }
    });
    QObject::connect(problems, &QTreeWidget::itemActivated, this, [this] { open->click(); });
    QObject::connect(repair, &QPushButton::clicked, this, &ResourceTools::fix);
    QObject::connect(fixOne, &QPushButton::clicked, this, &ResourceTools::fixSelected);
    QObject::connect(fixAll, &QPushButton::clicked, this, &ResourceTools::fixAllSafe);
    QObject::connect(undoFix, &QPushButton::clicked, this, &ResourceTools::undoLastFix);
}
ResourceTools::~ResourceTools() {
    if (cancel)
        cancel->store(true);
    if (watcher)
        watcher->future().waitForFinished();
}
void ResourceTools::projectChanged() {
    if (cancel)
        cancel->store(true);
    ++population;
    problems->clear();
    reportRoot.clear();
    report = {};
    engine = {};
    minecraftWarnings.clear();
    filter->clear();
    issueType->setCurrentIndex(0);
    filterIssues();
    select();
    undoFix->setEnabled(false);
    exportButton->setEnabled(false);
    status->setToolTip({});
    status->setText("Validate resources to see issues in the current pack.");
}
void ResourceTools::validate() {
    if (watcher || !context)
        return;
    const auto c = context();
    if (!c.library || c.root.isEmpty()) {
        status->setText("Open a resource pack first.");
        return;
    }
    QStringList selected;
    if (scope->currentIndex() == 0) {
        if (c.asset.isEmpty()) {
            status->setText("Select a resource asset first.");
            return;
        }
        selected << c.asset;
    }
    if (scope->currentIndex() == 1 && !c.folder.isEmpty())
        selected << c.folder;
    if (scope->currentIndex() == 2) {
        auto p = c.asset.split('/');
        if (p.size() < 3 || p[0] != "assets") {
            status->setText("Select an asset in the desired namespace first.");
            return;
        }
        selected << "assets/" + p[1];
    }
    cancel = std::make_shared<std::atomic_bool>(false);
    ++population;
    run->setEnabled(false);
    run->hide();
    cancelButton->show();
    scope->setEnabled(false);
    repair->setEnabled(false);
    fixOne->setEnabled(false);
    fixAll->setEnabled(false);
    undoFix->setEnabled(false);
    exportButton->setEnabled(false);
    status->setToolTip({});
    status->setText("Validating resources…");
    clearFilters->hide();
    if (!visibleIssues)
        empty->setText("Validating resources…");
    watcher = new QFutureWatcher<QPair<mc::ValidationEngine, mc::ValidationReport>>(this);
    auto active = watcher;
    auto cancellation = cancel;
    auto previous = engine;
    const auto library = *c.library;
    auto completed = std::make_shared<std::atomic_int>(0),
         total = std::make_shared<std::atomic_int>(0);
    auto progressTimer = new QTimer(this);
    progress->setRange(0, 0);
    progress->show();
    QObject::connect(progressTimer, &QTimer::timeout, this, [this, completed, total] {
        progress->setRange(0, total->load());
        progress->setValue(completed->load());
    });
    progressTimer->start(100);
    QObject::connect(active, &QFutureWatcherBase::finished, this, [this, active, c, progressTimer, generation = population] {
        progressTimer->stop();
        progressTimer->deleteLater();
        progress->hide();
        auto result = active->result();
        watcher = nullptr;
        active->deleteLater();
        run->setEnabled(true);
        run->show();
        cancelButton->hide();
        scope->setEnabled(true);
        if (generation != population) {
            filterIssues();
            return;
        }
        if (!context || context().root != c.root) {
            projectChanged();
            return;
        }
        problems->clear();
        engine = std::move(result.first);
        report = std::move(result.second);
        reportRoot = c.root;
        ++population;
        populateMinecraft();
        populate();
        exportButton->setEnabled(true);
        refreshUndo();
        status->setText(reportSummary(report));
        status->setToolTip(QString("Validation took %1 ms · %2 cached").arg(report.milliseconds).arg(report.reused));
    });
    active->setFuture(QtConcurrent::run([previous = std::move(previous), c, library, selected,
                                         cancellation, completed, total]() mutable {
        auto r = previous.run(
            c.root, c.index, library, selected, {}, cancellation,
            [completed, total](int done, int count) {
                completed->store(done);
                total->store(count);
            },
            c.documents);
        return qMakePair(std::move(previous), std::move(r));
    }));
}
void ResourceTools::setMinecraftWarnings(const QList<testing::ResourceWarning> &warnings) {
    if (minecraftWarnings == warnings)
        return;
    minecraftWarnings = warnings;
    if (auto item = problems->currentItem(); item && item->data(0, MinecraftAssetRole).isValid())
        problems->setCurrentItem(nullptr);
    for (int row = problems->topLevelItemCount() - 1; row >= 0; --row)
        if (problems->topLevelItem(row)->data(0, MinecraftAssetRole).isValid())
            delete problems->takeTopLevelItem(row);
    populateMinecraft();
    filterIssues();
}

void ResourceTools::populateMinecraft() {
    int row = 0;
    for (const auto &warning : minecraftWarnings) {
        const auto severity = warning.isError() ? mc::Severity::Error : mc::Severity::Warning;
        const auto file = warning.assets.isEmpty() ? QString("Not from this pack")
                                                   : warning.assets.first();
        auto item = new QTreeWidgetItem(
            {mc::severityName(severity), file, {}, warning.text, {}, "Minecraft"});
        item->setData(0, MinecraftAssetRole, warning.assets);
        item->setData(0, SeverityRole, int(severity));
        item->setToolTip(1, warning.assets.join('\n'));
        item->setToolTip(3, warning.text);
        toneSeverity(item);
        problems->insertTopLevelItem(row++, item);
    }
}

void ResourceTools::populate(int offset) {
    const int end = std::min(offset + 128, int(report.diagnostics.size()));
    for (int i = offset; i < end; ++i) {
        const auto &d = report.diagnostics[i];
        auto item =
            new QTreeWidgetItem({mc::severityName(d.severity), d.file,
                                 d.field + (d.line ? " line " + QString::number(d.line) : ""),
                                 d.message, d.suggestion, "Validation"});
        item->setData(0, Qt::UserRole, i);
        item->setData(0, SeverityRole, int(d.severity));
        toneSeverity(item);
        item->setToolTip(1, d.file);
        item->setToolTip(3, d.message);
        item->setToolTip(4, d.suggestion);
        problems->addTopLevelItem(item);
    }
    filterIssues(offset == 0 ? 0 : offset + int(minecraftWarnings.size()));
    if (end < report.diagnostics.size())
        QTimer::singleShot(0, this, [this, end, generation = population] {
            if (generation == population)
                populate(end);
        });
}

void ResourceTools::filterIssues(int first) {
    if (!first) {
        visibleIssues = 0;
        visibleSafeFixes.clear();
    }
    const int type = issueType->currentData().toInt();
    const auto terms = filter->text().simplified().split(' ', Qt::SkipEmptyParts);
    const int count = problems->topLevelItemCount();
    for (int row = first; row < count; ++row) {
        auto item = problems->topLevelItem(row);
        const bool minecraft = item->data(0, MinecraftAssetRole).isValid();
        const int index = item->data(0, Qt::UserRole).toInt();
        const auto *d = minecraft ? nullptr : &report.diagnostics.at(index);
        const bool safe = d && d->fix.valid() && d->fix.safe && !d->replacement.isEmpty();
        bool show = type == AllIssues || type == item->data(0, SeverityRole).toInt() ||
                    (type == SafeFixes && safe) || (type == MinecraftIssues && minecraft);
        if (show && !terms.isEmpty()) {
            QStringList fields;
            for (int col = 0; col <= SourceColumn; ++col)
                fields << item->text(col);
            if (d)
                fields << d->code << d->affected;
            else
                fields << item->data(0, MinecraftAssetRole).toStringList();
            const auto text = fields.join(' ');
            for (const auto &term : terms)
                if (!text.contains(term, Qt::CaseInsensitive)) {
                    show = false;
                    break;
                }
        }
        if (!show && problems->currentItem() == item)
            problems->setCurrentItem(nullptr);
        item->setHidden(!show);
        if (show) {
            ++visibleIssues;
            if (safe)
                visibleSafeFixes.append(index);
        }
    }
    const bool filtered = type != AllIssues || !terms.isEmpty();
    matchCount->setText(filtered ? QString("%1 of %2").arg(visibleIssues).arg(count) : QString());
    matchCount->setVisible(filtered);
    fixAll->setText(filtered ? QString("Apply Safe Fixes (%1)").arg(visibleSafeFixes.size()) : "Fix All Safe");
    const bool ready = count == report.diagnostics.size() + minecraftWarnings.size();
    fixAll->setEnabled(ready && !watcher && !visibleSafeFixes.isEmpty());
    empty->setVisible(visibleIssues == 0);
    clearFilters->setVisible(!visibleIssues && count && ready && filtered && !watcher);
    if (!visibleIssues)
        empty->setText(watcher || !ready ? "Loading issues…"
                       : count ? "No issues match these filters."
                       : reportRoot.isEmpty() ? "Press F8 to validate resources."
                       : report.canceled || report.truncated ? "No issues in the files checked so far."
                                                             : "No issues found in the selected scope.");
}
void ResourceTools::select() {
    auto i = problems->currentItem();
    open->setEnabled(false);
    repair->setEnabled(false);
    fixOne->setEnabled(false);
    if (!i || i->isHidden()) {
        detail->hide();
        return;
    }
    if (i->data(0, MinecraftAssetRole).isValid()) {
        const auto assets = i->data(0, MinecraftAssetRole).toStringList();
        open->setEnabled(!assets.isEmpty());
        detail->setText(i->text(3) + "\n" +
                        (assets.isEmpty() ? i->text(1) : assets.join("\n")));
        detail->show();
        return;
    }
    open->setEnabled(true);
    const auto &d = report.diagnostics[i->data(0, Qt::UserRole).toInt()];
    detail->setText(d.file + " " + d.field + (d.line ? " · line " + QString::number(d.line) : "") +
                    "\n" + d.message + "\n" + d.suggestion +
                    (d.affected.isEmpty() ? "" : "\nAffected: " + d.affected.join(", ")));
    detail->show();
    repair->setEnabled(!watcher && !d.replacement.isEmpty());
    fixOne->setEnabled(!watcher && d.fix.valid() && !d.replacement.isEmpty());
    if (d.fix.valid())
        detail->setText(detail->text() + "\nAutofix: " + d.fix.description + (d.fix.safe ? " (safe)" : " (review first)"));
}
void ResourceTools::refreshUndo() {
    undoFix->setEnabled(!watcher && !reportRoot.isEmpty() && !mc::latestFixJournal(reportRoot).isEmpty());
}
void ResourceTools::revalidateAfterEdit() {
    engine = {};
    // Wait for the index to pick up the change. A new validation or project switch
    // supersedes this request, even when the same folder is reopened.
    QTimer::singleShot(400, this, [this, generation = population, root = reportRoot] {
        if (generation == population && !watcher && context && context().root == root)
            validate();
    });
}
bool ResourceTools::reportCurrent(quint64 generation) const {
    // Modal reviews run an event loop. A delayed validation or pack change can
    // replace both the diagnostics and their row numbers during confirmation.
    return generation == population && !watcher && !reportRoot.isEmpty() && context && context().root == reportRoot;
}
void ResourceTools::applyAutofixes(quint64 generation, const QVector<int> &findings, const QString &what) {
    if (findings.isEmpty() || !reportCurrent(generation))
        return;
    QVector<mc::Diagnostic> chosen;
    for (const auto index : findings)
        chosen.append(report.diagnostics[index]);
    const auto batch = mc::applyFixes(reportRoot, chosen);
    if (!batch.complete) {
        status->setText("Nothing was changed: " + (batch.error.isEmpty() ? QString("the fixes no longer apply; validate again") : batch.error));
        return;
    }
    const int applied = batch.count("applied"), failed = batch.count("failed");
    const auto count = applied == 1 ? QString("1 fix applied") : QString("%1 fixes applied").arg(applied);
    status->setText(QString("%1 · %2%3 · Undo last fix restores the originals")
                        .arg(what, count, failed ? QString(" · %1 not applicable").arg(failed) : QString()));
    if (applied) {
        if (changed)
            changed(batch.files);
        revalidateAfterEdit();
    }
    refreshUndo();
}
void ResourceTools::fixSelected() {
    auto i = problems->currentItem();
    if (!i || i->data(0, MinecraftAssetRole).isValid())
        return;
    const int index = i->data(0, Qt::UserRole).toInt();
    const auto generation = population;
    const auto d = report.diagnostics[index];
    if (!d.fix.valid() || d.replacement.isEmpty())
        return;
    if (!d.fix.safe &&
        QMessageBox::question(this, "Review this fix", d.fix.description + "\n\n" + d.file +
                              "\nThis fix can change how the pack behaves. Apply it? It can be undone.",
                              QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
        return;
    applyAutofixes(generation, {index}, d.fix.description);
}
void ResourceTools::fixAllSafe() {
    const auto generation = population;
    const auto findings = visibleSafeFixes;
    if (findings.isEmpty())
        return;
    const auto question = findings.size() == 1 ? QString("Apply this safe fix?")
                                               : QString("Apply %1 safe fixes in this list?").arg(findings.size());
    if (QMessageBox::question(this, fixAll->text(), question + " Undo last fix restores the originals.",
                              QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Yes) != QMessageBox::Yes)
        return;
    applyAutofixes(generation, findings, fixAll->text());
}
void ResourceTools::undoLastFix() {
    const auto generation = population;
    if (!reportCurrent(generation))
        return;
    const auto journal = mc::latestFixJournal(reportRoot);
    if (journal.isEmpty())
        return;
    if (QMessageBox::question(this, "Undo last fix",
                              "Restore the files changed by the last fix? Files edited since then are left alone and "
                              "the undo stops.",
                              QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
        return;
    if (!reportCurrent(generation))
        return;
    QString error;
    QStringList files;
    if (!mc::undoFixes(reportRoot, journal, &error, &files)) {
        status->setText("Undo stopped: " + error);
        return;
    }
    status->setText("Last fix undone");
    if (changed)
        changed(files);
    revalidateAfterEdit();
    refreshUndo();
}
void ResourceTools::fix() {
    auto i = problems->currentItem();
    const auto generation = population;
    if (!i || i->data(0, MinecraftAssetRole).isValid() || !reportCurrent(generation))
        return;
    auto d = report.diagnostics[i->data(0, Qt::UserRole).toInt()];
    if (d.replacement.isEmpty())
        return;
    QDialog dialog(this);
    dialog.setObjectName("repairPreview");
    dialog.setWindowTitle("Review deterministic repair");
    auto v = new QVBoxLayout(&dialog);
    auto info = new QLabel(
        d.file + "\n" + d.suggestion +
        "\nThe original JSON is backed up in .nova/repairs. Stale revisions are rejected.");
    info->setWordWrap(true);
    v->addWidget(info);
    auto text = new QPlainTextEdit;
    text->setReadOnly(true);
    text->setPlainText(QString::fromUtf8(QJsonDocument(d.replacement).toJson()));
    v->addWidget(text);
    auto buttons = new QDialogButtonBox(QDialogButtonBox::Apply | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Apply)->setObjectName("applyRepair");
    v->addWidget(buttons);
    QObject::connect(buttons->button(QDialogButtonBox::Apply), &QPushButton::clicked, &dialog,
                     &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    dialog.resize(700, 530);
    if (dialog.exec() != QDialog::Accepted || !reportCurrent(generation))
        return;
    auto result = mc::applyRepair(reportRoot, d);
    status->setText(result.applied ? "Repair saved · backup: " + result.backup : result.error);
    if (result.applied) {
        repair->setEnabled(false);
        if (changed)
            changed({d.file});
        revalidateAfterEdit();
    }
}
void ResourceTools::exportReport(bool json) {
    if (reportRoot.isEmpty())
        return;
    const auto path =
        QFileDialog::getSaveFileName(this, "Export validation report",
                                     reportRoot + "/validation-report." + (json ? "json" : "txt"),
                                     json ? "JSON (*.json)" : "Text (*.txt)");
    if (path.isEmpty())
        return;
    auto rev = Revision::read(path);
    auto snapshot = report;
    auto watcher = new QFutureWatcher<QString>(this);
    QObject::connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, generation = population] {
        if (generation == population)
            status->setText(watcher->result().isEmpty() ? "Validation report exported"
                                                        : watcher->result());
        watcher->deleteLater();
    });
    watcher->setFuture(QtConcurrent::run([path, rev, snapshot, json] {
        QString e;
        atomicWrite(path, json ? QJsonDocument(snapshot.json()).toJson() : snapshot.text().toUtf8(),
                    rev, &e);
        return e;
    }));
}
} // namespace nova
