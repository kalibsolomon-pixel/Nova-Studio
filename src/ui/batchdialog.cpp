// SPDX-License-Identifier: GPL-3.0-or-later
#include "batchdialog.h"
#include "theme.h"
#include "core.h"
#include "index.h"
#include "opdialog.h"
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QFileDialog>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QGridLayout>
#include <QFrame>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollArea>
#include <QSet>
#include <QSplitter>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QtConcurrent>

namespace nova {
namespace {
QPixmap thumb(const QImage &image, int box = 64) {
    QPixmap pm(box, box);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    for (int y = 0; y < box; y += 8)
        for (int x = 0; x < box; x += 8)
            p.fillRect(x, y, 8, 8, ((x + y) / 8) % 2 ? QColor(70, 70, 70) : QColor(100, 100, 100));
    if (!image.isNull()) {
        const QSize s = image.size().scaled(box, box, Qt::KeepAspectRatio);
        p.setRenderHint(QPainter::SmoothPixmapTransform, false);
        p.drawImage(QRect(QPoint((box - s.width()) / 2, (box - s.height()) / 2), s), image);
    }
    return pm;
}
} // namespace

BatchDialog::BatchDialog(BatchContext c, QWidget *parent) : QDialog(parent), context(std::move(c)) {
    setObjectName("batchDialog");
    setWindowTitle("Batch Processor");
    pipeline.name = "Untitled pipeline";
    auto root = new QVBoxLayout(this);
    root->setContentsMargins(ui::Space2XL, ui::Space2XL, ui::Space2XL, ui::SpaceXL);
    root->setSpacing(ui::SpaceL);
    // A titled header states what the dialog does before its three steps.
    auto title = new QLabel("Batch processing");
    title->setFont(ui::font(ui::Type::Heading));
    root->addWidget(title);
    auto subtitle = ui::hint("Choose textures and operations. Preview the effect, then choose Dry run to check every file.");
    subtitle->setWordWrap(true);
    root->addWidget(subtitle);
    root->addSpacing(ui::SpaceS);
    auto split = new QSplitter;
    split->setChildrenCollapsible(false);
    split->setHandleWidth(ui::SpaceXL);
    split->setProperty("role", "gutter");
    root->addWidget(split, 1);
    // ---------------------------------------------------------------- targets
    const auto section = [](const QString &text) {
        auto panel = new QFrame;
        auto layout = new QVBoxLayout(panel);
        layout->setContentsMargins(ui::PanelPadding, ui::PanelPadding, ui::PanelPadding, ui::PanelPadding);
        layout->setSpacing(ui::SpaceL);
        auto heading = new QLabel(text);
        heading->setFont(ui::font(ui::Type::Strong));
        layout->addWidget(heading);
        return std::pair{panel, layout};
    };
    auto [targetsBox, tv] = section("1 · Targets");
    scope = new QComboBox;
    scope->setObjectName("batchScope");
    scope->setAccessibleName("Target scope");
    scope->addItems(batch::scopeNames());
    if(!context.fixedScopeName.isEmpty()){scope->setItemText(int(batch::Scope::Pack),context.fixedScopeName);scope->setEnabled(false);}
    scopeValue = new QComboBox;
    scopeValue->setObjectName("batchScopeValue");
    scopeValue->setAccessibleName("Scope value");
    scopeValue->setEditable(true);
    scopeValue->setLineEdit(ui::pathField());
    count = new QLabel;
    count->setObjectName("batchTargetCount");
    targets = new QListWidget;
    targets->setObjectName("batchTargets");
    targets->setAccessibleName("Batch targets");
    targets->setUniformItemSizes(true);
    targets->setTextElideMode(Qt::ElideMiddle);
    targets->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    sourceMode = new QComboBox;
    sourceMode->setObjectName("batchSourceMode");
    sourceMode->setAccessibleName("Batch source");
    sourceMode->addItems(batch::sourceModeNames());
    sourceMode->setToolTip("Exported PNG: process saved Minecraft PNGs.\nNative: process the layers and "
                           "source frames of .nvdoc documents; never flattened.");
    tv->addWidget(sourceMode);
    tv->addWidget(scope);
    tv->addWidget(scopeValue);
    tv->addWidget(count);
    nativeBox = new QWidget;
    nativeBox->setObjectName("batchNativeScope");
    auto nf = new QFormLayout(nativeBox);
    nf->setContentsMargins(0, 0, 0, 0);
    layerScope = new QComboBox;
    layerScope->setObjectName("batchLayerScope");
    layerScope->setAccessibleName("Native layer scope");
    layerScope->addItems(batch::layerScopeNames());
    layerNames = new QLineEdit;
    layerNames->setObjectName("batchLayerNames");
    layerNames->setPlaceholderText("Layer names, comma separated");
    frameScope = new QComboBox;
    frameScope->setObjectName("batchFrameScope");
    frameScope->setAccessibleName("Native source frame scope");
    frameScope->addItems(batch::frameScopeNames());
    frameScope->setCurrentIndex(int(batch::FrameScope::All));
    frameList = new QLineEdit;
    frameList->setObjectName("batchFrameList");
    frameList->setPlaceholderText("Indices, e.g. 0, 2-4 (selected frames / playback entries)");
    transaction = new QLineEdit(QFileInfo(context.root).absolutePath() + "/" + QFileInfo(context.root).fileName() +
                                "-native-transactions");
    transaction->setObjectName("batchTransaction");
    transaction->setAccessibleName("Transaction folder");
    transaction->setToolTip("Outside the pack: journals and verified copies of every original document");
    auto recover = new QPushButton("Recover…");
    recover->setObjectName("batchRecover");
    recover->setToolTip("Inspect an interrupted or completed native batch journal and roll back or confirm it");
    nf->addRow("Layers", layerScope);
    nf->addRow("", layerNames);
    nf->addRow("Frames", frameScope);
    nf->addRow("", frameList);
    nf->addRow("Transactions", transaction);
    nf->addRow("", recover);
    tv->addWidget(nativeBox);
    nativeBox->hide();
    tv->addWidget(targets);
    tv->addStretch(1);
    // Only the controls a mode actually uses stay enabled: native mode writes the
    // .nvdoc in place (originals go to the transaction folder), so PNG folder/pattern
    // apply only to PNG export, and the PNG backup folder never applies.
    auto browse = new QPushButton;
    auto sync = [this, browse] {
        const int mode = sourceMode->currentIndex();
        const bool native = mode != int(batch::SourceMode::ExportedPng);
        const bool exporting = mode == int(batch::SourceMode::NativeWithExport) ||
                               layerScope->currentIndex() == int(batch::LayerScope::CompositeOnly);
        nativeBox->setVisible(native);
        inPlace->setEnabled(!native);
        // Each output option's fields are live only while that option is chosen.
        backup->setEnabled(!native && inPlace->isChecked());
        if (native)
            toDirectory->setChecked(true);
        toDirectory->setText(native ? "Separate folder for exported PNGs" : "Separate output folder");
        toDirectory->setEnabled(!native || exporting);
        for (QWidget *w : std::initializer_list<QWidget *>{directory, pattern, overwrite, browse})
            w->setEnabled((!native || exporting) && toDirectory->isChecked());
        layerNames->setEnabled(layerScope->currentIndex() == int(batch::LayerScope::Selected));
        frameList->setEnabled(frameScope->currentIndex() == int(batch::FrameScope::Selected) ||
                              frameScope->currentIndex() == int(batch::FrameScope::PlaybackEntries));
    };
    connect(sourceMode, &QComboBox::currentIndexChanged, this, [this, sync] {
        sync();
        resolve();
    });
    for (auto box : {layerScope, frameScope})
        connect(box, &QComboBox::currentIndexChanged, this, [this, sync] {
            sync();
            invalidate();
        });
    for (auto edit : {layerNames, frameList, transaction})
        connect(edit, &QLineEdit::textChanged, this, &BatchDialog::invalidate);
    connect(recover, &QPushButton::clicked, this, [this] {
        auto pending = batch::pendingNativeJournals(transaction->text().trimmed());
        auto path = pending.isEmpty() ? QFileDialog::getOpenFileName(this, "Native batch journal",
                                                                     transaction->text().trimmed(),
                                                                     "Journal (journal.json)")
                                      : pending.first();
        if (path.isEmpty())
            return;
        const auto inspection = recoverJournal(path, true, false);
        if (!inspection.ok) {
            status->setText(inspection.error);
            return;
        }
        QMessageBox box(this);
        box.setObjectName("batchRecoveryBox");
        box.setWindowTitle("Native batch recovery");
        box.setText(QString("%1\n%2 would be restored · %3 complete · %4 unchanged · %5 conflict(s)")
                        .arg(path)
                        .arg(inspection.restored)
                        .arg(inspection.completed)
                        .arg(inspection.unchanged)
                        .arg(inspection.conflicts));
        box.setDetailedText(inspection.messages.join('\n'));
        box.setInformativeText("Roll back restores verified original copies only where the document still "
                               "holds this batch's result. Changes made since are never overwritten.");
        auto rollback = box.addButton("Roll back", QMessageBox::DestructiveRole);
        auto confirm = box.addButton("Mark complete", QMessageBox::AcceptRole);
        box.addButton(QMessageBox::Cancel);
        box.exec();
        if (box.clickedButton() != rollback && box.clickedButton() != confirm)
            return;
        const auto result = recoverJournal(path, box.clickedButton() == rollback, true);
        status->setText(result.ok ? QString("Recovery: %1 restored · %2 complete · %3 unchanged · %4 conflict(s)")
                                        .arg(result.restored)
                                        .arg(result.completed)
                                        .arg(result.unchanged)
                                        .arg(result.conflicts)
                                  : result.error);
    });
    split->addWidget(targetsBox);
    // ---------------------------------------------------------------- pipeline
    auto [pipeBox, pv] = section("2 · Operation stack");
    auto presetRow = new QHBoxLayout;
    presetBox = new QComboBox;
    presetBox->setObjectName("batchPresets");
    auto presetMenu = new QToolButton;
    presetMenu->setText("Manage");
    presetMenu->setPopupMode(QToolButton::InstantPopup);
    auto pm = new QMenu(presetMenu);
    presetMenu->setMenu(pm);
    presetRow->addWidget(presetBox, 1);
    presetRow->addWidget(presetMenu);
    pv->addLayout(presetRow);
    steps = new QListWidget;
    steps->setObjectName("batchSteps");
    steps->setAccessibleName("Operation steps");
    steps->setToolTip("Steps run top to bottom; untick to disable a step");
    pv->addWidget(steps, 1);
    // Empty state: the first step is the next action, so it is offered right here.
    auto emptyState = new QWidget;
    emptyState->setObjectName("batchStepsEmptyState");
    auto emptyStack = new QVBoxLayout(emptyState);
    emptyStack->setSpacing(ui::SpaceXL);
    emptyStack->setContentsMargins(ui::Space3XL, ui::Space3XL, ui::Space3XL, ui::Space3XL);
    auto emptySteps = new QLabel("Add an operation or choose a saved pipeline above. Steps run from top to bottom.");
    emptySteps->setObjectName("batchStepsEmpty");
    emptySteps->setProperty("role", "hint");
    emptySteps->setWordWrap(true);
    emptySteps->setAlignment(Qt::AlignCenter);
    emptyStack->addWidget(emptySteps);
    auto addFirst = new QPushButton("Add operation…");
    addFirst->setObjectName("batchAddFirstStep");
    // Secondary: Run batch stays the dialog's single primary action.
    emptyStack->addWidget(addFirst, 0, Qt::AlignHCenter);
    emptyStack->addStretch();
    auto emptyLayout = new QVBoxLayout(steps->viewport());
    emptyLayout->addWidget(emptyState);
    auto stepBar = new QWidget;
    stepBar->setObjectName("batchStepBar");
    auto stepRow = new QHBoxLayout(stepBar);
    stepRow->setContentsMargins(0, 0, 0, 0);
    auto addButton = new QToolButton;
    addButton->setText("Add operation");
    addButton->setProperty("novaIcon", "add");
    addButton->setIcon(ui::lineIcon("add"));
    addButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    addButton->setObjectName("batchAddStep");
    addButton->setPopupMode(QToolButton::InstantPopup);
    auto addMenu = new QMenu(addButton);
    for (const auto &category : ops::categories()) {
        if (category == "Fill")
            continue;
        auto sub = addMenu->addMenu(category);
        for (const auto &info : ops::registry())
            if (info.category == category)
                sub->addAction(info.name, this, [this, id = info.id] {
                    auto params = ops::defaults(id);
                    if (id == "palette_map" && context.paletteText)
                        params["palette"] = context.paletteText();
                    pipeline.steps.push_back({id, params});
                    syncSteps(int(pipeline.steps.size()) - 1);
                    invalidate();
                });
    }
    addButton->setMenu(addMenu);
    connect(addFirst, &QPushButton::clicked, addFirst,
            [addFirst, addMenu] { addMenu->popup(addFirst->mapToGlobal(QPoint(0, addFirst->height()))); });
    auto dup = new QPushButton("Duplicate"), rem = new QPushButton("Remove"), up = new QPushButton,
         down = new QPushButton;
    // Reorder buttons are icon buttons with names for assistive technology.
    for (auto [b, icon, name] : {std::tuple{up, "up", "Move step up"}, std::tuple{down, "down", "Move step down"}}) {
        b->setProperty("novaIcon", icon);
        b->setIcon(ui::lineIcon(icon));
        b->setToolTip(name);
        b->setAccessibleName(name);
    }
    stepRow->setSpacing(ui::SpaceS);
    stepRow->addWidget(addButton);
    stepRow->addStretch();
    for (auto b : {dup, rem, up, down})
        stepRow->addWidget(b);
    pv->addWidget(stepBar);
    editor = new ParamEditor;
    editor->paletteText = context.paletteText;
    auto editorScroll = new QScrollArea;
    editorScroll->setWidgetResizable(true);
    editorScroll->setWidget(editor);
    editorScroll->setMinimumHeight(220);
    pv->addWidget(editorScroll, 1);
    // With no steps the empty state offers Add operation; the editor and edit bar arrive
    // with the first step. syncSteps() calls this after every rebuild of the list.
    pv->addStretch(1);
    showStepChrome = [editorScroll, stepBar, emptyState, pv, list = steps] {
        editorScroll->setVisible(list->count() > 0);
        stepBar->setVisible(list->count() > 0);
        emptyState->setVisible(list->count() == 0);
        list->setMaximumHeight(list->count() == 0 ? 220 : QWIDGETSIZE_MAX);
        pv->setStretch(pv->count() - 1, list->count() == 0 ? 1 : 0);
    };
    showStepChrome();
    split->addWidget(pipeBox);
    // ---------------------------------------------------------------- preview / output
    auto [outBox, ov] = section("3 · Preview, output and run");
    auto sampleWidget = new QWidget;
    samples = new QGridLayout(sampleWidget);
    samples->setContentsMargins(0, 0, 0, 0);
    refreshPreview = new QPushButton("Preview samples");
    refreshPreview->setObjectName("batchPreview");
    auto previewRow = new QHBoxLayout;
    previewRow->addWidget(refreshPreview);
    legend = ui::hint("Before → After");
    legend->setObjectName("batchSampleLegend");
    legend->hide();
    previewRow->addWidget(legend);
    previewRow->addStretch();
    ov->addLayout(previewRow);
    ov->addWidget(sampleWidget);
    toDirectory = new QRadioButton("Separate output folder");
    toDirectory->setToolTip("Recommended: write results into a separate folder and leave originals unchanged");
    toDirectory->setChecked(true);
    inPlace = new QRadioButton("Update originals with backups");
    inPlace->setToolTip("Update original files after confirmation; keep a backup of each changed file");
    inPlace->setObjectName("batchInPlace");
    directory = ui::pathField(QFileInfo(context.root).absolutePath() + "/" + QFileInfo(context.root).fileName() +
                              "-batch-" + QDateTime::currentDateTime().toString("yyyyMMdd-HHmm"));
    directory->setObjectName("batchDirectory");
    browse->setIcon(ui::lineIcon("folder"));
    browse->setProperty("role", "icon");
    browse->setFixedSize(ui::ControlHeight, ui::ControlHeight);
    browse->setToolTip("Choose output folder");
    browse->setAccessibleName("Choose output folder");
    pattern = new QLineEdit("{path}");
    pattern->setObjectName("batchPattern");
    pattern->setToolTip("Tokens: {path} relative path, {dir} folder, {name} file name, {index} 0001…");
    overwrite = new QCheckBox("Replace existing output files");
    overwrite->setToolTip("Existing output files may be replaced; path conflicts are still checked");
    backup = ui::pathField(directory->text() + "-originals");
    backup->setObjectName("batchBackup");
    // Each choice's settings sit under its radio, indented to the radio's label.
    const int indent = toDirectory->style()->pixelMetric(QStyle::PM_ExclusiveIndicatorWidth, nullptr, toDirectory) +
                       toDirectory->style()->pixelMetric(QStyle::PM_RadioButtonLabelSpacing, nullptr, toDirectory);
    const auto dependent = [indent](const QString &text) {
        auto label = new QLabel(text);
        label->setIndent(indent);
        return label;
    };
    auto grid = new QGridLayout;
    grid->addWidget(toDirectory, 0, 0, 1, 3);
    grid->addWidget(dependent("Folder"), 1, 0);
    grid->addWidget(directory, 1, 1);
    grid->addWidget(browse, 1, 2);
    grid->addWidget(dependent("Name pattern"), 2, 0);
    grid->addWidget(pattern, 2, 1, 1, 2);
    grid->addWidget(overwrite, 3, 1, 1, 2);
    grid->setRowMinimumHeight(4, ui::SpaceL); // a gap between the two choices
    grid->addWidget(inPlace, 5, 0, 1, 3);
    grid->addWidget(dependent("Backups"), 6, 0);
    grid->addWidget(backup, 6, 1, 1, 2);
    auto destinations = new QWidget;
    grid->setContentsMargins(0, 0, 0, 0);
    destinations->setLayout(grid);
    ov->addWidget(destinations);
    settingsPanels = {targetsBox, pipeBox, destinations};
    auto runRow = new QHBoxLayout;
    dryRun = new QPushButton("Dry run");
    dryRun->setObjectName("batchDryRun");
    runButton = new QPushButton("Run batch");
    runButton->setObjectName("batchRun");
    ui::setPrimary(runButton);
    runButton->setEnabled(false);
    cancelButton = new QPushButton("Cancel job");
    cancelButton->setObjectName("batchCancel");
    cancelButton->setEnabled(false);
    cancelButton->hide(); // shown only while a job runs
    summary = new QLabel("Run a dry run to review every target before writing.");
    summary->setObjectName("batchSummary");
    summary->setTextFormat(Qt::PlainText);
    summary->setWordWrap(true);
    summary->setProperty("role", "hint");
    auto reviewRow = new QHBoxLayout;
    reviewRow->addWidget(summary, 1);
    issuesOnly = new QCheckBox("Issues only");
    issuesOnly->setObjectName("batchIssuesOnly");
    issuesOnly->setToolTip("Show conflicts and invalid files. The batch still processes every ready file.");
    issuesOnly->hide();
    reviewRow->addWidget(issuesOnly);
    ov->addLayout(reviewRow);
    progress = new QProgressBar;
    progress->setObjectName("batchProgress");
    progress->hide(); // an idle, empty bar reads as a divider; it appears with a running job
    ov->addWidget(progress);
    results = new QTreeWidget;
    results->setObjectName("batchResults");
    results->setAccessibleName("Dry run and batch results");
    results->setHeaderLabels({"Source", "Status", "Output", "Size"});
    results->headerItem()->setToolTip(2, "Output file, or the message explaining why a target was skipped");
    results->setRootIsDecorated(false);
    results->setUniformRowHeights(true);
    results->setTextElideMode(Qt::ElideLeft);
    results->header()->setSectionResizeMode(0, QHeaderView::Interactive);
    results->header()->setMinimumSectionSize(72);
    results->header()->setStretchLastSection(false);
    results->header()->setSectionResizeMode(2, QHeaderView::Stretch);
    results->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    results->header()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    // Until a dry run fills it, the results table says what will appear there.
    auto noResults = ui::emptyState("Target status and output will appear here.");
    noResults->setObjectName("batchResultsEmpty");
    noResults->setAttribute(Qt::WA_TransparentForMouseEvents);
    (new QVBoxLayout(results->viewport()))->addWidget(noResults);
    connect(results->model(), &QAbstractItemModel::rowsInserted, noResults, [noResults] { noResults->hide(); });
    connect(results->model(), &QAbstractItemModel::modelReset, noResults, [noResults, r = results] {
        noResults->setVisible(r->topLevelItemCount() == 0);
    });
    results->setMinimumHeight(120);
    connect(issuesOnly, &QCheckBox::toggled, this, [this](bool problems) {
        runButton->setText(problems ? "Run all ready files" : "Run batch");
        for (int index = 0; index < results->topLevelItemCount(); ++index) {
            auto row = results->topLevelItem(index);
            row->setHidden(problems && row->data(1, Qt::UserRole).toBool());
        }
    });
    ov->addWidget(results, 1);
    status = new QLabel;
    status->setObjectName("batchStatus");
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    status->setMinimumHeight(status->fontMetrics().lineSpacing());
    status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    ov->addWidget(status);
    split->addWidget(outBox);
    split->setSizes({260, 360, 460});
    // One footer holds every dialog-level action; the primary action sits rightmost.
    auto close = new QPushButton("Close");
    runRow->setSpacing(ui::SpaceS);
    runRow->addWidget(cancelButton);
    runRow->addStretch();
    runRow->addWidget(close);
    runRow->addSpacing(ui::SpaceL);
    runRow->addWidget(dryRun);
    runRow->addWidget(runButton);
    root->addSpacing(ui::SpaceS);
    root->addLayout(runRow);
    resize(1120, 540);

    connect(scope, &QComboBox::currentIndexChanged, this, [this] {
        updating = true;
        scopeValue->clear();
        const auto s = batch::Scope(scope->currentIndex());
        QStringList values;
        if (s == batch::Scope::Selected)
            values = {context.selected};
        else if (s == batch::Scope::Folder || s == batch::Scope::FolderTree)
            values = {context.directory};
        else if (s == batch::Scope::Category)
            values = {"Blocks", "Items", "Entities", "GUI", "Particles", "Environment", "Other assets"};
        else if (s == batch::Scope::Namespace) {
            QSet<QString> spaces;
            for (const auto &f : std::as_const(context.files)) {
                const auto parts = f.split('/');
                if (parts.size() > 2 && parts[0] == "assets")
                    spaces.insert(parts[1]);
            }
            values = QStringList(spaces.begin(), spaces.end());
            values.sort();
        } else if (s == batch::Scope::Search)
            values = {context.query};
        scopeValue->addItems(values);
        scopeValue->setEnabled(s != batch::Scope::Pack);
        updating = false;
        resolve();
    });
    connect(scopeValue, &QComboBox::currentTextChanged, this, [this] {
        if (!updating)
            resolve();
    });
    connect(steps, &QListWidget::currentRowChanged, this, [this, up, down, dup, rem](int row) {
        up->setEnabled(row > 0);
        down->setEnabled(row >= 0 && row + 1 < steps->count());
        dup->setEnabled(row >= 0 && steps->count() < 64);
        rem->setEnabled(row >= 0);
        if (updating)
            return;
        if (row >= 0 && row < int(pipeline.steps.size()))
            editor->setOperation(pipeline.steps[size_t(row)].id, pipeline.steps[size_t(row)].params);
    });
    connect(steps, &QListWidget::itemChanged, this, [this](QListWidgetItem *item) {
        if (updating)
            return;
        const int row = steps->row(item);
        if (row >= 0 && row < int(pipeline.steps.size())) {
            pipeline.steps[size_t(row)].enabled = item->checkState() == Qt::Checked;
            invalidate();
        }
    });
    connect(editor, &ParamEditor::edited, this, &BatchDialog::stepEdited);
    connect(dup, &QPushButton::clicked, this, [this] {
        const int row = steps->currentRow();
        if (row < 0)
            return;
        pipeline.steps.insert(pipeline.steps.begin() + row + 1, pipeline.steps[size_t(row)]);
        syncSteps(row + 1);
        invalidate();
    });
    connect(rem, &QPushButton::clicked, this, [this] {
        const int row = steps->currentRow();
        if (row < 0)
            return;
        pipeline.steps.erase(pipeline.steps.begin() + row);
        syncSteps(std::min(row, int(pipeline.steps.size()) - 1));
        invalidate();
    });
    for (auto [button, delta] : {std::pair{up, -1}, {down, 1}})
        connect(button, &QPushButton::clicked, this, [this, delta] {
            const int row = steps->currentRow(), to = row + delta;
            if (row < 0 || to < 0 || to >= int(pipeline.steps.size()))
                return;
            std::swap(pipeline.steps[size_t(row)], pipeline.steps[size_t(to)]);
            syncSteps(to);
            invalidate();
        });
    pm->addAction("Save pipeline as preset…", this, [this] {
        bool ok = false;
        const auto name = QInputDialog::getText(this, "Save pipeline", "Name", QLineEdit::Normal, pipeline.name, &ok).trimmed();
        if (!ok || name.isEmpty())
            return;
        pipeline.name = name;
        context.presets->put({"pipeline", name, {}, pipeline.toJson()});
        context.presets->save();
        loadPresets();
        presetBox->setCurrentText(name);
    });
    pm->addAction("Duplicate pipeline", this, [this] {
        pipeline.name += " copy";
        context.presets->put({"pipeline", pipeline.name, {}, pipeline.toJson()});
        context.presets->save();
        loadPresets();
        presetBox->setCurrentText(pipeline.name);
    });
    pm->addAction("Delete preset", this, [this] {
        if (context.presets->remove("pipeline", presetBox->currentText())) {
            context.presets->save();
            loadPresets();
        }
    });
    pm->addSeparator();
    pm->addAction("Export pipeline file…", this, [this] {
        const auto path = QFileDialog::getSaveFileName(this, "Export pipeline", pipeline.name + ".novapipe.json",
                                                       "Nova pipeline (*.json)");
        if (path.isEmpty())
            return;
        QString error;
        if (!atomicWrite(path, QJsonDocument(pipeline.toJson()).toJson(), Revision::read(path), &error))
            QMessageBox::warning(this, "Export failed", error);
    });
    pm->addAction("Import pipeline file…", this, [this] {
        const auto path = QFileDialog::getOpenFileName(this, "Import pipeline", {}, "Nova pipeline (*.json)");
        if (path.isEmpty())
            return;
        QFile f(path);
        batch::Pipeline loaded;
        QString error;
        if (!f.open(QIODevice::ReadOnly) || f.size() > 1024 * 1024 ||
            !batch::Pipeline::fromJson(QJsonDocument::fromJson(f.readAll()).object(), &loaded, &error)) {
            QMessageBox::warning(this, "Import failed", error.isEmpty() ? QString("Unreadable pipeline file") : error);
            return;
        }
        setPipeline(loaded);
    });
    connect(presetBox, &QComboBox::activated, this, [this] {
        if (auto p = context.presets->find("pipeline", presetBox->currentText())) {
            batch::Pipeline loaded;
            QString error;
            if (batch::Pipeline::fromJson(p->data, &loaded, &error))
                setPipeline(loaded);
            else
                status->setText(error);
        }
    });
    connect(browse, &QPushButton::clicked, this, [this] {
        const auto path = QFileDialog::getExistingDirectory(this, "Output folder", directory->text());
        if (!path.isEmpty())
            directory->setText(path);
    });
    for (auto edit : {directory, pattern, backup})
        connect(edit, &QLineEdit::textChanged, this, &BatchDialog::invalidate);
    connect(overwrite, &QCheckBox::toggled, this, &BatchDialog::invalidate);
    connect(inPlace, &QRadioButton::toggled, this, &BatchDialog::invalidate);
    connect(inPlace, &QRadioButton::toggled, this, [this, sync] { sync(); });
    sync();
    connect(refreshPreview, &QPushButton::clicked, this, &BatchDialog::previewSamples);
    connect(dryRun, &QPushButton::clicked, this, &BatchDialog::runDryRun);
    connect(runButton, &QPushButton::clicked, this, &BatchDialog::start);
    connect(cancelButton, &QPushButton::clicked, this, [this] {
        if (cancel)
            cancel->store(true);
        status->setText("Canceling: items in progress finish; remaining items are skipped…");
    });
    connect(close, &QPushButton::clicked, this, &QDialog::reject);
    loadPresets();
    emit sourceMode->currentIndexChanged(sourceMode->currentIndex()); // initial enablement
    emit scope->currentIndexChanged(context.selected.isEmpty() ? int(batch::Scope::Folder) : 0);
    if (!context.selected.isEmpty())
        scope->setCurrentIndex(0);
    else
        scope->setCurrentIndex(int(batch::Scope::Folder));
}
BatchDialog::~BatchDialog() {
    // The worker reports progress to this dialog's widgets: cancel and wait.
    if (cancel)
        cancel->store(true);
    if (job.isRunning())
        job.waitForFinished();
    if (nativeJob.isRunning())
        nativeJob.waitForFinished();
}
void BatchDialog::loadPresets() {
    presetBox->clear();
    presetBox->addItems(context.presets ? context.presets->names("pipeline") : QStringList());
    presetBox->setPlaceholderText("Saved pipelines");
    presetBox->setCurrentIndex(-1);
}
void BatchDialog::setScope(batch::Scope s, const QString &value) {
    scope->setCurrentIndex(int(s));
    scopeValue->setCurrentText(value);
    resolve();
}
void BatchDialog::setPipeline(const batch::Pipeline &p) {
    pipeline = p;
    syncSteps(pipeline.steps.empty() ? -1 : 0);
    invalidate();
}
void BatchDialog::resolve() {
    resolved = batch::resolveTargets(context.files, batch::Scope(scope->currentIndex()), scopeValue->currentText());
    targets->clear();
    for (const auto &f : resolved.mid(0, 2000)) {
        auto item = new QListWidgetItem(f, targets);
        item->setToolTip(f);
    }
    targets->setMaximumHeight(std::clamp(targets->count(), 3, 10) * ui::RowHeight + 2 * ui::SpaceS);
    int natives = 0;
    if (nativeMode())
        for (const auto &f : resolved)
            if (!f.isEmpty() && QFileInfo::exists(nativeDocumentPath(context.root, context.root + '/' + f)))
                ++natives;
    count->setText(QString("%1 PNG %2%3%4")
                       .arg(resolved.size())
                       .arg(resolved.size() == 1 ? "texture" : "textures")
                       .arg(nativeMode() ? QString(" · %1 with native documents").arg(natives) : QString())
                       .arg(resolved.size() > 2000 ? " (first 2000 listed)" : ""));
    invalidate();
}
void BatchDialog::syncSteps(int select) {
    updating = true;
    steps->clear();
    int i = 1;
    for (const auto &s : pipeline.steps) {
        const auto info = ops::find(s.id);
        auto item = new QListWidgetItem(QString("%1. %2").arg(i++).arg(info ? info->name : s.id));
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(s.enabled ? Qt::Checked : Qt::Unchecked);
        steps->addItem(item);
    }
    if (showStepChrome)
        showStepChrome();
    updating = false;
    steps->setCurrentRow(select);
    if (select < 0)
        editor->setOperation({});
}
void BatchDialog::stepEdited() {
    const int row = steps->currentRow();
    if (row >= 0 && row < int(pipeline.steps.size()) && pipeline.steps[size_t(row)].id == editor->operation()) {
        pipeline.steps[size_t(row)].params = editor->params();
        invalidate();
    }
}
void BatchDialog::invalidate() {
    if (running)
        return;
    planned = false;
    runButton->setEnabled(false);
    currentPlan = {};
    nativePlan = {};
    results->clear();
    issuesOnly->setChecked(false);
    issuesOnly->hide();
    summary->setToolTip({});
    clearSamples();
    progress->hide();
    status->clear();
    const auto enabled = pipeline.enabledSteps();
    const bool ready = !resolved.isEmpty() && enabled > 0;
    refreshPreview->setEnabled(ready);
    dryRun->setEnabled(ready);
    summary->setText(resolved.isEmpty() ? "No textures match. Choose another target or adjust the search."
                     : pipeline.steps.empty() ? "Add an operation to preview these textures."
                     : !enabled ? "Enable at least one operation to continue."
                     : "Check the output settings, then choose Dry run. This step writes no files.");
}
void BatchDialog::clearSamples() {
    legend->hide();
    while (auto item = samples->takeAt(0)) {
        delete item->widget();
        delete item;
    }
}
void BatchDialog::setRunning(bool active) {
    running = active;
    planned = false;
    for (auto panel : settingsPanels)
        panel->setEnabled(!active);
    refreshPreview->setEnabled(!active);
    dryRun->setEnabled(!active);
    runButton->setEnabled(false);
    cancelButton->setEnabled(active);
    cancelButton->setVisible(active);
    if (active) {
        issuesOnly->setChecked(false);
        issuesOnly->hide();
        summary->setText("Processing the reviewed files…");
        summary->setToolTip({});
    } else {
        summary->setText("Batch results");
    }
}
void BatchDialog::showReview(int ready, int conflicts, int invalid, const QString &details) {
    planned = ready > 0;
    runButton->setEnabled(planned);
    issuesOnly->setChecked(false);
    issuesOnly->setVisible(ready > 0 && conflicts + invalid > 0);
    QStringList counts{QString("%1 ready").arg(ready)};
    if (conflicts)
        counts << (conflicts == 1 ? QString("1 conflict") : QString("%1 conflicts").arg(conflicts));
    if (invalid)
        counts << QString("%1 invalid").arg(invalid);
    summary->setText(counts.join(" · "));
    summary->setToolTip(details);
    status->setText(!planned ? "No files are ready. Check the messages in the Output column."
                    : nativeMode() && layerScope->currentIndex() == int(batch::LayerScope::CompositeOnly)
                        ? "Run batch exports the composite to the output folder."
                    : nativeMode() ? "Run batch updates editable documents with verified backups."
                    : inPlace->isChecked() ? "Run batch backs up and replaces the original PNGs."
                    : "Run batch writes copies to the output folder.");
}
batch::Output BatchDialog::output() const {
    batch::Output out;
    out.inPlace = inPlace->isChecked();
    out.directory = directory->text().trimmed();
    out.pattern = pattern->text().trimmed();
    out.overwrite = overwrite->isChecked();
    out.backupDirectory = backup->text().trimmed();
    return out;
}
void BatchDialog::previewSamples() {
    if (running)
        return;
    clearSamples();
    if (nativeMode()) {
        previewNativeSamples();
        return;
    }
    auto copy = pipeline;
    QString error;
    if (!copy.validate(&error)) {
        status->setText(error);
        return;
    }
    // Representative samples spread across the target list.
    QStringList chosen;
    for (int k = 0; k < 4 && k < resolved.size(); ++k)
        chosen.append(resolved[int(qint64(k) * resolved.size() / std::min<qsizetype>(4, resolved.size()))]);
    legend->setVisible(!chosen.isEmpty());
    for (int k = 0; k < chosen.size(); ++k) {
        auto beforeLabel = new QLabel, afterLabel = new QLabel, caption = new QLabel;
        caption->setObjectName("batchSampleCaption");
        caption->setTextFormat(Qt::PlainText);
        caption->setWordWrap(true);
        caption->setMaximumWidth(150);
        caption->setText(QFileInfo(chosen[k]).fileName() + "\n…");
        // Compact 2 × 2 grid: before, after and caption per sample.
        const int row = k / 2, column = (k % 2) * 3;
        samples->addWidget(beforeLabel, row, column);
        samples->addWidget(afterLabel, row, column + 1);
        samples->addWidget(caption, row, column + 2);
        const QString source = context.root + '/' + chosen[k];
        ops::Context ctx;
        ctx.palette = context.palette;
        // A new sample set can replace this one before decoding finishes.
        // Tie both the watcher and the callback to this sample's lifetime.
        auto watcher = new QFutureWatcher<std::pair<QImage, ops::Result>>(caption);
        connect(watcher, &QFutureWatcherBase::finished, caption, [=] {
            watcher->deleteLater();
            const auto [in, r] = watcher->result();
            beforeLabel->setPixmap(thumb(in));
            afterLabel->setPixmap(thumb(r.image));
            caption->setText(QString("%1\n%2×%3 → %4\n%5")
                                 .arg(QFileInfo(chosen[k]).fileName())
                                 .arg(in.width())
                                 .arg(in.height())
                                 .arg(r.ok() ? QString("%1×%2").arg(r.image.width()).arg(r.image.height()) : QString("—"))
                                 .arg(r.ok() ? (copy.enabledSteps() == 1 ? QString("1 step")
                                                                         : QString("%1 steps").arg(copy.enabledSteps()))
                                             : r.error));
        });
        watcher->setFuture(QtConcurrent::run([source, copy, ctx] {
            const auto in = loadPng(source);
            return std::pair{in, in.isNull() ? ops::Result{{}, "Unreadable PNG"} : ops::runPipeline(copy.steps, in, ctx)};
        }));
    }
}
bool BatchDialog::nativeMode() const {
    return sourceMode && sourceMode->currentIndex() != int(batch::SourceMode::ExportedPng);
}
namespace {
QList<int> indices(const QString &text) {
    QList<int> out;
    for (auto part : text.split(',', Qt::SkipEmptyParts)) {
        part = part.trimmed();
        const auto range = part.split('-');
        bool a = false, b = false;
        const int from = range[0].trimmed().toInt(&a), to = range.size() == 2 ? range[1].trimmed().toInt(&b) : from;
        if (a && (range.size() == 1 || b))
            for (int i = from; i <= to && out.size() < 16384; ++i)
                out << i;
    }
    return out;
}
} // namespace
batch::NativeOptions BatchDialog::nativeOptions() const {
    batch::NativeOptions o;
    o.mode = batch::SourceMode(sourceMode->currentIndex());
    o.layers = batch::LayerScope(layerScope->currentIndex());
    for (const auto &n : layerNames->text().split(',', Qt::SkipEmptyParts))
        o.layerNames << n.trimmed();
    o.frames = batch::FrameScope(frameScope->currentIndex());
    o.frameIndices = o.playbackIndices = indices(frameList->text());
    o.transactionRoot = transaction->text().trimmed();
    o.exportOutput = output();
    o.exportOutput.inPlace = false;
    if (context.openDocuments)
        o.blocked = context.openDocuments();
    return o;
}
bool BatchDialog::runNativeDryRun() {
    nativePlan = batch::planNative(pipeline, context.root, resolved, nativeOptions());
    results->clear();
    for (const auto &item : nativePlan.items) {
        QString detail = item.message;
        if (detail.isEmpty()) {
            detail = (item.animated ? QString("Frames %1 · ").arg([&] {
                          QStringList f;
                          for (int i : item.targetFrames)
                              f << QString::number(i);
                          return f.join(',');
                      }())
                                    : QString()) +
                     "Layers: " + item.targetLayers.mid(0, 6).join(", ") +
                     (item.targetLayers.size() > 6 ? QString(" +%1").arg(item.targetLayers.size() - 6) : QString());
            if (!item.exportPath.isEmpty())
                detail += " → " + item.exportPath;
            if (!item.warnings.isEmpty())
                detail += " · " + item.warnings.join("; ");
        }
        auto row = new QTreeWidgetItem(results, {item.relative, batch::nativeStatusName(item.status), detail,
                                                 item.outputSize.isValid()
                                                     ? QString("%1×%2").arg(item.outputSize.width()).arg(item.outputSize.height())
                                                     : QString()});
        row->setToolTip(0, item.relative);
        row->setToolTip(2, detail);
        row->setData(1, Qt::UserRole, item.status == batch::NativeItem::Status::Ready);
        if (item.status != batch::NativeItem::Status::Ready)
            row->setForeground(1, QColor(229, 115, 115));
    }
    showReview(nativePlan.ready, nativePlan.conflicts, nativePlan.invalid, nativePlan.summary());
    return planned;
}
void BatchDialog::previewNativeSamples() {
    if (!planned)
        runNativeDryRun();
    int k = 0;
    const auto options = nativeOptions();
    for (const auto &item : nativePlan.items) {
        if (item.status != batch::NativeItem::Status::Ready || k >= 4)
            continue;
        QImage before, after;
        QString error;
        auto beforeLabel = new QLabel, afterLabel = new QLabel, caption = new QLabel;
        caption->setTextFormat(Qt::PlainText);
        caption->setObjectName("batchSampleCaption");
        caption->setWordWrap(true);
        caption->setMaximumWidth(150);
        if (batch::previewNative(pipeline, item, context.root, options, &before, &after, &error)) {
            beforeLabel->setPixmap(thumb(before));
            afterLabel->setPixmap(thumb(after));
            caption->setText(QFileInfo(item.relative).fileName() + "\n" +
                             (item.animated ? QString("frame %1").arg(item.targetFrames.value(0)) : QString("composite")));
        } else
            caption->setText(QFileInfo(item.relative).fileName() + "\n" + error);
        const int row = k / 2, column = (k % 2) * 3;
        samples->addWidget(beforeLabel, row, column);
        samples->addWidget(afterLabel, row, column + 1);
        samples->addWidget(caption, row, column + 2);
        ++k;
    }
    legend->setVisible(k > 0);
}
batch::NativeRecovery BatchDialog::recoverJournal(const QString &journal, bool rollback, bool apply) {
    return batch::recoverNative(journal, rollback, apply);
}
bool BatchDialog::startNative() {
    if (!planned || running)
        return false;
    const auto options = nativeOptions();
    if (!property("confirmed").toBool() &&
        QMessageBox::question(this, "Update native documents?",
                              QString("Process %1 native document(s) in place? Each original is copied to\n%2\n"
                                      "first and every replacement is verified. This is a sequence of "
                                      "recoverable per-document writes, not one all-or-nothing commit.")
                                  .arg(nativePlan.ready)
                                  .arg(options.transactionRoot),
                              QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
        return false;
    setRunning(true);
    cancel = std::make_shared<std::atomic_bool>(false);
    progress->setRange(0, int(nativePlan.items.size()));
    progress->setValue(0);
    progress->show();
    auto shared = std::make_shared<batch::NativePlan>(nativePlan);
    auto pipe = pipeline;
    ops::Context ctx;
    ctx.palette = context.palette;
    auto token = cancel;
    auto count = std::make_shared<std::atomic_int>(0);
    const auto rootPath = context.root;
    auto watcher = new QFutureWatcher<batch::NativeReport>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, shared] {
        watcher->deleteLater();
        const auto report = watcher->result();
        nativePlan = *shared;
        setRunning(false);
        progress->setValue(progress->maximum());
        for (int i = 0; i < results->topLevelItemCount() && i < int(nativePlan.items.size()); ++i) {
            const auto &item = nativePlan.items[size_t(i)];
            auto row = results->topLevelItem(i);
            row->setText(1, batch::nativeStatusName(item.status));
            row->setText(2, item.message);
            row->setToolTip(2, item.message);
            row->setForeground(1, item.status == batch::NativeItem::Status::Done ? QColor(129, 199, 132)
                                                                                  : QColor(229, 115, 115));
        }
        status->setText(QString("Done %1 · failed %2 · rolled back %3 · skipped %4 · canceled %5 · %6 ms\nJournal: %7%8")
                            .arg(report.done)
                            .arg(report.failed)
                            .arg(report.rolledBack)
                            .arg(report.skipped)
                            .arg(report.canceled)
                            .arg(report.milliseconds)
                            .arg(report.journal)
                            .arg(report.error.isEmpty() ? QString() : "\n" + report.error));
        emit nativeFinished(report);
    });
    nativeJob = QtConcurrent::run([this, shared, pipe, options, ctx, token, count, rootPath] {
        return batch::executeNative(pipe, *shared, rootPath, options, ctx, token.get(), [this, count](int) {
            const int n = ++*count;
            QMetaObject::invokeMethod(progress, [this, n] { progress->setValue(n); }, Qt::QueuedConnection);
        });
    });
    watcher->setFuture(nativeJob);
    status->setText("Running native batch in the background…");
    return true;
}
bool BatchDialog::runDryRun() {
    if (running)
        return false;
    progress->hide();
    if (nativeMode())
        return runNativeDryRun();
    if(context.sourceGuard) { const auto error=context.sourceGuard();if(!error.isEmpty()){status->setText(error);planned=false;runButton->setEnabled(false);return false;} }
    currentPlan = batch::plan(pipeline, context.root, resolved, output());
    results->clear();
    for (const auto &item : currentPlan.items) {
        auto row = new QTreeWidgetItem(results, {item.relative, batch::statusName(item.status),
                                                 item.message.isEmpty() ? item.output : item.message,
                                                 item.outputSize.isValid() ? QString("%1×%2").arg(item.outputSize.width()).arg(item.outputSize.height())
                                                                           : QString()});
        row->setToolTip(0, item.relative);
        row->setToolTip(2, row->text(2));
        row->setData(1, Qt::UserRole, item.status == batch::Item::Status::Ready);
        if (item.status != batch::Item::Status::Ready)
            row->setForeground(1, QColor(229, 115, 115));
    }
    showReview(currentPlan.ready, currentPlan.conflicts, currentPlan.invalid, currentPlan.summary());
    return planned;
}
bool BatchDialog::start() {
    if (nativeMode())
        return startNative();
    if (!planned || running)
        return false;
    if(context.sourceGuard) { const auto error=context.sourceGuard();if(!error.isEmpty()){status->setText(error);planned=false;runButton->setEnabled(false);return false;} }
    const auto out = output();
    if (out.inPlace && !property("confirmed").toBool() &&
        QMessageBox::question(this, "Update original textures?",
                              QString("Replace %1 original texture(s)? Each original is copied to\n%2\nfirst, and a "
                                      "manifest records every file.")
                                  .arg(currentPlan.ready)
                                  .arg(out.backupDirectory),
                              QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
        return false;
    setRunning(true);
    cancel = std::make_shared<std::atomic_bool>(false);
    progress->setRange(0, int(currentPlan.items.size()));
    progress->setValue(0);
    progress->show();
    auto shared = std::make_shared<batch::Plan>(currentPlan);
    auto pipe = pipeline;
    ops::Context ctx;
    ctx.palette = context.palette;
    auto token = cancel;
    auto finishedCount = std::make_shared<std::atomic_int>(0);
    auto watcher = new QFutureWatcher<batch::Report>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, shared] {
        watcher->deleteLater();
        const auto report = watcher->result();
        currentPlan = *shared;
        setRunning(false);
        progress->setValue(progress->maximum());
        for (int i = 0; i < results->topLevelItemCount() && i < int(currentPlan.items.size()); ++i) {
            const auto &item = currentPlan.items[size_t(i)];
            auto row = results->topLevelItem(i);
            row->setText(1, batch::statusName(item.status));
            row->setText(2, item.status == batch::Item::Status::Done ? item.output : item.message);
            row->setToolTip(2, row->text(2));
            row->setForeground(1, item.status == batch::Item::Status::Done ? QColor(129, 199, 132) : QColor(229, 115, 115));
        }
        status->setText(QString("Done %1 · failed %2 · skipped %3 · canceled %4 · %5 ms\nManifest: %6%7")
                            .arg(report.done)
                            .arg(report.failed)
                            .arg(report.skipped)
                            .arg(report.canceled)
                            .arg(report.milliseconds)
                            .arg(report.manifest)
                            .arg(report.error.isEmpty() ? QString() : "\n" + report.error));
        emit finished(report);
    });
    job = QtConcurrent::run([this, shared, pipe, out, ctx, token, finishedCount] {
        return batch::execute(pipe, *shared, out, ctx, token.get(), [this, finishedCount](int) {
            const int n = ++*finishedCount;
            // Progress is marshalled to the GUI thread; the event loop stays responsive.
            QMetaObject::invokeMethod(progress, [this, n] { progress->setValue(n); }, Qt::QueuedConnection);
        });
    });
    watcher->setFuture(job);
    status->setText("Running in the background…");
    return true;
}
} // namespace nova
