// SPDX-License-Identifier: GPL-3.0-or-later
#include "window.h"
#include "animation_export.h"
#include "theme.h"
#include "jsoneditor.h"
#include "timeline.h"
#include "minecraft_animation.h"
#include <QtConcurrent>
#include <QtWidgets>
#include <algorithm>
namespace nova {
namespace {
struct ExportCheck {
    AnimationExport plan;
    QString error;
};

ExportCheck checkExport(const Document &snapshot, int columns, const QString &version, const QString &destination,
                        const Revision &png, const Revision &meta, bool original) {
    if (!original && !validAnimationDestination(destination))
        return {{}, "Choose a valid PNG filename in an existing folder."};
    if (!original && !pendingAnimationPairs(destination).isEmpty())
        return {{}, "This destination has an unfinished export. Recover that export or choose a different name."};
    const bool pngChanged = !png.sameContent(Revision::read(destination));
    const bool metaChanged = !meta.sameContent(Revision::read(destination + ".mcmeta"));
    if (pngChanged || metaChanged) {
        const QString changed = pngChanged && metaChanged ? "Both files" : pngChanged ? "The PNG" : "The metadata file";
        return {{}, "CONFLICT · " + changed + " changed on disk. Choose another destination to keep both versions."};
    }
    const auto &state = snapshot.animationState();
    const auto cells = columns * ((int(state.frames.size()) + columns - 1) / columns);
    // Pair staging validates the exported grid as a fresh import, including padding.
    const AnimationLimits limits;
    if (cells > limits.sourceFrames || qint64(snapshot.image.width()) * snapshot.image.height() * 4 * (cells + 1) > limits.decodedBytes)
        return {{}, "This grid exceeds the import limits. Try fewer columns or reduce the frame count."};
    QString error;
    auto plan = planAnimationExport(snapshot, columns, version, &error);
    if (!plan.ok())
        return {{}, error.isEmpty() ? "Could not prepare this animation." : error};
    if (!original && meta.exists) {
        // Export As retains unrelated metadata already present at the new destination.
        QFile file(destination + ".mcmeta");
        if (!file.open(QIODevice::ReadOnly) || file.size() > 512 * 1024)
            return {{}, "Destination metadata is unreadable or oversized."};
        const auto json = QJsonDocument::fromJson(file.read(512 * 1024 + 1));
        if (!json.isObject())
            return {{}, "Destination metadata is malformed. Repair it first or choose a different name."};
        const auto existing = json.object();
        for (auto it = existing.begin(); it != existing.end(); ++it)
            if (it.key() != "animation")
                plan.metadata[it.key()] = it.value();
        plan.mcmeta = QJsonDocument(plan.metadata).toJson(QJsonDocument::Indented);
        plan.diagnostics.append("Unrelated sections at the destination are retained.");
    }
    if (plan.mcmeta.size() > 512 * 1024)
        return {{}, "The generated metadata exceeds 512 KiB. Reduce the playback entries or custom metadata."};
    return {std::move(plan), {}};
}

class SheetPreview final : public QWidget {
    QImage sheet;
    QSize cell;
    QSpinBox *frame;

