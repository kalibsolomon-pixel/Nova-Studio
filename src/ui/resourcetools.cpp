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
    scope->addItems({"Current asset", "Current folder", "Namespace", "Entire pack"});
    scope->setCurrentIndex(3);
    row->addWidget(scope);
    run = new QPushButton("Validate");
    run->setObjectName("runValidation");
    ui::setPrimary(run);
    row->addWidget(run);
    cancelButton = new QPushButton("Cancel");
    cancelButton->setEnabled(false);
    row->addWidget(cancelButton);
    row->addStretch();
    status = new QLabel("Validate supported Minecraft resource fields and dependencies.");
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
    ui::afterEvents(problems, {QEvent::PaletteChange}, [this] {
        for (int i = 0; i < problems->topLevelItemCount(); ++i)
            toneSeverity(problems->topLevelItem(i));
    });
    problems->setUniformRowHeights(true);
    problems->setAlternatingRowColors(false);
    for (int column = 2; column < 5; ++column)
        problems->hideColumn(column);
    problems->header()->setStretchLastSection(false);
    problems->setColumnWidth(0, problems->fontMetrics().horizontalAdvance("Unsupported") + 48);
    problems->header()->setSectionResizeMode(1, QHeaderView::Stretch);
    problems->header()->setSectionResizeMode(SourceColumn, QHeaderView::ResizeToContents);
    // Enough height for a few findings before the dock gives the canvas its room.
    problems->setMinimumHeight(problems->header()->sizeHint().height() + 4 * ui::RowHeight + 2);
    v->addWidget(problems, 1);
    detail = new QLabel;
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
    actions->addStretch();
    fixOne = new QPushButton("Fix");
    fixOne->setObjectName("fixProblem");
    fixOne->setToolTip("Apply this finding's autofix. The original is journaled and can be undone.");
    actions->addWidget(fixOne);
    fixAll = new QPushButton("Fix All Safe");
    fixAll->setObjectName("fixAllSafe");
    fixAll->setToolTip("Apply every autofix marked safe. Fixes that need review are left for you.");
    actions->addWidget(fixAll);
    undoFix = new QPushButton("Undo last fix");
    undoFix->setObjectName("undoLastFix");
    actions->addWidget(undoFix);
    fixOne->setEnabled(false);
    fixAll->setEnabled(false);
    undoFix->setEnabled(false);
    repair = new QPushButton("Preview repair…");
    repair->setObjectName("previewRepair");
    actions->addWidget(repair);
    repair->setEnabled(false);
    exportText = new QPushButton("Export text…");
    actions->addWidget(exportText);
    exportJson = new QPushButton("Export JSON…");
    actions->addWidget(exportJson);
    exportText->setEnabled(false);
    exportJson->setEnabled(false);
    QObject::connect(run, &QPushButton::clicked, this, &ResourceTools::validate);
    QObject::connect(cancelButton, &QPushButton::clicked, this, [this] {
        if (cancel)
            cancel->store(true);
    });
    QObject::connect(problems, &QTreeWidget::itemSelectionChanged, this, &ResourceTools::select);
    QObject::connect(open, &QPushButton::clicked, this, [this] {
        auto i = problems->currentItem();
        if (!i || !navigate)
            return;
        if (i->data(0, MinecraftAssetRole).isValid()) {
            const auto assets = i->data(0, MinecraftAssetRole).toStringList();
            if (!assets.isEmpty())
                navigate(assets.first());
        } else if (context && context().root == reportRoot) {
            navigate(report.diagnostics[i->data(0, Qt::UserRole).toInt()].file);
        }
    });
    QObject::connect(problems, &QTreeWidget::itemActivated, this, [this] { open->click(); });
    QObject::connect(repair, &QPushButton::clicked, this, &ResourceTools::fix);
    QObject::connect(fixOne, &QPushButton::clicked, this, &ResourceTools::fixSelected);
    QObject::connect(fixAll, &QPushButton::clicked, this, &ResourceTools::fixAllSafe);
    QObject::connect(undoFix, &QPushButton::clicked, this, &ResourceTools::undoLastFix);
    QObject::connect(exportText, &QPushButton::clicked, this, [this] { exportReport(false); });
    QObject::connect(exportJson, &QPushButton::clicked, this, [this] { exportReport(true); });
}
ResourceTools::~ResourceTools() {
    if (cancel)
        cancel->store(true);
    if (watcher)
        watcher->future().waitForFinished();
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
    cancelButton->setEnabled(true);
    repair->setEnabled(false);
    fixOne->setEnabled(false);
    fixAll->setEnabled(false);
    exportText->setEnabled(false);
    exportJson->setEnabled(false);
    status->setText("Validating… cancellation is available.");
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
    QObject::connect(active, &QFutureWatcherBase::finished, this, [this, active, c, progressTimer] {
        progressTimer->stop();
        progressTimer->deleteLater();
        progress->hide();
        auto result = active->result();
        watcher = nullptr;
        active->deleteLater();
        run->setEnabled(true);
        cancelButton->setEnabled(false);
        if (!context || context().root != c.root) {
            status->setText("Project changed; stale results discarded.");
            return;
        }
        engine = std::move(result.first);
        report = std::move(result.second);
        reportRoot = c.root;
        ++population;
        problems->clear();
        populateMinecraft();
        populate();
        exportText->setEnabled(true);
        exportJson->setEnabled(true);
        refreshAutofixes();
        status->setText(QString("%1 files · %2 issues · %3 ms · %4 cached%5%6")
                            .arg(report.files)
                            .arg(report.diagnostics.size())
                            .arg(report.milliseconds)
                            .arg(report.reused)
                            .arg(report.canceled ? " · canceled" : "",
                                 report.truncated ? " · partial (budget)" : ""));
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
    for (int row = problems->topLevelItemCount() - 1; row >= 0; --row)
        if (problems->topLevelItem(row)->data(0, MinecraftAssetRole).isValid())
            delete problems->takeTopLevelItem(row);
    populateMinecraft();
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
        item->setToolTip(1, warning.text);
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
        item->setToolTip(3, d.message);
        item->setToolTip(4, d.suggestion);
        problems->addTopLevelItem(item);
    }
    if (end < report.diagnostics.size())
        QTimer::singleShot(0, this, [this, end, generation = population] {
            if (generation == population)
                populate(end);
        });
    else {
        problems->setColumnWidth(1, 260);
        problems->setColumnWidth(2, 150);
        problems->setColumnWidth(3, 350);
    }
}
void ResourceTools::select() {
    auto i = problems->currentItem();
    open->setEnabled(false);
    repair->setEnabled(false);
    fixOne->setEnabled(false);
    if (!i) {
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
void ResourceTools::refreshAutofixes() {
    bool anySafe = false;
    for (const auto &d : report.diagnostics)
        anySafe |= d.fix.valid() && d.fix.safe && !d.replacement.isEmpty();
    fixAll->setEnabled(!watcher && anySafe);
    undoFix->setEnabled(!reportRoot.isEmpty() && !mc::latestFixJournal(reportRoot).isEmpty());
}
void ResourceTools::applyAutofixes(const QVector<int> &findings, const QString &what) {
    if (findings.isEmpty() || !context || context().root != reportRoot)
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
    status->setText(QString("%1: %2 fix(es) applied%3 · Undo last fix restores the originals")
                        .arg(what).arg(applied).arg(failed ? QString(" · %1 not applicable").arg(failed) : QString()));
    if (applied) {
        engine = {};
        if (changed)
            changed(batch.files);
        // Show what is left once the index has seen the new files.
        QTimer::singleShot(400, this, [this, root = reportRoot] {
            if (!watcher && context && context().root == root)
                validate();
        });
    }
    refreshAutofixes();
}
void ResourceTools::fixSelected() {
    auto i = problems->currentItem();
    if (!i || i->data(0, MinecraftAssetRole).isValid())
        return;
    const int index = i->data(0, Qt::UserRole).toInt();
    const auto &d = report.diagnostics[index];
    if (!d.fix.valid() || d.replacement.isEmpty())
        return;
    if (!d.fix.safe &&
        QMessageBox::question(this, "Review this fix", d.fix.description + "\n\n" + d.file +
                              "\nThis fix can change how the pack behaves. Apply it? It can be undone.",
                              QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
        return;
    applyAutofixes({index}, d.fix.description);
}
void ResourceTools::fixAllSafe() {
    QVector<int> findings;
    for (int i = 0; i < report.diagnostics.size(); ++i) {
        const auto &d = report.diagnostics[i];
        if (d.fix.valid() && d.fix.safe && !d.replacement.isEmpty())
            findings.append(i);
    }
    if (findings.isEmpty())
        return;
    if (QMessageBox::question(this, "Fix all safe problems",
                              QString("Apply %1 safe fix(es)? Originals are journaled and \"Undo last fix\" restores them.")
                                  .arg(findings.size()),
                              QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Yes) != QMessageBox::Yes)
        return;
    applyAutofixes(findings, "Fix All Safe");
}
void ResourceTools::undoLastFix() {
    const auto journal = mc::latestFixJournal(reportRoot);
    if (journal.isEmpty())
        return;
    if (QMessageBox::question(this, "Undo last fix",
                              "Restore the files changed by the last fix? Files edited since then are left alone and "
                              "the undo stops.",
                              QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
        return;
    QString error;
    QStringList files;
    if (!mc::undoFixes(reportRoot, journal, &error, &files)) {
        status->setText("Undo stopped: " + error);
        return;
    }
    status->setText("Last fix undone");
    engine = {};
    if (changed)
        changed(files);
    refreshAutofixes();
}
void ResourceTools::fix() {
    auto i = problems->currentItem();
    if (!i || i->data(0, MinecraftAssetRole).isValid() || !context ||
        context().root != reportRoot)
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
    if (dialog.exec() != QDialog::Accepted)
        return;
    auto result = mc::applyRepair(reportRoot, d);
    status->setText(result.applied ? "Repair saved · backup: " + result.backup : result.error);
    if (result.applied) {
        engine = {};
        repair->setEnabled(false);
        if (changed)
            changed({d.file});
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
    QObject::connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher] {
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
void createAssetDialog(const ResourceContext &c, QWidget *parent,
                       const std::function<void(const QStringList &)> &created) {
    if (c.root.isEmpty() || !c.library) {
        QMessageBox::information(parent, "Create asset", "Open a resource pack first.");
        return;
    }
    QDialog dialog(parent);
    dialog.setObjectName("createAssetDialog");
    dialog.setWindowTitle("Create Minecraft asset");
    auto v = new QVBoxLayout(&dialog);
    auto form = new QFormLayout;
    v->addLayout(form);
    auto type = new QComboBox;
    type->setObjectName("assetType");
    type->addItems({"Block model", "Item model", "Basic blockstate", "Item model definition",
                    "Texture template", "Animated texture", "Model / texture pair"});
    form->addRow("Create", type);
    auto id = new QLineEdit("nova:block/new_model");
    id->setObjectName("assetIdentifier");
    form->addRow("Namespace:path", id);
    auto shape = new QComboBox;
    shape->setObjectName("assetTemplate");
    shape->addItems({"Full cube", "Single cuboid", "Crossed planes", "Flat item", "Layered item",
                     "Multi-element block"});
    form->addRow("Template", shape);
    auto ref = new QLineEdit;
    ref->setObjectName("assetReference");
    ref->setPlaceholderText("Texture ID; blockstate/item definition: model ID");
    form->addRow("Association", ref);
    auto size = new QSpinBox;
    size->setRange(1, 1024);
    size->setValue(16);
    form->addRow("Texture size", size);
    auto info = new QLabel("Target " + c.library->version() +
                           " · Original procedural artwork only. Existing files are preserved.");
    info->setWordWrap(true);
    v->addWidget(info);
    auto preview = new QPlainTextEdit;
    preview->setReadOnly(true);
    preview->setObjectName("assetPlan");
    v->addWidget(preview, 1);
    auto row = new QHBoxLayout;
    v->addLayout(row);
    auto plan = new QPushButton("Preview planned files");
    plan->setObjectName("previewAssetPlan");
    auto apply = new QPushButton("Create");
    apply->setObjectName("createAssetApply");
    apply->setEnabled(false);
    auto close = new QPushButton("Cancel");
    row->addWidget(plan);
    row->addWidget(apply);
    row->addWidget(close);
    mc::CreationPlan pending;
    auto invalidate = [&] {
        apply->setEnabled(false);
        pending = {};
    };
    QObject::connect(type, &QComboBox::currentIndexChanged, &dialog, invalidate);
    QObject::connect(id, &QLineEdit::textChanged, &dialog, invalidate);
    QObject::connect(shape, &QComboBox::currentIndexChanged, &dialog, invalidate);
    QObject::connect(ref, &QLineEdit::textChanged, &dialog, invalidate);
    QObject::connect(size, &QSpinBox::valueChanged, &dialog, invalidate);
    QObject::connect(plan, &QPushButton::clicked, &dialog, [&] {
        mc::CreationRequest r;
        r.type = mc::AssetType(type->currentIndex());
        r.shape = mc::ModelTemplate(shape->currentIndex());
        r.id = id->text();
        r.texture = ref->text();
        r.textureSize = size->value();
        r.version = c.library->version();
        pending = mc::planCreation(c.root, r);
        QString text = pending.error;
        for (const auto &f : pending.files)
            text += f.relative + " (" + QString::number(f.bytes.size()) + " bytes)\n" +
                    (f.relative.endsWith(".json") || f.relative.endsWith(".mcmeta")
                         ? QString::fromUtf8(f.bytes)
                         : "Original checker texture\n");
        preview->setPlainText(text);
        apply->setEnabled(pending.valid());
    });
    QObject::connect(apply, &QPushButton::clicked, &dialog, [&] {
        const auto result = mc::executeCreation(pending);
        if (created && !result.written.isEmpty())
            created(result.written);
        if (result.complete)
            dialog.accept();
        else {
            info->setText(result.error + "\nRecovery journal: " + result.journal);
            apply->setEnabled(false);
        }
    });
    QObject::connect(close, &QPushButton::clicked, &dialog, &QDialog::reject);
    dialog.resize(650, 570);
    dialog.exec();
}
} // namespace nova
