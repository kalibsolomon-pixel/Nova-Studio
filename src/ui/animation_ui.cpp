// SPDX-License-Identifier: GPL-3.0-or-later
#include "window.h"
#include "animation_export.h"
#include "theme.h"
#include "jsoneditor.h"
#include "timeline.h"
#include "opdialog.h"
#include "minecraft_animation.h"
#include <QtConcurrent>
#include <QtWidgets>
#include <algorithm>
namespace nova {
void Window::buildAnimation(QMenu *view) {
    // Cheap placeholder lets QMainWindow restore placement before lazy panel creation.
    animationDock = new QDockWidget("Animation", this); animationDock->setObjectName("animationDock");
    addDockWidget(Qt::BottomDockWidgetArea, animationDock); animationDock->hide();
    view->addAction(animationDock->toggleViewAction());
    connect(animationDock, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        if (visible) ensureTimeline();
        if (!animationSyncing && current() && current()->document->animated()) preferences.timelineVisible = visible;
    });
    auto menu = menuBar()->addMenu("&Animation"); menu->setObjectName("animationMenu");
    auto add = [this, menu](const QString &text, const QString &name, const QString &shortcut, std::function<void()> callback) {
        auto action = menu->addAction(text); action->setObjectName(name);
        if (!shortcut.isEmpty()) action->setShortcut(QKeySequence(shortcut));
        connect(action, &QAction::triggered, this, callback); return action;
    };
    add("New Animated Texture…", "newAnimation", "Ctrl+Alt+N", [this] { newAnimation(); });
    add("Convert Current Texture to Animation", "convertAnimation", {}, [this] {
        if (!current()) return;
        auto state = current()->document->animationState(); state.enabled = true; QString error;
        if (!session.animationEdit(current()->document, state, "Convert to Animation", &error)) QMessageBox::warning(this, "Animation", error);
    });
    add("Import Minecraft Animation…", "importAnimation", {}, [this] {
        auto file = QFileDialog::getOpenFileName(this, "Open Minecraft PNG + .png.mcmeta", project, "PNG spritesheets (*.png)");
        if (!file.isEmpty()) openTexture(file);
    });
    menu->addSeparator();
    add("Play / Pause", "playAnimation", "Ctrl+Return", [this] {
        if (!current() || !current()->document->animated()) return;
        ensureTimeline();
        if (timeline->playback.playing()) timeline->playback.pause(); else { current()->commitFloating(); current()->document->finish(); timeline->playback.play(); }
    });
    add("Stop", "stopAnimation", {}, [this] { if (timeline) timeline->playback.stop(); });
    for (int delta : {-1, 1}) add(delta < 0 ? "Previous Frame" : "Next Frame", delta < 0 ? "previousFrame" : "nextFrame",
                                  delta < 0 ? "Alt+Left" : "Alt+Right", [this, delta] { if (timeline) timeline->navigate(delta); });
    add("First Frame", "firstFrame", "Alt+Home", [this] { if (timeline) timeline->navigate(0, true); });
    add("Last Frame", "lastFrame", "Alt+End", [this] { if (timeline) timeline->navigate(-1, true); });
    add("Add Blank Frame", "addAnimationFrame", "Ctrl+Alt+Insert", [this] { if (timeline) timeline->frameCommand(FrameCommand::Add); });
    add("Duplicate Frame", "duplicateAnimationFrame", "Ctrl+Alt+D", [this] { if (timeline) timeline->frameCommand(FrameCommand::Duplicate); });
    add("Toggle Onion Skin", "toggleOnion", "Alt+O", [this] { if (timeline) if (auto box = timeline->findChild<QCheckBox *>("onionEnabled")) box->toggle(); });
    menu->addSeparator();
    add("Animation Properties / Metadata…", "animationMetadata", {}, [this] { animationProperties(); });
    add("Process Frames…", "animationScope", {}, [this] { processAnimationFrames(); });
    add("Export Minecraft Animation…", "exportAnimation", {}, [this] { exportAnimation(); });
    add("Recover Interrupted Export…", "recoverAnimationExport", {}, [this] { recoverAnimationExport(); });
    add("Animation Resource Limits…", "animationLimits", {}, [this] {
        if (!current() || !current()->document->animated()) return;
        auto doc = current()->document; auto limits = doc->frameLimits();
        QDialog dialog(this); dialog.setWindowTitle("Current Animation Resource Limits"); auto form = new QFormLayout(&dialog);
        auto spin = [&](const QString &label, int value, int min, int max) { auto box = new QSpinBox; box->setRange(min, max); box->setValue(value); form->addRow(label, box); return box; };
        auto frames = spin("Source frames", limits.sourceFrames, 1, 4096), entries = spin("Playback entries", limits.playbackEntries, 1, 65536);
        auto decoded = spin("Decoded pixels (MiB)", int(limits.decodedBytes / 1048576), 1, 128);
        auto composites = spin("Frame composites cache (MiB)", int(limits.cacheBytes / 1048576), 0, 64);
        auto encoded = spin("Native/recovery payload (MiB)", int(limits.serializedBytes / 1048576), 1, 120);
        auto thumbs = spin("Timeline thumbnails (MiB)", 8, 0, 64);
        auto note = new QLabel("Limits apply to this open document. Undo history limits are in Edit › Preferences. Decoded pixels include all layer buffers and one composite; memory sharing does not bypass admission limits."); note->setWordWrap(true); form->addRow(note);
        auto buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel); form->addRow(buttons);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
            limits.sourceFrames = frames->value(); limits.playbackEntries = entries->value();
            limits.decodedBytes = qint64(decoded->value()) * 1048576; limits.cacheBytes = qint64(composites->value()) * 1048576;
            limits.serializedBytes = qint64(encoded->value()) * 1048576; QString error;
            if (!doc->setAnimationLimits(limits, &error)) { QMessageBox::warning(&dialog, "Resource limits", error); return; }
            timeline->setThumbnailBudget(thumbs->value() * 1048576); dialog.accept();
        }); dialog.exec();
    });
    add("Export Active Frame as Static PNG…", "flattenAnimation", {}, [this] {
        if (!current() || !current()->document->animated()) return;
        auto target = QFileDialog::getSaveFileName(this, "Flatten active frame to static PNG", {}, "PNG (*.png)");
        if (target.isEmpty()) return;
        if (pathIdentity(target) == pathIdentity(current()->document->path) || QFileInfo::exists(target + ".mcmeta")) {
            QMessageBox::warning(this, "Static export", "Choose a separate path without animation metadata."); return;
        }
        auto expected = Revision::read(target); QByteArray bytes; QBuffer buffer(&bytes); buffer.open(QIODevice::WriteOnly);
        current()->document->image.save(&buffer, "PNG"); QString error;
        if (!atomicWrite(target, bytes, expected, &error)) QMessageBox::warning(this, "Static export", error);
    });
    connect(qApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
        if (timeline && state != Qt::ApplicationActive) timeline->playback.pause();
    });
}
void Window::ensureTimeline() {
    if (timeline) return;
    timeline = new TimelinePanel(&session); animationDock->setWidget(timeline);
    timeline->setMetrics(&metrics);
    connect(timeline, &TimelinePanel::failure, this, [this](const QString &error) { QMessageBox::warning(this, "Animation", error); });
    connect(timeline, &TimelinePanel::beforeContextChange, this, [this] {
        if (auto canvas = current()) { canvas->commitFloating(); canvas->document->finish(); canvas->cancelInteraction(); canvas->clearExternalPreview(); }
    });
    connect(timeline, &TimelinePanel::propertiesRequested, this, &Window::animationProperties);
    connect(timeline, &TimelinePanel::scopeOperationRequested, this, [this] { processAnimationFrames(); });
    connect(&timeline->playback, &PlaybackController::displayed, this, [this](const QImage &image, int) {
        if (auto canvas = current()) { canvas->setPlaybackPreview(image); cube->setPlaybackPreview(image); }
        previewDock->setWindowTitle("3D Preview · Playing");
    });
    connect(&timeline->playback, &PlaybackController::stopped, this, [this] {
        for (int i = 0; i < tabs->count(); ++i)
            if (auto canvas = dynamic_cast<Canvas *>(tabs->widget(i)))
                canvas->setPlaybackPreview({});
        cube->setPlaybackPreview({});
        if (previewDock) previewDock->setWindowTitle("3D Preview");
    });
    connect(timeline, &TimelinePanel::onionChanged, this, [this](bool enabled, int previous, int next, int opacity, bool tint) {
        if (auto canvas = current()) { canvas->onion = {enabled, previous, next, opacity, tint}; canvas->update(); }
    });
    if (current()) timeline->setDocument(current()->document);
    timeline->setViewSettings(QJsonDocument::fromJson(preferences.animationView).object());
    if (preferences.animationView.isEmpty()) QTimer::singleShot(0, this, [this] {
        if (animationDock->isVisible()) { resizeDocks({animationDock, previewDock}, {900, 300}, Qt::Horizontal); resizeDocks({animationDock}, {animationDock->minimumSizeHint().height()}, Qt::Vertical); }
    });
}
void Window::animationRefresh() {
    QScopedValueRollback<bool> syncing(animationSyncing, true);
    auto canvas = current();
    const bool enabled = canvas && canvas->document->animated();
    setCorner(Qt::BottomLeftCorner, enabled ? Qt::BottomDockWidgetArea : Qt::LeftDockWidgetArea);
    setCorner(Qt::BottomRightCorner, enabled ? Qt::BottomDockWidgetArea : Qt::RightDockWidgetArea);
    if (enabled) {
        ensureTimeline(); timeline->setDocument(canvas->document); animationDock->setVisible(preferences.timelineVisible);
        const auto view = timeline->viewSettings();
        canvas->onion = {view["onionEnabled"].toBool(), view["onionPrevious"].toInt(1), view["onionNext"].toInt(1), view["onionOpacity"].toInt(25), view["onionTint"].toBool(true)};
    }
    else { if (timeline) timeline->setDocument({}); animationDock->hide(); }
}
void Window::newAnimation() {
    if (project.isEmpty()) {
        QMessageBox::information(this, "New animation", "Open or create a resource pack first.");
        return;
    }
    const QDir root(project);
    auto textureFolder = [root](const QString &folder) {
        return folder.startsWith("assets/") && (folder + '/').contains("/textures/") &&
               QFileInfo(root.filePath(folder)).isDir();
    };
    QString folder = nav.directory;
    if (!textureFolder(folder) && current())
        folder = root.relativeFilePath(QFileInfo(current()->document->path).absolutePath());
    if (!textureFolder(folder)) {
        folder.clear();
        const auto namespaces = QDir(root.filePath("assets")).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
        for (const auto &ns : namespaces) {
            const auto textures = "assets/" + ns + "/textures";
            if (textureFolder(textures)) {
                folder = textureFolder(textures + "/block") ? textures + "/block" : textures;
                break;
            }
        }
    }
    const QString suggested = folder.isEmpty() ? "animation.png" : folder + "/animation.png";
    QDialog dialog(this);
    dialog.setObjectName("newAnimationDialog");
    dialog.setWindowTitle("New Animated Texture");
    auto layout = new QVBoxLayout(&dialog);
    layout->addWidget(ui::sectionTitle("Texture in this pack"));
    auto path = ui::pathField(suggested);
    path->setObjectName("newAnimationPath");
    path->setAccessibleName("Animation PNG path in this pack");
    auto browse = new QPushButton("Browse…");
    browse->setAutoDefault(false);
    auto row = new QHBoxLayout;
    row->addWidget(path, 1);
    row->addWidget(browse);
    layout->addLayout(row);
    auto target = [path, root] {
        auto file = QDir::fromNativeSeparators(path->text().trimmed());
        if (!file.isEmpty() && QFileInfo(file).suffix().isEmpty())
            file += ".png";
        return QDir::cleanPath(root.absoluteFilePath(file));
    };
    connect(browse, &QPushButton::clicked, &dialog, [&] {
        const auto file = QFileDialog::getSaveFileName(&dialog, "Choose an unused texture path", target(), "PNG (*.png)");
        if (!file.isEmpty())
            path->setText(root.relativeFilePath(file));
    });
    layout->addWidget(ui::sectionTitle("Frames"));
    auto fields = new QFormLayout;
    auto spin = [](const QString &name, const QString &label, int maximum, int value) {
        auto field = new QSpinBox;
        field->setObjectName(name);
        field->setAccessibleName(label);
        field->setRange(1, maximum);
        field->setValue(value);
        return field;
    };
    auto width = spin("newFrameWidth", "Frame width", Document::MaxDimension, 16);
    auto height = spin("newFrameHeight", "Frame height", Document::MaxDimension, 16);
    auto size = new QHBoxLayout;
    width->setSuffix(" px");
    height->setSuffix(" px");
    size->addWidget(width, 1);
    size->addWidget(new QLabel("×"));
    size->addWidget(height, 1);
    fields->addRow("Frame size", size);
    auto frames = spin("newFrameCount", "Starting frames", AnimationLimits{}.sourceFrames, 1);
    fields->addRow("Starting frames", frames);
    auto ticks = spin("newFrameTicks", "Ticks per frame", INT_MAX, 1);
    fields->addRow("Ticks per frame", ticks);
    auto interpolate = new QCheckBox("Interpolate between frames");
    interpolate->setObjectName("newFrameInterpolate");
    fields->addRow(interpolate);
    layout->addLayout(fields);
    auto summary = new QLabel;
    summary->setObjectName("newAnimationSummary");
    summary->setProperty("role", "strong");
    summary->setWordWrap(true);
    layout->addWidget(summary);
    layout->addWidget(ui::hint("Frames start transparent. Save to write the PNG and animation metadata to your pack."));
    auto problem = new QLabel;
    problem->setObjectName("newAnimationError");
    problem->setProperty("role", "warning");
    problem->setWordWrap(true);
    layout->addWidget(problem);
    auto buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    auto create = buttons->button(QDialogButtonBox::Ok);
    create->setText("Create");
    layout->addWidget(buttons);
    auto warn = [=](const QString &message) {
        problem->setText(message);
        problem->setVisible(!message.isEmpty());
        create->setEnabled(message.isEmpty());
    };
    auto update = [=] {
        const qint64 count = frames->value();
        const qint64 sheetHeight = height->value() * count;
        const qint64 bytes = qint64(width->value()) * height->value() * 4 * (count + 1);
        summary->setText(QString("%1 total · %2 × %3 px PNG").arg(animationDurationText(count * ticks->value()))
                             .arg(width->value()).arg(sheetHeight));
        if (bytes > AnimationLimits{}.decodedBytes)
            warn("These frames exceed 128 MiB. Reduce the size or frame count.");
        else if (sheetHeight > 32768)
            warn("The PNG would be taller than 32,768 pixels. Reduce the frame height or count.");
        else if (path->text().trimmed().isEmpty())
            warn("Choose a name for the texture.");
        else
            warn({});
    };
    for (auto field : {width, height, frames, ticks})
        connect(field, &QSpinBox::valueChanged, &dialog, update);
    connect(path, &QLineEdit::textChanged, &dialog, update);
    std::shared_ptr<Document> draft;
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const auto file = target();
        const auto native = nativeDocumentPath(project, file);
        if (native.isEmpty() || !validAnimationDestination(file))
            return warn("Choose a valid PNG name in an existing folder inside this pack.");
        if (QFileInfo::exists(file) || QFileInfo::exists(file + ".mcmeta") || QFileInfo::exists(native) ||
            !pendingAnimationPairs(file).isEmpty())
            return warn("A texture, animation or editable document already uses this path. Choose another name.");
        for (const auto &doc : session.all())
            if (pathIdentity(doc->path) == pathIdentity(file))
                return warn("This texture is already open. Choose a different name.");
        QImage image(width->value(), height->value(), QImage::Format_RGBA8888);
        image.fill(Qt::transparent);
        QString error;
        draft = DocumentSession::newRaster(file, image, "Background", frames->value(), ticks->value(),
                                            interpolate->isChecked(), &error);
        if (!draft)
            return warn(error);
        if (!session.adopt(draft))
            return warn("The session has reached its document or pixel limit. Close a texture and try again.");
        dialog.accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    update();
    dialog.resize(460, dialog.sizeHint().height());
    path->setSelection(suggested.lastIndexOf('/') + 1, QFileInfo(suggested).completeBaseName().size());
    if (dialog.exec() == QDialog::Accepted && draft)
        showTextureDocument(draft);
}
void Window::saveAnimationNative() {
    auto canvas = current(); if (!canvas || !canvas->document->animated()) return;
    if (canvas->hasFloating() && !canvas->commitFloating()) return;
    auto doc = canvas->document; doc->finish();
    if (timeline) timeline->playback.stop();
    const auto serial = doc->changeSerial(); auto snapshot = doc->recoverySnapshot();
    const auto root = project.isEmpty() ? QFileInfo(doc->path).absolutePath() : project;
    QProgressDialog progress("Saving editable animation…", QString(), 0, 0, this); progress.setWindowModality(Qt::WindowModal); progress.setMinimumDuration(200);
    QFutureWatcher<QString> watcher; QEventLoop wait;
    connect(&watcher, &QFutureWatcherBase::finished, &wait, &QEventLoop::quit);
    watcher.setFuture(QtConcurrent::run(&ioPool, [snapshot, root] { QString error; snapshot->saveNative(root, &error); return error; }));
    if (!watcher.isFinished()) wait.exec();
    progress.close();
    if (!watcher.result().isEmpty()) QMessageBox::warning(this, "Editable animation save failed", watcher.result());
    else {
        doc->acceptNativeSave(*snapshot, serial);
        if (!doc->modified()) recovery->remove(doc->id());
        statusBar()->showMessage("Editable animation saved · Export Minecraft Animation to update the game files", 5000);
    }
    session.notify(doc);
}
void Window::animationProperties() {
    auto canvas = current();
    if (!canvas || !canvas->document->animated())
        return;
    if (timeline)
        timeline->playback.stop();
    const auto doc = canvas->document;
    doc->finish();
    const auto serial = doc->changeSerial();
    auto draft = doc->animationState();
    const auto initial = minecraftAnimationMetadata(draft, doc->image.size());
    const auto profile = draft.target;
    // The metadata editor uses the same frame order as the default one-column
    // export. No compositing, PNG encoding or new frame IDs are needed.
    const QSize sheet(doc->image.width(), doc->image.height() * int(draft.frames.size()));
    QDialog dialog(this);
    dialog.setObjectName("animationPropertiesDialog");
    dialog.setWindowTitle("Animation Properties");
    dialog.resize(610, 530);
    auto layout = new QVBoxLayout(&dialog);
    auto form = new QFormLayout;
    auto ticks = new QSpinBox;
    ticks->setObjectName("animationDefaultTicks");
    ticks->setAccessibleName("Default duration in ticks");
    ticks->setRange(1, INT_MAX);
    ticks->setKeyboardTracking(false);
    auto interpolate = new QCheckBox("Blend between frames at game ticks");
    interpolate->setObjectName("animationInterpolate");
    auto target = new QComboBox;
    target->setObjectName("animationProfile");
    target->setAccessibleName("Java format profile");
    target->addItems({"1.21.11", "26.1", "26.3"});
    target->setCurrentText(profile);
    form->addRow("Default ticks (50 ms each)", ticks);
    form->addRow("Interpolation", interpolate);
    form->addRow("Java format profile", target);
    layout->addLayout(form);
    auto header = new QHBoxLayout;
    header->addWidget(ui::sectionTitle("Animation metadata"));
    header->addStretch();
    auto reset = new QPushButton("Revert changes");
    reset->setAutoDefault(false);
    reset->setObjectName("revertAnimationMetadata");
    header->addWidget(reset);
    layout->addLayout(header);
    auto raw = new ui::JsonEditor;
    raw->setObjectName("animationRawMetadata");
    raw->setAccessibleName("Animation metadata JSON");
    raw->setTabChangesFocus(true);
    layout->addWidget(raw, 1);
    auto summary = new QLabel;
    summary->setObjectName("animationTimingSummary");
    summary->setWordWrap(true);
    layout->addWidget(summary);
    auto problem = new QLabel;
    problem->setObjectName("animationMetadataError");
    problem->setTextFormat(Qt::PlainText);
    problem->setProperty("role", "warning");
    problem->setWordWrap(true);
    layout->addWidget(problem);
    auto buttons = new QDialogButtonBox(QDialogButtonBox::Apply | QDialogButtonBox::Cancel);
    auto apply = buttons->button(QDialogButtonBox::Apply);
    ui::setPrimary(apply);
    layout->addWidget(buttons);
    auto report = [&](const QString &error) {
        problem->setText(error);
        problem->setVisible(!error.isEmpty());
        summary->setVisible(error.isEmpty());
        apply->setEnabled(error.isEmpty());
        ticks->setEnabled(error.isEmpty());
        interpolate->setEnabled(error.isEmpty());
    };
    auto read = [&] {
        const auto bytes = raw->sourceText().toUtf8();
        raw->markLine(0);
        if (bytes.size() > 512 * 1024) {
            report("Metadata exceeds 512 KiB.");
            return;
        }
        QJsonParseError parse;
        const auto json = QJsonDocument::fromJson(bytes, &parse);
        if (parse.error != QJsonParseError::NoError) {
            const int line = bytes.left(parse.offset).count('\n') + 1;
            raw->markLine(line);
            report(QString("Line %1 · %2").arg(line).arg(parse.errorString()));
            return;
        }
        QString error;
        if (!applyAnimationMetadata(draft, sheet, json.object(), &error, doc->frameLimits())) {
            report(error);
            return;
        }
        const QSignalBlocker blockTicks(ticks), blockInterpolation(interpolate);
        ticks->setValue(draft.defaultTicks);
        interpolate->setChecked(draft.interpolate);
        qint64 total = 0;
        for (const auto &entry : draft.entries)
            total += entry.ticks ? entry.ticks : draft.defaultTicks;
        summary->setText(QString("%1 source frames · %2 playback entries · Default %3 · Total %4")
                             .arg(draft.frames.size()).arg(draft.entries.size())
                             .arg(animationDurationText(draft.defaultTicks), animationDurationText(total)));
        report({});
    };
    auto write = [&](const QJsonObject &json) {
        // Replace the text in a single undoable operation, leaving the dialog
        // independent of the document's own undo stack until Apply.
        const int scroll = raw->verticalScrollBar()->value();
        QTextCursor cursor(raw->document());
        cursor.select(QTextCursor::Document);
        cursor.insertText(QString::fromUtf8(QJsonDocument(json).toJson()));
        raw->verticalScrollBar()->setValue(scroll);
    };
    auto updateTiming = [&] {
        auto json = draft.metadata;
        auto animation = json["animation"].toObject();
        animation["frametime"] = ticks->value();
        animation["interpolate"] = interpolate->isChecked();
        json["animation"] = animation;
        write(json);
    };
    connect(raw, &QPlainTextEdit::textChanged, &dialog, read);
    connect(ticks, &QSpinBox::valueChanged, &dialog, updateTiming);
    connect(interpolate, &QCheckBox::toggled, &dialog, updateTiming);
    connect(reset, &QPushButton::clicked, &dialog, [&] {
        target->setCurrentText(profile);
        write(initial);
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(apply, &QPushButton::clicked, &dialog, [&] {
        if (serial != doc->changeSerial()) {
            report("This animation changed. Reopen Animation Properties to edit the current version.");
            return;
        }
        draft.target = target->currentText();
        QString error;
        if ((draft.metadata != initial || draft.target != profile) &&
            !session.animationEdit(doc, draft, "Animation Properties", &error)) {
            report(error.isEmpty() ? "Could not apply animation properties." : error);
            return;
        }
        dialog.accept();
    });
    raw->setPlainText(QString::fromUtf8(QJsonDocument(initial).toJson()));
    dialog.exec();
}
void Window::processAnimationFrames(const QString &operation) {
    auto canvas = current(); if (!canvas || !canvas->document->animated()) return;
    auto doc = canvas->document; timeline->playback.stop(); canvas->commitFloating(); doc->finish();
    QDialog dialog(this); dialog.setWindowTitle("Process Animation Frames"); dialog.setObjectName("animationScopeDialog"); dialog.resize(540, 520);
    auto layout = new QVBoxLayout(&dialog); auto scope = new QComboBox; scope->addItems({"Active source frame", "Selected source frames", "All source frames"}); scope->setObjectName("frameOperationScope"); layout->addWidget(scope);
    auto operations = new QComboBox;
    for (const auto &op : ops::registry()) operations->addItem(op.name, op.id);
    if (!operation.isEmpty()) { operations->setCurrentIndex(operations->findData(operation)); if (ops::find(operation)->changesSize) scope->setCurrentIndex(2); }
    layout->addWidget(operations); auto params = new ParamEditor; layout->addWidget(params);
    params->setOperation(operations->currentData().toString());
    connect(operations, &QComboBox::currentIndexChanged, &dialog, [=](int) { params->setOperation(operations->currentData().toString()); });
    auto note = new QLabel("Operations use each frame's active layer. Resizing requires all frames and processes every layer. A shared procedural seed is used for every frame."); note->setWordWrap(true); layout->addWidget(note);
    auto preview = new QLabel("Preview before applying"); preview->setAlignment(Qt::AlignCenter); layout->addWidget(preview, 1);
    auto status = new QLabel; status->setWordWrap(true); layout->addWidget(status);
    auto buttons = new QDialogButtonBox(QDialogButtonBox::Cancel); auto dryRun = buttons->addButton("Preview", QDialogButtonBox::ActionRole);
    auto apply = buttons->addButton("Apply", QDialogButtonBox::AcceptRole); apply->setEnabled(false); layout->addWidget(buttons);
    std::shared_ptr<Document> prepared; quint64 serial = 0; std::shared_ptr<std::atomic_bool> canceled;
    auto invalidate = [&] { apply->setEnabled(false); prepared.reset(); if (canceled) canceled->store(true); };
    connect(scope, &QComboBox::currentIndexChanged, &dialog, invalidate); connect(params, &ParamEditor::edited, &dialog, invalidate);
    connect(operations, &QComboBox::currentIndexChanged, &dialog, invalidate);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(dryRun, &QPushButton::clicked, &dialog, [&] {
        std::vector<QUuid> ids;
        if (scope->currentIndex() == 0) ids = {doc->activeFrame()};
        else if (scope->currentIndex() == 1) ids = timeline->selectedFrames();
        else for (const auto &frame : doc->animationState().frames) ids.push_back(frame.id);
        auto snapshot = doc->recoverySnapshot(); serial = doc->changeSerial();
        if (scope->currentIndex() == 0 && doc->hasSelection()) snapshot->setSelection(doc->selection());
        const ops::Spec spec{operations->currentData().toString(), params->params()};
        canceled = std::make_shared<std::atomic_bool>(false); const auto cancelFlag = canceled;
        QProgressDialog progress("Preparing frame preview…", "Cancel", 0, 0, &dialog); progress.setWindowModality(Qt::WindowModal);
        QFutureWatcher<QString> watcher; QEventLoop wait;
        connect(&watcher, &QFutureWatcherBase::finished, &wait, &QEventLoop::quit);
        connect(&progress, &QProgressDialog::canceled, &dialog, [cancelFlag] { cancelFlag->store(true); });
        watcher.setFuture(QtConcurrent::run([snapshot, ids, spec, cancelFlag] {
            ops::Context context; context.cancel = cancelFlag.get(); QString error;
            snapshot->applyFrames(ids, spec, &error, &context); return error;
        }));
        if (!watcher.isFinished()) wait.exec();
        progress.reset();
        if (!watcher.result().isEmpty() || canceled->load() || serial != doc->changeSerial()) {
            status->setText(watcher.result().isEmpty() ? "Canceled or stale preview" : watcher.result()); return;
        }
        prepared = snapshot; preview->setPixmap(QPixmap::fromImage(snapshot->image.scaled(192, 192, Qt::KeepAspectRatio, Qt::FastTransformation)));
        if (!snapshot->canUndo()) {
            status->setText("This operation exceeds the current history budget. Increase Edit › Preferences › Undo history or process fewer source frames, then preview again.");
            apply->setEnabled(false);
        } else {
            status->setText(QString("%1 source frames prepared; one undo action").arg(ids.size())); apply->setEnabled(true);
        }
    });
    connect(apply, &QPushButton::clicked, &dialog, [&] {
        QString error;
        if (!prepared || serial != doc->changeSerial()) { status->setText("Preview is stale; preview again."); return; }
        if (!session.animationEdit(doc, prepared->animationState(), "Process Animation Frames", &error)) { status->setText(error); return; }
        dialog.accept();
    });
    dialog.exec(); if (canceled) canceled->store(true);
}
} // namespace nova