    QRect fitted(QSize size) const {
        const auto area = rect().adjusted(ui::SpaceL, ui::SpaceL, -ui::SpaceL, -ui::SpaceL);
        QRect target(QPoint(), size.scaled(area.size(), Qt::KeepAspectRatio).expandedTo({1, 1}));
        target.moveCenter(area.center());
        return target;
    }
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        const auto &theme = ui::current();
        painter.fillRect(rect(), theme.canvas);
        if (sheet.isNull())
            return;
        const int columns = sheet.width() / cell.width();
        const int rows = sheet.height() / cell.height();
        const int i = frame->value() - 1;
        const QRect source = i < 0 ? sheet.rect() : QRect(QPoint(i % columns * cell.width(), i / columns * cell.height()), cell);
        const auto target = fitted(source.size());
        painter.setBrushOrigin(target.topLeft());
        painter.fillRect(target, ui::checkerBrush(8));
        painter.drawImage(target, sheet, source);
        if (i >= 0)
            return;
        const int occupied = frame->maximum() % columns;
        if (occupied) {
            // Distinguish padding from a real, fully transparent source frame.
            auto padding = target;
            padding.setLeft(target.left() + occupied * target.width() / columns);
            padding.setTop(target.top() + (rows - 1) * target.height() / rows);
            painter.fillRect(padding, theme.base);
            painter.fillRect(padding, QBrush(theme.borderStrong, Qt::BDiagPattern));
        }
        // Omit grid lines when the overview is too small to distinguish cells.
        painter.setPen(theme.pixelGrid);
        if (target.width() / columns >= 8)
            for (int x = 1; x < columns; ++x) {
                const int px = target.left() + x * target.width() / columns;
                painter.drawLine(px, target.top(), px, target.bottom());
            }
        if (target.height() / rows >= 8)
            for (int y = 1; y < rows; ++y) {
                const int py = target.top() + y * target.height() / rows;
                painter.drawLine(target.left(), py, target.right(), py);
            }
    }
    void mousePressEvent(QMouseEvent *event) override {
        if (event->button() != Qt::LeftButton || sheet.isNull())
            return;
        if (frame->value()) {
            frame->setValue(0);
            return;
        }
        const auto target = fitted(sheet.size());
        const auto point = event->position().toPoint();
        if (!target.contains(point))
            return;
        const int columns = sheet.width() / cell.width();
        const int rows = sheet.height() / cell.height();
        const auto offset = point - target.topLeft();
        const int index = (offset.y() * rows / target.height()) * columns + offset.x() * columns / target.width();
        if (index < frame->maximum())
            frame->setValue(index + 1);
    }
  public:
    explicit SheetPreview(QSpinBox *selector) : frame(selector) {
        setObjectName("exportSheetPreview");
        setAccessibleName("Spritesheet preview");
        setToolTip("Click a frame to enlarge it. Click again to see the whole sheet.");
        setMinimumSize(100, 96);
        connect(frame, &QSpinBox::valueChanged, this, [this] { update(); });
    }
    void setSheet(const QImage &image, QSize size) {
        sheet = image;
        cell = size;
        update();
    }
};
} // namespace
void Window::exportAnimation(bool as) {
    auto canvas = current(); if (!canvas || !canvas->document->animated()) return;
    if (canvas->hasFloating() && !canvas->commitFloating()) return;
    auto doc = canvas->document; doc->finish(); timeline->playback.stop();
    QString destination = doc->path;
    if (as) {
        destination = QFileDialog::getSaveFileName(this, "Export animation PNG + .png.mcmeta", doc->path, "PNG spritesheets (*.png)");
        if (destination.isEmpty()) return;
    }
    if (!pendingAnimationPairs(destination).isEmpty()) { recoverAnimationExport(destination); return; }
    bool original = false;
    Revision expectedPng, expectedMeta;
    auto readDestination = [&] {
        original = pathIdentity(destination) == pathIdentity(doc->path);
        expectedPng = original ? doc->revision() : Revision::read(destination);
        expectedMeta = original ? doc->mcmetaRevision() : Revision::read(destination + ".mcmeta");
    };
    readDestination();
    QDialog dialog(this);
    dialog.setObjectName("animationExportDialog");
    dialog.setWindowTitle("Export Minecraft Animation");
    dialog.resize(620, 560);
    auto layout = new QVBoxLayout(&dialog);
    auto settings = new QHBoxLayout;
    const int frameCount = int(doc->animationState().frames.size());
    auto columns = new QSpinBox;
    columns->setObjectName("exportColumns");
    columns->setAccessibleName("Spritesheet columns");
    columns->setRange(1, frameCount);
    columns->setKeyboardTracking(false);
    auto target = new QComboBox;
    target->setAccessibleName("Java format profile");
    target->addItems({"1.21.11", "26.1", "26.3"});
    target->setCurrentText(doc->animationState().target);
    settings->addWidget(new QLabel("Columns"));
    settings->addWidget(columns, 1);
    settings->addSpacing(ui::SpaceL);
    settings->addWidget(new QLabel("Java format profile"));
    settings->addWidget(target, 1);
    layout->addLayout(settings);

    auto files = new QGridLayout;
    auto output = [&](int row, const QString &title, const QString &path) {
        auto field = ui::pathField(path);
        field->setReadOnly(true);
        field->setAccessibleName(title + " output path");
        auto size = ui::hint({});
        size->setWordWrap(false);
        files->addWidget(new QLabel(title), row, 0);
        files->addWidget(field, row, 1);
        files->addWidget(size, row, 2, Qt::AlignRight);
        return std::pair{field, size};
    };
    auto [pngField, pngSize] = output(0, "PNG", destination);
    auto [metaField, metaSize] = output(1, "Metadata", destination + ".mcmeta");
    files->setColumnStretch(1, 1);
    layout->addLayout(files);
    auto pages = new QTabWidget;
    pages->setObjectName("animationExportPages");
    auto sheet = new QWidget;
    auto sheetLayout = new QVBoxLayout(sheet);
    auto header = new QHBoxLayout;
    auto summary = ui::sectionTitle({});
    summary->setObjectName("exportSheetSummary");
    summary->setWordWrap(true);
    header->addWidget(summary, 1);
    auto frame = new QSpinBox;
    frame->setObjectName("exportPreviewFrame");
    frame->setAccessibleName("Preview source frame, zero for whole sheet");
    frame->setRange(0, frameCount);
    frame->setSpecialValueText("Whole sheet");
    frame->setPrefix("Frame ");
    frame->setSuffix(QString(" of %1").arg(frameCount));
    header->addWidget(frame);
    sheetLayout->addLayout(header);
    auto preview = new SheetPreview(frame);
    sheetLayout->addWidget(preview, 1);
    pages->addTab(sheet, "Spritesheet");
    auto raw = new ui::JsonEditor;
    raw->setObjectName("exportMetadataPreview");
    raw->setAccessibleName("Generated animation metadata");
    raw->setReadOnly(true);
    raw->setTabChangesFocus(true);
    pages->addTab(raw, "Metadata");
    auto notes = new QPlainTextEdit;
    notes->setReadOnly(true);
    notes->setAccessibleName("Export checks and compatibility notes");
    notes->setTabChangesFocus(true);
    pages->addTab(notes, "Export notes");
    auto content = new QStackedWidget;
    auto blocked = new QWidget;
    blocked->setObjectName("exportPaused");
    auto problem = new QVBoxLayout(blocked);
    problem->addStretch();
    problem->addWidget(ui::emptyState("Export paused", nullptr, "error"));
    auto diagnostics = new QLabel;
    diagnostics->setTextFormat(Qt::PlainText);
    diagnostics->setObjectName("exportDiagnostics");
    diagnostics->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    diagnostics->setProperty("role", "notice");
    diagnostics->setWordWrap(true);
    problem->addWidget(diagnostics);
    problem->addStretch();
    content->addWidget(pages);
    content->addWidget(blocked);
    layout->addWidget(content, 1);
    auto status = new QLabel;
    status->setWordWrap(true);
    layout->addWidget(status);
    auto note = ui::hint("Nova keeps recovery backups. Save the editable source separately to keep your layers.");
    note->setWordWrap(true);
    layout->addWidget(note);
    auto buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    auto browse = buttons->addButton("Change destination…", QDialogButtonBox::ActionRole);
    browse->setObjectName("changeAnimationDestination");
    browse->setAutoDefault(false);
    auto exportButton = buttons->addButton("Export pair", QDialogButtonBox::AcceptRole);
    exportButton->setObjectName("commitAnimationExport");
    ui::setPrimary(exportButton);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    AnimationExport planned;
    quint64 plannedSerial = 0;
    QFutureWatcher<ExportCheck> validation;
    QTimer delay;
    delay.setSingleShot(true);
    // Keep at most one sheet encoder active. Edits made while it runs replace the
    // pending request, and its old result can never enable the export button.
    bool running = false, pending = false;
    auto pause = [&](const QString &reason) {
        exportButton->setEnabled(false);
        content->setCurrentWidget(blocked);
        status->hide();
        diagnostics->setText(reason);
    };
    auto occupied = [&] {
        if (original)
            return false;
        const auto key = pathIdentity(destination);
        const auto &documents = session.all();
        return std::any_of(documents.begin(), documents.end(), [&](const auto &other) {
            return other != doc && pathIdentity(other->path) == key;
        });
    };
    auto validate = [&] {
        if (running)
            return;
        pending = false;
        if (occupied()) {
            pause("This texture is open in another tab. Choose a different destination.");
            return;
        }
        running = true;
        plannedSerial = doc->changeSerial();
        validation.setFuture(QtConcurrent::run(&ioPool, [snapshot = doc->recoverySnapshot(), count = columns->value(),
                                                        version = target->currentText(), destination, expectedPng,
                                                        expectedMeta, original] {
            return checkExport(*snapshot, count, version, destination, expectedPng, expectedMeta, original);
        }));
    };
    auto request = [&] {
        pending = true;
        content->setCurrentWidget(pages);
        exportButton->setEnabled(false);
        frame->setEnabled(false);
        planned = {};
        preview->setSheet({}, {});
        summary->clear();
        raw->clear();
        notes->clear();
        pngSize->clear();
        metaSize->clear();
        diagnostics->clear();
        status->show();
        status->setText("Checking the spritesheet and metadata…");
        delay.start(90);
    };
    connect(&delay, &QTimer::timeout, &dialog, validate);
    connect(&validation, &QFutureWatcherBase::finished, &dialog, [&] {
        running = false;
        if (pending) {
            if (!delay.isActive())
                validate();
            return;
        }
        auto result = validation.result();
        if (!result.error.isEmpty() || plannedSerial != doc->changeSerial()) {
            pause(result.error.isEmpty() ? "Document changed. Reopen Export to refresh the preview." : result.error);
            return;
        }
        planned = std::move(result.plan);
        const auto state = doc->animationState();
        auto details = QString("%1 × %2 px · %3 frames · %4 playback entries")
                           .arg(planned.sheet.width()).arg(planned.sheet.height()).arg(frameCount).arg(state.entries.size());
        const int empty = columns->value() * (planned.sheet.height() / doc->image.height()) - frameCount;
        if (empty)
            details += QString(" · %1 unused %2").arg(empty).arg(empty == 1 ? "cell" : "cells");
        summary->setText(details);
        preview->setSheet(planned.sheet, doc->image.size());
        frame->setEnabled(true);
        raw->setPlainText(QString::fromUtf8(planned.mcmeta));
        notes->setPlainText(QString("Frame size    %1 × %2 px\nDefault duration    %3 ticks (%4 ms)\n\n")
                                .arg(doc->image.width()).arg(doc->image.height()).arg(state.defaultTicks)
                                .arg(qint64(state.defaultTicks) * 50) + planned.diagnostics.join('\n'));
        pngSize->setText(QLocale().formattedDataSize(planned.png.size()));
        metaSize->setText(QLocale().formattedDataSize(planned.mcmeta.size()));
        status->setText(expectedPng.exists && expectedMeta.exists ? "Ready to replace both files."
                        : expectedPng.exists ? "Ready to replace the PNG and create its metadata."
                        : expectedMeta.exists ? "Ready to create the PNG and replace its metadata."
                        : "Ready to create both files.");
        exportButton->setEnabled(true);
    });
    connect(columns, &QSpinBox::valueChanged, &dialog, request);
    connect(target, &QComboBox::currentIndexChanged, &dialog, request);
    connect(browse, &QPushButton::clicked, &dialog, [&] {
        const auto path = QFileDialog::getSaveFileName(&dialog, "Export animation PNG + .png.mcmeta", destination,
                                                      "PNG spritesheets (*.png)");
        if (path.isEmpty() || pathIdentity(path) == pathIdentity(destination))
            return;
        destination = path;
        readDestination();
        pngField->setText(path);
        metaField->setText(path + ".mcmeta");
        request();
    });
    connect(exportButton, &QPushButton::clicked, &dialog, [&] {
        if (!planned.ok() || plannedSerial != doc->changeSerial() || occupied()) {
            pause("The document or destination changed. Review the files and reopen Export.");
            return;
        }
        if (original && !prepareAssetFolder(doc)) return; // a vanilla texture's first export creates its folder
        columns->setEnabled(false);
        target->setEnabled(false);
        buttons->setEnabled(false);
        QProgressDialog progress("Writing guarded PNG + metadata pair…", QString(), 0, 0, &dialog); progress.setWindowModality(Qt::WindowModal); progress.setMinimumDuration(200);
        struct Result { QString error, journal; bool ok = false; Revision png, meta; };
        QFutureWatcher<Result> watcher; QEventLoop wait; connect(&watcher, &QFutureWatcherBase::finished, &wait, &QEventLoop::quit);
        auto png = planned.png, mcmeta = planned.mcmeta;
        watcher.setFuture(QtConcurrent::run(&ioPool, [destination, png, mcmeta, expectedPng, expectedMeta] {
            Result result; result.journal = stageAnimationPair(destination, png, mcmeta, expectedPng, expectedMeta, &result.error);
            if (!result.journal.isEmpty()) result.ok = finishAnimationPair(result.journal, PairAction::Retry, &result.error);
            if (result.ok) { result.png = Revision::read(destination); result.meta = Revision::read(destination + ".mcmeta"); }
            return result;
        }));
        if (!watcher.isFinished()) wait.exec();
        progress.close(); const auto result = watcher.result();
        buttons->setEnabled(true);
        columns->setEnabled(true);
        target->setEnabled(true);
        if (!result.ok) {
            pause(result.error + (result.journal.isEmpty() ? "" : "\nRecovery journal: " + result.journal));
            return;
        }
        if (original) { doc->acceptAnimationExport(result.png, result.meta, plannedSerial == doc->changeSerial()); session.notify(doc); baselineSaved(doc); }
        statusBar()->showMessage("Minecraft animation pair exported · Recoverable backups retained · Save editable source to retain the export baseline", 7000);
        dialog.accept();
    });
    request();
    delay.start(0);
    dialog.exec();
}
void Window::recoverAnimationExport(const QString &requested) {
    auto canvas = current();
    const auto path = requested.isEmpty() ? (canvas ? canvas->document->path : QString{}) : requested;
    if (path.isEmpty()) return;
    auto doc = canvas && pathIdentity(canvas->document->path) == pathIdentity(path) ? canvas->document : nullptr;
    const auto pending = pendingAnimationPairs(path);
    if (pending.isEmpty()) { QMessageBox::information(this, "Export recovery", "No pending export transaction exists for this asset."); return; }
    if (timeline) timeline->playback.stop();
    QDialog dialog(this);
    dialog.setObjectName("animationExportRecovery");
    dialog.setWindowTitle("Recover Interrupted Animation Export");
    dialog.resize(600, 370);
    auto layout = new QVBoxLayout(&dialog);
    auto title = new QLabel(QFileInfo(path).fileName());
    title->setTextFormat(Qt::PlainText);
    title->setFont(ui::font(ui::Type::Heading));
    title->setWordWrap(true);
    layout->addWidget(title);
    auto list = new QListWidget;
    list->setObjectName("animationRecoveryList");
    list->setAccessibleName("Interrupted exports");
    list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list->setTextElideMode(Qt::ElideRight);
    layout->addWidget(list);
    auto journalPath = ui::pathField();
    journalPath->setAccessibleName("Recovery journal path");
    journalPath->setReadOnly(true);
    layout->addWidget(journalPath);
    auto description = ui::hint({});
    description->setObjectName("animationRecoveryDescription");
    description->setTextFormat(Qt::PlainText);
    layout->addWidget(description);
    auto status = new QLabel;
    status->setObjectName("animationRecoveryStatus");
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(status);
    auto buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    auto retry = buttons->addButton("Retry saved pair", QDialogButtonBox::ActionRole);
    auto rollback = buttons->addButton("Roll back pair", QDialogButtonBox::ActionRole);
    retry->setObjectName("retryAnimationExport");
    rollback->setObjectName("rollbackAnimationExport");
    retry->setAutoDefault(false);
    rollback->setAutoDefault(false);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QList<PairStatus> records;
    for (const auto &journal : pending) {
        auto info = inspectAnimationPair(journal);
        if (info.valid && (info.complete || pathIdentity(info.png) != pathIdentity(path)))
            continue;
        const auto stamp = QFileInfo(journal).lastModified().toLocalTime().toString("yyyy-MM-dd  HH:mm:ss");
        const QString stage = !info.valid ? "Cannot read recovery record"
                              : info.state == "rolling_back" ? "Rollback interrupted"
                              : info.state == "png_replaced" ? "PNG written · Metadata pending"
                              : "Ready to write both files";
        auto item = new QListWidgetItem(stamp + "    " + stage, list);
        item->setToolTip(journal);
        records.append(info);
    }
    auto select = [&](int row) {
        const auto info = records.value(row);
        journalPath->setText(info.journal);
        status->setText(info.error);
        retry->setEnabled(info.valid && !info.complete && info.state != "rolling_back");
        rollback->setEnabled(info.valid && !info.complete);
        if (!info.valid || info.complete) {
            description->setText(info.valid ? "This recovery is complete." : "No files will be changed.");
            return;
        }
        const auto retryText = info.state == "rolling_back" ? QString("Finish the interrupted rollback.")
            : QString("Retry writes the saved PNG (%1) and metadata (%2).")
                  .arg(QLocale().formattedDataSize(info.afterPng.size), QLocale().formattedDataSize(info.afterMeta.size));
        QString rollbackText;
        if (info.beforePng.exists && info.beforeMeta.exists)
            rollbackText = "Roll back restores the previous versions of both files.";
        else if (info.beforePng.exists)
            rollbackText = "Roll back restores the original PNG and removes the new metadata from the pack.";
        else if (info.beforeMeta.exists)
            rollbackText = "Roll back restores the original metadata and removes the new PNG from the pack.";
        else
            rollbackText = "Roll back removes both new files from the pack and keeps copies for recovery.";
        description->setText(retryText + ' ' + rollbackText);
    };
    connect(list, &QListWidget::currentRowChanged, &dialog, select);
    if (records.isEmpty())
        return;
    list->setCurrentRow(0);
    auto finish = [&](PairAction action) {
        const int row = list->currentRow();
        const auto record = records.value(row);
        if (!record.valid || record.complete)
            return;
        const auto serial = doc ? doc->changeSerial() : 0;
        const auto snapshot = doc && doc->animated() ? doc->recoverySnapshot() : nullptr;
        list->setEnabled(false);
        buttons->setEnabled(false);
        status->setText("Checking files and recovery copies…");
        struct Result {
            Revision png, meta;
            QString error;
            bool matches = false;
        };
        QFutureWatcher<Result> watcher;
        QEventLoop wait;
        connect(&watcher, &QFutureWatcherBase::finished, &wait, &QEventLoop::quit);
        watcher.setFuture(QtConcurrent::run(&ioPool, [record, action, snapshot] {
            Result result;
            const auto current = inspectAnimationPair(record.journal);
            if (!current.valid || current.png != record.png || current.state != record.state ||
                !current.beforePng.sameContent(record.beforePng) || !current.beforeMeta.sameContent(record.beforeMeta) ||
                !current.afterPng.sameContent(record.afterPng) || !current.afterMeta.sameContent(record.afterMeta)) {
                result.error = "The recovery record changed. Reopen recovery to review it.";
                return result;
            }
            if (!finishAnimationPair(record.journal, action, &result.error))
                return result;
            result.png = Revision::read(record.png);
            result.meta = Revision::read(record.png + ".mcmeta");
            const bool retrying = action == PairAction::Retry;
            if (!result.png.sameContent(retrying ? record.afterPng : record.beforePng) ||
                !result.meta.sameContent(retrying ? record.afterMeta : record.beforeMeta)) {
                result.error = "Files changed after recovery. Review the current versions before exporting again.";
                return result;
            }
            if (snapshot && result.png.exists && result.meta.exists) {
                // Match the recovered layout, including last-row padding. The
                // same animation can be exported in many different grids.
                const int width = QImageReader(record.png, "png").size().width();
                const int frameWidth = snapshot->image.width();
                if (width > 0 && frameWidth > 0 && width % frameWidth == 0) {
                    const auto plan = planAnimationExport(*snapshot, width / frameWidth);
                    result.matches = plan.ok() && QCryptographicHash::hash(plan.png, QCryptographicHash::Sha256) == result.png.hash &&
                                     QCryptographicHash::hash(plan.mcmeta, QCryptographicHash::Sha256) == result.meta.hash;
                }
            }
            return result;
        }));
        if (!watcher.isFinished())
            wait.exec(QEventLoop::ExcludeUserInputEvents);
        buttons->setEnabled(true);
        list->setEnabled(true);
        const auto result = watcher.result();
        if (!result.error.isEmpty()) {
            select(row);
            status->setText(result.error);
            return;
        }
        if (snapshot && session.owns(doc)) {
            doc->acceptAnimationExport(result.png, result.meta, result.matches && serial == doc->changeSerial());
            session.notify(doc);
        }
        auto &completed = records[row];
        completed.complete = true;
        const bool retried = action == PairAction::Retry;
        list->item(row)->setText(list->item(row)->text().section("    ", 0, 0) +
                                 (retried ? "    Export recovered" : "    Rollback complete"));
        completed.error = retried ? "Saved pair recovered." : "Original files restored.";
        if (snapshot)
            completed.error += " Save the editable document to keep the updated file information.";
        select(row);
    };
    connect(retry, &QPushButton::clicked, &dialog, [&] { finish(PairAction::Retry); });
    connect(rollback, &QPushButton::clicked, &dialog, [&] { finish(PairAction::Rollback); });
    dialog.exec();
}
} // namespace nova
