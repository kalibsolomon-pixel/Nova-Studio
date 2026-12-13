// SPDX-License-Identifier: GPL-3.0-or-later
#include "window.h"
#include "timeline.h"
#include "minecraft_animation.h"
#include "animation_export.h"
#include "theme.h"
#include <QTemporaryDir>
#include <QtTest>
#include <QtWidgets>
#include <qpa/qwindowsysteminterface.h>
using namespace nova;
class AnimationGuiTest : public QObject {
    Q_OBJECT
    QTemporaryDir temporary;
    QString evidence;
    void capture(QWidget &widget, const QString &name) {
        QTest::qWait(90); QVERIFY(widget.grab().save(evidence + '/' + name + ".png"));
    }
    void trigger(Window &window, const char *name) {
        auto action = window.findChild<QAction *>(name); QVERIFY(action); action->trigger();
    }
    void button(Window &window, const char *name) {
        auto widget = window.findChild<QAbstractButton *>(name); QVERIFY(widget); QVERIFY(widget->isEnabled()); QTest::mouseClick(widget, Qt::LeftButton);
    }
    void modal(const QString &name, std::function<void(QDialog *)> body) {
        auto timer = new QTimer(this); timer->setInterval(20); auto elapsed = std::make_shared<QElapsedTimer>(); elapsed->start();
        connect(timer, &QTimer::timeout, this, [=] {
            auto dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (dialog && dialog->objectName() == name) { timer->stop(); timer->deleteLater(); body(dialog); if (dialog->isVisible()) dialog->reject(); }
            else if (elapsed->elapsed() > 15000) { timer->stop(); timer->deleteLater(); QFAIL("Expected animation modal did not appear"); }
        }); timer->start();
    }
  private slots:
    void newAnimationPreviewsAndSavesIndependentFrames() {
        evidence = qEnvironmentVariable("NOVA_C4_EVIDENCE_DIR", temporary.filePath("new-evidence"));
        QVERIFY(QDir().mkpath(evidence));
        const auto root = temporary.filePath("New Animation Pack");
        const QString folder = "assets/nova/textures/block/";
        QVERIFY(QDir().mkpath(root + '/' + folder));
        QImage seed(16, 16, QImage::Format_RGBA8888);
        seed.fill(Qt::red);
        QVERIFY(savePng(root + '/' + folder + "seed.png", seed));
        qApp->setProperty("settingsFile", temporary.filePath("new-animation/studio.ini"));
        QElapsedTimer started;
        started.start();
        Window window(root, {}, started);
        window.show();
        QTRY_VERIFY(window.activeCanvas());
        const auto before = window.activeCanvas()->document;
        const auto target = root + '/' + folder + "ripple.png";
        QFile orphan(root + '/' + folder + "orphan.png.mcmeta");
        QVERIFY(orphan.open(QIODevice::WriteOnly));
        QVERIFY(orphan.write(R"({"animation":{"frametime":4}})") > 0);
        orphan.close();
        auto native = std::make_shared<Document>(root + '/' + folder + "editable.png", seed);
        QVERIFY(native->convertToAnimation());
        QVERIFY(native->saveNative(root));
        modal("newAnimationDialog", [&](QDialog *dialog) {
            auto path = dialog->findChild<QLineEdit *>("newAnimationPath");
            QVERIFY(path->text().startsWith(folder));
            path->setText(folder + "ripple");
            dialog->reject();
        });
        trigger(window, "newAnimation");
        QCOMPARE(window.activeCanvas()->document, before);
        QCOMPARE(window.documents().all().size(), size_t(1));
        QVERIFY(!QFileInfo::exists(target));
        modal("newAnimationDialog", [&](QDialog *dialog) {
            auto path = dialog->findChild<QLineEdit *>("newAnimationPath");
            auto create = dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok);
            auto error = dialog->findChild<QLabel *>("newAnimationError");
            auto summary = dialog->findChild<QLabel *>("newAnimationSummary");
            auto width = dialog->findChild<QSpinBox *>("newFrameWidth");
            auto height = dialog->findChild<QSpinBox *>("newFrameHeight");
            auto count = dialog->findChild<QSpinBox *>("newFrameCount");
            auto ticks = dialog->findChild<QSpinBox *>("newFrameTicks");
            QVERIFY(path && create && error && summary && width && height && count && ticks);
            QCOMPARE(count->value(), 1);
            path->setText(folder + "seed.png");
            create->click();
            QVERIFY(error->isVisible() && dialog->isVisible());
            path->setText("../outside.png");
            create->click();
            QVERIFY(error->isVisible() && dialog->isVisible());
            for (auto file : {"orphan.png", "editable.png", "CON.png"}) {
                path->setText(folder + file);
                QVERIFY(create->isEnabled());
                create->click();
                QVERIFY(error->isVisible() && dialog->isVisible());
            }
            path->setText(folder + "ripple");
            count->setValue(16);
            QCOMPARE(count->value(), 16);
            QVERIFY(create->isEnabled());
            width->setValue(4096);
            height->setValue(4096);
            QVERIFY(!create->isEnabled());
            QVERIFY(error->text().contains("MiB"));
            width->setValue(32);
            QVERIFY(!create->isEnabled());
            QVERIFY(error->text().contains("32,768"));
            height->setValue(16);
            count->setValue(4);
            ticks->setValue(3);
            dialog->findChild<QCheckBox *>("newFrameInterpolate")->setChecked(true);
            QVERIFY(create->isEnabled());
            QCOMPARE(summary->text(), "600 ms total · 32 × 64 px PNG");
            capture(*dialog, "animation-new");
            create->click();
        });
        trigger(window, "newAnimation");
        auto doc = window.activeCanvas()->document;
        QVERIFY(doc != before && doc->animated() && doc->modified());
        QCOMPARE(doc->path, target);
        QVERIFY(!QFileInfo::exists(target));
        QVERIFY(!QFileInfo::exists(target + ".mcmeta"));
        QVERIFY(!QFileInfo::exists(nativeDocumentPath(root, target)));
        const auto state = doc->animationState();
        QCOMPARE(state.frames.size(), size_t(4));
        QCOMPARE(state.entries.size(), size_t(4));
        QCOMPARE(state.defaultTicks, 3);
        QVERIFY(state.interpolate);
        QVERIFY(!doc->canUndo());
        QVERIFY(window.documents().paint(doc, doc->activeLayer(), {2, 3}, {2, 3}, qRgb(90, 80, 70), true));
        QCOMPARE(doc->frameComposite(state.frames[1].id).pixelColor(2, 3), QColor(Qt::transparent));
        trigger(window, "saveCommand");
        QTRY_VERIFY(!doc->modified());
        QVERIFY(QFileInfo::exists(nativeDocumentPath(root, target)));
        QCOMPARE(QImage(target).size(), QSize(32, 64));
        auto saved = openMinecraftAnimation(target, state.target);
        QVERIFY(saved);
        QCOMPARE(saved->animationState().frames.size(), size_t(4));
        QCOMPARE(saved->animationState().defaultTicks, 3);
        QVERIFY(saved->animationState().interpolate);
        QCOMPARE(saved->image.pixelColor(2, 3), QColor(90, 80, 70));
        QCOMPARE(QImage(before->path).pixelColor(0, 0), QColor(Qt::red));
        QVERIFY(orphan.open(QIODevice::ReadOnly));
        QCOMPARE(orphan.readAll(), R"({"animation":{"frametime":4}})");
        QVERIFY(window.close());
    }
    void metadataControlsAndJsonStayInSync() {
        evidence = qEnvironmentVariable("NOVA_C4_EVIDENCE_DIR", temporary.filePath("metadata-evidence"));
        QVERIFY(QDir().mkpath(evidence));
        const auto root = temporary.filePath("Metadata Pack"), path = root + "/lava.png";
        QVERIFY(QDir().mkpath(root));
        QImage sheet(16, 32, QImage::Format_RGBA8888);
        sheet.fill(Qt::red);
        QVERIFY(savePng(path, sheet));
        QFile sidecar(path + ".mcmeta");
        QVERIFY(sidecar.open(QIODevice::WriteOnly));
        const QByteArray input = R"({"animation":{"frametime":3},"custom":{"tag":"gold\u00a0ore"}})";
        QCOMPARE(sidecar.write(input), input.size());
        sidecar.close();
        qApp->setProperty("settingsFile", temporary.filePath("metadata.ini"));
        QElapsedTimer timer;
        timer.start();
        Window window(root, {}, timer);
        window.show();
        QTRY_VERIFY(window.activeCanvas());
        auto doc = window.activeCanvas()->document;
        QVERIFY(doc->animated());
        QVERIFY(doc->editLayer({LayerCommand::Add, {}, "Glow"}));
        const auto before = doc->animationState();
        const int history = doc->historyCursor();
        modal("animationPropertiesDialog", [&](QDialog *dialog) {
            dialog->findChild<QSpinBox *>("animationDefaultTicks")->setValue(6);
            dialog->reject();
        });
        trigger(window, "animationMetadata");
        QCOMPARE(doc->animationState().defaultTicks, 3);
        QCOMPARE(doc->historyCursor(), history);
        modal("animationPropertiesDialog", [&](QDialog *dialog) {
            auto raw = dialog->findChild<QPlainTextEdit *>("animationRawMetadata");
            auto ticks = dialog->findChild<QSpinBox *>("animationDefaultTicks");
            auto interpolate = dialog->findChild<QCheckBox *>("animationInterpolate");
            auto summary = dialog->findChild<QLabel *>("animationTimingSummary");
            auto error = dialog->findChild<QLabel *>("animationMetadataError");
            auto apply = dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Apply);
            const auto initial = raw->toPlainText();
            raw->setPlainText("{\n  !}");
            QVERIFY(!apply->isEnabled() && !ticks->isEnabled() && error->isVisible());
            QVERIFY(error->text().startsWith("Line 2"));
            QCOMPARE(raw->extraSelections().size(), 1);
            raw->setPlainText(R"({"animation":{"frames":[1,0,2]}})");
            QVERIFY(raw->extraSelections().isEmpty());
            QVERIFY(!apply->isEnabled());
            QVERIFY(error->text().contains("entry 3"));
            capture(*dialog, "animation-invalid-entry");
            raw->setPlainText(R"({"animation":{"height":8}})");
            QVERIFY(!apply->isEnabled());
            dialog->findChild<QPushButton *>("revertAnimationMetadata")->click();
            QCOMPARE(raw->toPlainText(), initial);
            QVERIFY(apply->isEnabled() && ticks->isEnabled());
            raw->setPlainText(R"({"animation":{"frametime":4,"frames":[1,{"index":0,"time":9},1]},)"
                              R"("custom":{"tag":"gold\u00a0ore"}})");
            QCOMPARE(ticks->value(), 4);
            QVERIFY(summary->text().contains("850 ms"));
            interpolate->click();
            ticks->setValue(5);
            const auto obj = QJsonDocument::fromJson(raw->toPlainText().toUtf8()).object()["animation"].toObject();
            QCOMPARE(obj["frametime"].toInt(), 5);
            QVERIFY(obj["interpolate"].toBool());
            QVERIFY(summary->text().contains("950 ms"));
            raw->undo();
            QCOMPARE(ticks->value(), 4);
            raw->redo();
            QCOMPARE(ticks->value(), 5);
            capture(*dialog, "animation-properties");
            apply->click();
        });
        trigger(window, "animationMetadata");
        QCOMPARE(doc->historyCursor(), history + 1);
        const auto after = doc->animationState();
        QCOMPARE(after.metadata["custom"], before.metadata["custom"]);
        QCOMPARE(after.entries.size(), size_t(3));
        QCOMPARE(after.entries[0].frame, before.frames[1].id);
        QCOMPARE(after.entries[1].ticks, 9);
        QCOMPARE(after.active, before.active);
        QCOMPARE(after.frames[0].layers.back().id, before.frames[0].layers.back().id);
        QCOMPARE(after.defaultTicks, 5);
        QVERIFY(after.interpolate);
        modal("animationPropertiesDialog", [](QDialog *dialog) {
            dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Apply)->click();
        });
        trigger(window, "animationMetadata");
        QCOMPARE(doc->historyCursor(), history + 1);
        QVERIFY(window.documents().dispatch(doc, Command::Undo));
        QCOMPARE(doc->animationState().metadata, before.metadata);
        QVERIFY(window.documents().dispatch(doc, Command::Undo));
        QVERIFY(!doc->modified());
        QVERIFY(sidecar.open(QIODevice::ReadOnly));
        QCOMPARE(sidecar.readAll(), input);
        QVERIFY(window.close());
    }
    void restoreNativeAnimationBeforeFirstExport() {
        const auto root = temporary.filePath("Native Only Pack"), path = root + "/unexported.png";
        QDir().mkpath(root);
        QImage image(16, 16, QImage::Format_RGBA8888); image.fill(QColor(12, 34, 56));
        auto source = std::make_shared<Document>(path, image); QVERIFY(source->convertToAnimation());
        QVERIFY(source->editFrame(FrameCommand::Duplicate));
        QVERIFY(source->editLayer({LayerCommand::Add, {}, "Overlay"})); source->draw({1, 1}, {1, 1}, qRgb(120, 140, 160)); source->finish();
        QString error; QVERIFY2(source->saveNative(root, &error), qPrintable(error));
        QVERIFY(!QFileInfo::exists(path));
        const auto settings = temporary.filePath("native-only-restore.ini");
        Preferences preferences; preferences.projectPath = root; preferences.openDocuments = {path, root + "/missing.png"}; preferences.activeDocument = path;
        QVERIFY(Settings(settings).save(preferences)); qApp->setProperty("settingsFile", settings);
        QElapsedTimer started; started.start(); Window window(root, {}, started); window.show();
        QTRY_VERIFY2(window.activeCanvas(), "A saved native animation must reopen before any Minecraft PNG has been exported");
        auto restored = window.activeCanvas()->document;
        QCOMPARE(restored->animationState().frames.size(), size_t(2));
        QCOMPARE(restored->activeFrame(), source->activeFrame());
        QCOMPARE(restored->layers().size(), size_t(2)); QCOMPARE(restored->image, source->image);
        QCOMPARE(window.findChild<QTabWidget *>("editorTabs")->count(), 1);
        QVERIFY(!QFileInfo::exists(path)); QVERIFY(!restored->modified());
        QVERIFY(window.close());
    }
    void completedFramePreviewCanApply() {
        const auto root = temporary.filePath("Completed Preview Pack"), path = root + "/texture.png";
        QDir().mkpath(root);
        QImage image(16, 16, QImage::Format_RGBA8888); image.fill(QColor(40, 80, 120));
        QVERIFY(savePng(path, image));
        qApp->setProperty("settingsFile", temporary.filePath("completed-preview.ini"));
        QElapsedTimer started; started.start(); Window window(root, {}, started); window.show();
        QTRY_VERIFY(window.activeCanvas());
        trigger(window, "convertAnimation"); button(window, "duplicateFrame");
        auto doc = window.activeCanvas()->document;
        auto timeline = window.findChild<TimelinePanel *>(); QVERIFY(timeline);
        // Include a repeated reference: a source must be processed exactly once.
        timeline->duplicateEntry();
        auto view = timeline->timelineView();
        view->selectionModel()->select(QItemSelection(view->model()->index(0, 0), view->model()->index(2, 0)), QItemSelectionModel::ClearAndSelect);
        const auto before = doc->animationState(); bool applied = false;
        modal("animationScopeDialog", [&](QDialog *dialog) {
            dialog->findChild<QComboBox *>("frameOperationScope")->setCurrentIndex(1);
            for (auto combo : dialog->findChildren<QComboBox *>()) if (combo->findData("invert") >= 0) combo->setCurrentIndex(combo->findData("invert"));
            QPushButton *preview = nullptr, *apply = nullptr;
            for (auto button : dialog->findChildren<QPushButton *>()) {
                if (button->text() == "Preview") preview = button;
                if (button->text() == "Apply") apply = button;
            }
            QVERIFY(preview); QVERIFY(apply); QVERIFY(!apply->isEnabled());
            preview->click();
            QStringList labels; // the dialog's status line says why a preview was not accepted
            for (auto label : dialog->findChildren<QLabel *>()) labels << label->text();
            QVERIFY2(apply->isEnabled(), qPrintable("Successful worker completion must not be treated as user cancellation: " + labels.join(" | ")));
            QCOMPARE(doc->frameComposite(before.frames[0].id), image);
            apply->click(); applied = true;
        }); trigger(window, "animationScope");
        QVERIFY(applied);
        for (const auto &frame : before.frames) QCOMPARE(doc->frameComposite(frame.id).pixelColor(0, 0), QColor(215, 175, 135));
        window.documents().dispatch(doc, Command::Undo);
        for (const auto &frame : before.frames) QCOMPARE(doc->frameComposite(frame.id), image);
        window.documents().dispatch(doc, Command::Redo);
        trigger(window, "saveNativeCommand"); QVERIFY(!doc->modified());
        QVERIFY(window.close());
    }
    void nativeTimelineEditingPlayback() {
        evidence = qEnvironmentVariable("NOVA_C4_EVIDENCE_DIR", temporary.filePath("evidence")); QDir().mkpath(evidence);
        const auto root = temporary.filePath("Animation Pack"), path = root + "/assets/minecraft/textures/block/animation.png";
        QDir().mkpath(QFileInfo(path).absolutePath());
        QImage image(16, 16, QImage::Format_RGBA8888); image.fill(Qt::transparent); QVERIFY(savePng(path, image));
        QFile metadata(root + "/pack.mcmeta"); QVERIFY(metadata.open(QIODevice::WriteOnly));
        metadata.write("{\"pack\":{\"pack_format\":75,\"description\":\"C4 acceptance\"}}"); metadata.close();
        qApp->setProperty("settingsFile", temporary.filePath("settings/studio.ini"));
        QElapsedTimer started; started.start(); Window window(root, {}, started); window.show();
        auto tabs = window.findChild<QTabWidget *>("editorTabs"); QTRY_COMPARE(tabs->count(), 1);
        auto canvas = window.activeCanvas(); auto doc = canvas->document;
        QVERIFY(!window.findChild<TimelinePanel *>());
        trigger(window, "convertAnimation");
        auto timeline = window.findChild<TimelinePanel *>(); QVERIFY(timeline); QVERIFY(doc->animated());
        QTRY_VERIFY(timeline->isVisible());
        const auto first = doc->activeFrame(); window.tools().setForeground(qRgb(230, 65, 100));
        QTest::mouseClick(canvas, Qt::LeftButton, {}, canvas->widgetPosition({2.5, 2.5}).toPoint());
        QCOMPARE(doc->image.pixelColor(2, 2), QColor(230, 65, 100));
        button(window, "duplicateFrame"); const auto second = doc->activeFrame(); QVERIFY(first != second);
        window.tools().setForeground(qRgb(65, 180, 250));
        QTest::mouseClick(canvas, Qt::LeftButton, {}, canvas->widgetPosition({8.5, 8.5}).toPoint());
        QCOMPARE(doc->frameComposite(first).pixelColor(8, 8), QColor(Qt::transparent));
        button(window, "addFrame"); const auto third = doc->activeFrame();
        QTest::mouseClick(canvas, Qt::LeftButton, {}, canvas->widgetPosition({12.5, 5.5}).toPoint());
        auto duration = window.findChild<QSpinBox *>("entryDuration"); duration->setValue(8);
        QCOMPARE(doc->animationState().entries[2].ticks, 8);
        window.findChild<QSpinBox *>("defaultDuration")->setValue(2);
        QCOMPARE(doc->animationState().defaultTicks, 2);
        timeline->duplicateEntry(); QCOMPARE(doc->animationState().entries.size(), size_t(4));
        QCOMPARE(doc->animationState().frames.size(), size_t(3));
        auto total = timeline->findChild<QLabel *>("sequenceDuration");
        auto selected = timeline->findChild<QLabel *>("selectionDuration");
        auto speed = timeline->findChild<QComboBox *>("animationSpeed");
        auto view = timeline->timelineView();
        auto model = view->model();
        QVERIFY(total && selected && speed);
        auto checkPreview = [&] {
            const auto thumbnail = model->index(0, 0).data(Qt::DecorationRole).value<QPixmap>().toImage();
            QCOMPARE(thumbnail.pixelColor(1, 1), ui::current().checkerDark);
            QCOMPARE(thumbnail.pixelColor(7, 1), ui::current().checkerLight);
        };
        checkPreview();
        auto theme = window.findChild<QAction *>("darkThemeCommand");
        QVERIFY(theme);
        const auto originalDark = ui::current().dark;
        theme->toggle();
        QVERIFY(ui::current().dark != originalDark);
        checkPreview();
        theme->toggle();
        QCOMPARE(total->text(), "Total 1 s");
        speed->setCurrentIndex(3);
        QCOMPARE(total->text(), "Total 1 s");
        speed->setCurrentIndex(2);
        auto clickEntry = [&](int row, Qt::KeyboardModifiers modifiers = {}) {
            const auto index = model->index(row, 0);
            view->scrollTo(index);
            const auto point = view->visualRect(index).center();
            QVERIFY(view->viewport()->rect().contains(point));
            QTest::mouseClick(view->viewport(), Qt::LeftButton, modifiers, point);
        };
        clickEntry(0);
        clickEntry(2, Qt::ControlModifier);
        QCOMPARE(view->selectionModel()->selectedIndexes().size(), 2);
        QCOMPARE(selected->text(), "2 selected · 500 ms");
        QCOMPARE(duration->text(), "Mixed");
        capture(*window.findChild<QDockWidget *>("animationDock"), "timeline-selection");
        const int history = doc->historyOperations();
        auto setTicks = [&](int ticks) {
            duration->setFocus();
            duration->selectAll();
            QTest::keyClicks(duration, QString::number(ticks));
            QTest::keyClick(duration, Qt::Key_Return);
        };
        setTicks(4);
        QCOMPARE(doc->historyOperations(), history + 1);
        QCOMPARE(doc->animationState().entries[0].ticks, 4);
        QCOMPARE(doc->animationState().entries[2].ticks, 4);
        QCOMPARE(doc->animationState().entries[3].ticks, 8);
        QCOMPARE(total->text(), "Total 900 ms");
        QCOMPARE(selected->text(), "2 selected · 400 ms");
        window.documents().dispatch(doc, Command::Undo);
        QCOMPARE(total->text(), "Total 1 s");
        QCOMPARE(duration->text(), "Mixed");
        setTicks(0);
        QCOMPARE(duration->text(), "Default");
        QCOMPARE(selected->text(), "2 selected · 200 ms");
        QCOMPARE(total->text(), "Total 700 ms");
        window.documents().dispatch(doc, Command::Undo);
        clickEntry(2);
        QCOMPARE(selected->text(), "400 ms");
        clickEntry(0, Qt::ShiftModifier);
        QCOMPARE(selected->text(), "3 selected · 600 ms");
        QCOMPARE(duration->text(), "Mixed");
        clickEntry(2);
        clickEntry(2, Qt::ControlModifier);
        QVERIFY(!duration->isEnabled());
        QVERIFY(selected->text().isEmpty());
        clickEntry(2);
        QVERIFY(duration->isEnabled());
        QCOMPARE(duration->text(), "8 ticks");
        capture(window, "01-animation-workspace");
        timeline->moveEntry(3, 0); QCOMPARE(doc->animationState().entries[0].frame, third);
        capture(*window.findChild<QDockWidget *>("animationDock"), "02-timeline-reordered");
        // Source references survive model drag/drop and source-order changes.
        auto mime = std::unique_ptr<QMimeData>(model->mimeData({model->index(0, 0)}));
        QVERIFY(model->dropMimeData(mime.get(), Qt::MoveAction, 3, 0, {}));
        QCOMPARE(doc->animationState().entries[2].frame, third);
        auto onionEnabled = window.findChild<QCheckBox *>("onionEnabled");
        auto onionOpacity = window.findChild<QSpinBox *>("onionOpacity");
        auto opacitySlider = window.findChild<QSlider *>("onionOpacitySlider");
        QVERIFY(opacitySlider);
        QVERIFY(!onionOpacity->isEnabled());
        QVERIFY(!opacitySlider->isEnabled());
        onionEnabled->setChecked(true);
        QVERIFY(onionOpacity->isEnabled());
        QVERIFY(opacitySlider->isEnabled());
        opacitySlider->setValue(40);
        QCOMPARE(onionOpacity->value(), 40);
        onionOpacity->setValue(25);
        QCOMPARE(opacitySlider->value(), 25);
        const auto before = doc->image;
        capture(window, "03-onion-skin"); QCOMPARE(doc->image, before);
        auto source = window.findChild<QComboBox *>("sourceFrameSelector"); source->setCurrentIndex(1);
        QCOMPARE(doc->activeFrame(), second); button(window, "addLayer");
        const auto overlay = doc->activeLayer();
        QTest::mouseClick(canvas, Qt::LeftButton, {}, canvas->widgetPosition({4.5, 10.5}).toPoint());
        QCOMPARE(doc->layers().size(), size_t(2));
        capture(window, "04-layered-frame");
        // Canvas and cube receive the exact same transient playback image.
        auto cube = static_cast<Cube *>(window.findChild<QOpenGLWidget *>()); QVERIFY(cube);
        QSignalSpy frameSpy(&timeline->playback, &PlaybackController::displayed);
        // Playback pauses by design whenever Nova stops being the active application
        // (playbackPausesWhenNovaIsInactive covers that). Parallel GUI suites take the foreground at
        // random moments, which made the Play/Pause checks below fail intermittently (Phase 4-G,
        // docs/phase-4g/ANIMATION_GUI_INVESTIGATION.md), so this flow ignores foreground changes.
        QVERIFY(QObject::disconnect(qApp, &QGuiApplication::applicationStateChanged, &window, nullptr));
        button(window, "animationPlay"); QVERIFY(timeline->playback.playing()); QTRY_VERIFY(frameSpy.count() > 1);
        QVERIFY(canvas->playbackVisible());
        const auto serial = doc->changeSerial();
        QTest::mouseClick(canvas, Qt::LeftButton, {}, canvas->widgetPosition({1.5, 1.5}).toPoint());
        QCOMPARE(doc->changeSerial(), serial);
        capture(window, "05-playback-cube");
        button(window, "animationPlay"); QVERIFY(!timeline->playback.playing()); QVERIFY(!timeline->playback.timerActive());
        button(window, "animationStop"); QVERIFY(!canvas->playbackVisible()); QCOMPARE(doc->activeFrame(), second);
        // Brush/selection context stays in the selected frame.
        QVERIFY(window.documents().selection(doc, DocumentSession::SelectionCommand::All));
        QVERIFY(window.documents().apply(doc, doc->activeLayer(), {"invert", {}}));
        window.documents().dispatch(doc, Command::Undo); QCOMPARE(doc->activeFrame(), second);
        QVERIFY(window.documents().animationEdit(doc, doc->animationState(), "Scope baseline"));
        auto prepared = doc->recoverySnapshot(); std::vector<QUuid> ids{first, third};
        QVERIFY(prepared->applyFrames(ids, {"invert", {}}));
        QVERIFY(window.documents().animationEdit(doc, prepared->animationState(), "Selected Frames Filter"));
        QCOMPARE(doc->frameComposite(first).pixelColor(2, 2), QColor(25, 190, 155));
        // Metadata dialog is a native widget and retains the editable layers.
        QTimer::singleShot(150, [&] {
            auto dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (dialog) { capture(*dialog, "06-duration-metadata"); QVERIFY(dialog->findChild<QPlainTextEdit *>("animationRawMetadata")); dialog->reject(); }
        }); trigger(window, "animationMetadata");
        trigger(window, "saveNativeCommand"); QVERIFY(!doc->modified()); QVERIFY(QFileInfo::exists(doc->editablePath()));
        auto reopened = std::make_shared<Document>(path, QImage{}); QString error;
        QVERIFY2(reopened->loadNative(root, &error), qPrintable(error));
        QCOMPARE(reopened->animationState().frames.size(), size_t(3)); QCOMPARE(reopened->activeFrame(), second);
        QCOMPARE(reopened->layers()[1].id, overlay); QCOMPARE(reopened->layers()[1].pixels, doc->layers()[1].pixels);
        QByteArray previewMetadata;
        modal("animationExportDialog", [&](QDialog *dialog) {
            auto commit = dialog->findChild<QPushButton *>("commitAnimationExport");
            auto columns = dialog->findChild<QSpinBox *>("exportColumns");
            auto frame = dialog->findChild<QSpinBox *>("exportPreviewFrame");
            auto preview = dialog->findChild<QWidget *>("exportSheetPreview");
            auto summary = dialog->findChild<QLabel *>("exportSheetSummary");
            auto metadata = dialog->findChild<QPlainTextEdit *>("exportMetadataPreview");
            auto pages = dialog->findChild<QTabWidget *>("animationExportPages");
            QVERIFY(commit && columns && frame && preview && summary && metadata && pages);
            QTRY_VERIFY(commit->isEnabled());
            QVERIFY(metadata->isReadOnly());
            QVERIFY(summary->text().contains("16 × 48 px"));
            columns->setValue(3);
            columns->setValue(1);
            columns->setValue(2);
            QVERIFY(!commit->isEnabled());
            QVERIFY(metadata->toPlainText().isEmpty());
            QTRY_VERIFY(commit->isEnabled());
            QVERIFY(summary->text().contains("32 × 32 px"));
            QVERIFY(summary->text().contains("1 unused cell"));
            capture(*dialog, "09-minecraft-export");
            const auto center = preview->rect().center();
            QTest::mouseClick(preview, Qt::LeftButton, {}, center + QPoint(10, 10));
            QCOMPARE(frame->value(), 0); // padding has no source frame
            QTest::mouseClick(preview, Qt::LeftButton, {}, center + QPoint(10, -10));
            QCOMPARE(frame->value(), 2);
            capture(*dialog, "export-frame");
            QTest::mouseClick(preview, Qt::LeftButton, {}, center);
            QCOMPARE(frame->value(), 0);
            columns->setValue(1);
            QTRY_VERIFY(commit->isEnabled());
            pages->setCurrentWidget(metadata);
            previewMetadata = metadata->toPlainText().toUtf8();
            QVERIFY(!previewMetadata.isEmpty());
            capture(*dialog, "export-json");
            commit->click();
        }); trigger(window, "exportAnimation");
        QVERIFY(!doc->exportModified()); QVERIFY(QFileInfo::exists(path + ".mcmeta"));
        QFile generated(path + ".mcmeta");
        QVERIFY(generated.open(QIODevice::ReadOnly));
        QCOMPARE(generated.readAll(), previewMetadata);
        generated.close();
        auto exported = openMinecraftAnimation(path, "26.1", &error); QVERIFY2(exported, qPrintable(error));
        QCOMPARE(exported->animationState().entries.size(), doc->animationState().entries.size());
        auto planned = planAnimationExport(*doc); QVERIFY(planned.sheet.save(evidence + "/10-exported-spritesheet.png"));
        const auto metadataBytes = planned.mcmeta;
        QFile changed(path + ".mcmeta"); QVERIFY(changed.open(QIODevice::WriteOnly)); changed.write("{\"animation\":{\"frametime\":40}}"); changed.close();
        const auto alternate = QFileInfo(path).dir().filePath("other.png");
        QFile sidecar(alternate + ".mcmeta");
        QVERIFY(sidecar.open(QIODevice::WriteOnly));
        sidecar.write(R"({"texture":{"blur":true}})");
        sidecar.close();
        const auto conflictRevision = Revision::read(changed.fileName());
        modal("animationExportDialog", [&](QDialog *dialog) {
            auto commit = dialog->findChild<QPushButton *>("commitAnimationExport");
            QVERIFY(!commit->isEnabled());
            QTRY_VERIFY(dialog->findChild<QLabel *>("exportDiagnostics")->text().contains("CONFLICT"));
            QVERIFY(!commit->isEnabled());
            QVERIFY(dialog->findChild<QLabel *>("exportDiagnostics")->text().contains("metadata file"));
            QVERIFY(dialog->findChild<QWidget *>("exportPaused")->isVisible());
            QVERIFY(dialog->findChild<QPlainTextEdit *>("exportMetadataPreview")->toPlainText().isEmpty());
            capture(*dialog, "11-export-conflict");
            const bool nonNative = QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
            QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
            const auto reset = qScopeGuard([nonNative] {
                QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, nonNative);
            });
            auto change = dialog->findChild<QPushButton *>("changeAnimationDestination");
            QTimer::singleShot(50, dialog, [&] {
                auto chooser = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
                if (chooser)
                    chooser->reject();
            });
            change->click();
            QVERIFY(!commit->isEnabled());
            QTimer::singleShot(50, dialog, [&] {
                auto chooser = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
                if (!chooser)
                    return;
                if (auto name = chooser->findChild<QLineEdit *>("fileNameEdit"))
                    name->setText(alternate);
                else
                    chooser->selectFile(alternate);
                QTimer::singleShot(5000, chooser, &QDialog::reject);
                static_cast<QDialog *>(chooser)->accept();
            });
            change->click();
            QTRY_VERIFY(commit->isEnabled());
            QVERIFY(!dialog->findChild<QWidget *>("exportPaused")->isVisible());
            auto json = dialog->findChild<QPlainTextEdit *>("exportMetadataPreview")->toPlainText().toUtf8();
            QVERIFY(QJsonDocument::fromJson(json).object()["texture"].toObject()["blur"].toBool());
            commit->click();
        }); trigger(window, "exportAnimation");
        QVERIFY(conflictRevision.sameContent(Revision::read(changed.fileName())));
        QCOMPARE(doc->path, path);
        QVERIFY(openMinecraftAnimation(alternate, "26.1"));
        QVERIFY(sidecar.open(QIODevice::ReadOnly));
        QVERIFY(QJsonDocument::fromJson(sidecar.readAll()).object()["texture"].toObject()["blur"].toBool());
        sidecar.close();
        QVERIFY(atomicWrite(path + ".mcmeta", metadataBytes, Revision::read(path + ".mcmeta")));
        window.tools().setForeground(qRgb(250, 200, 50)); QTest::mouseClick(canvas, Qt::LeftButton, {}, canvas->widgetPosition({6.5, 6.5}).toPoint());
        auto pendingPlan = planAnimationExport(*doc, 2);
        auto journal = stageAnimationPair(path, pendingPlan.png, pendingPlan.mcmeta, doc->revision(), doc->mcmetaRevision(), &error);
        QVERIFY2(!journal.isEmpty(), qPrintable(error)); QVERIFY(!finishAnimationPair(journal, PairAction::Retry, &error, [] { return false; }));
        modal("animationExportRecovery", [&](QDialog *dialog) {
            auto list = dialog->findChild<QListWidget *>("animationRecoveryList");
            auto retry = dialog->findChild<QPushButton *>("retryAnimationExport");
            auto rollback = dialog->findChild<QPushButton *>("rollbackAnimationExport");
            QVERIFY(list && retry && rollback);
            QVERIFY(list->currentItem()->text().contains("Metadata pending"));
            QVERIFY(!list->currentItem()->text().contains(root));
            capture(*dialog, "12-export-recovery");
            retry->click();
            QVERIFY(!retry->isEnabled() && !rollback->isEnabled());
            QVERIFY(list->currentItem()->text().contains("Export recovered"));
            QVERIFY(pendingAnimationPairs(path).isEmpty()); capture(*dialog, "13-export-recovered");
        }); trigger(window, "recoverAnimationExport");
        QCOMPARE(QImage(path).size(), QSize(32, 32));
        QVERIFY(!doc->exportModified()); trigger(window, "saveNativeCommand");
        window.resize(900, 650); capture(window, "07-compact-animation");
        auto dock = window.findChild<QDockWidget *>("animationDock"); dock->setFloating(true); dock->resize(950, 300);
        capture(*dock, "08-floating-timeline"); dock->setFloating(false);
        QVERIFY(window.close());
    }
    // Phase 4-G regression: the mechanism behind the intermittent parallel-run failures. Another
    // application taking the foreground pauses playback, so the next Play/Pause press resumes.
    void playbackPausesWhenNovaIsInactive() {
        const auto root = temporary.filePath("Inactive Playback Pack"), path = root + "/texture.png";
        QDir().mkpath(root);
        QImage image(16, 16, QImage::Format_RGBA8888); image.fill(QColor(90, 30, 60));
        QVERIFY(savePng(path, image));
        qApp->setProperty("settingsFile", temporary.filePath("inactive-playback.ini"));
        QElapsedTimer started; started.start(); Window window(root, {}, started); window.show();
        QTRY_VERIFY(window.activeCanvas());
        trigger(window, "convertAnimation"); button(window, "duplicateFrame");
        auto timeline = window.findChild<TimelinePanel *>(); QVERIFY(timeline);
        // On Windows Qt derives the application state from the focus window (the platform has no
        // ApplicationState capability): no focus window means another application is active.
        auto setState = [&](Qt::ApplicationState state) {
            QWindowSystemInterface::handleFocusWindowChanged(
                state == Qt::ApplicationActive ? window.windowHandle() : nullptr, Qt::ActiveWindowFocusReason);
            QWindowSystemInterface::flushWindowSystemEvents();
            QCOMPARE(QGuiApplication::applicationState(), state);
        };
        setState(Qt::ApplicationInactive);
        setState(Qt::ApplicationActive);
        button(window, "animationPlay"); QVERIFY(timeline->playback.playing()); QVERIFY(timeline->playback.timerActive());
        setState(Qt::ApplicationInactive);
        QVERIFY(!timeline->playback.playing()); QVERIFY(!timeline->playback.timerActive());
        QVERIFY(timeline->playback.previewing()); // paused on the current frame, not stopped
        setState(Qt::ApplicationActive);
        // Exactly the failure signature: the toggle now resumes rather than pauses.
        button(window, "animationPlay"); QVERIFY(timeline->playback.playing());
        button(window, "animationPlay"); QVERIFY(!timeline->playback.playing());
        button(window, "animationStop"); QVERIFY(!timeline->playback.previewing());
        trigger(window, "saveNativeCommand"); QVERIFY(!window.activeCanvas()->document->modified());
        QVERIFY(window.close());
    }
    void onionAlignmentAndExportExclusion() {
        Metrics metrics; QImage image(8, 4, QImage::Format_RGBA8888); image.fill(Qt::transparent);
        auto doc = std::make_shared<Document>("test.png", image); doc->convertToAnimation();
        doc->draw({1, 1}, {1, 1}, qRgb(255, 0, 0)); doc->finish(); doc->editFrame(FrameCommand::Add);
        Canvas canvas(doc, &metrics); canvas.resize(500, 320); canvas.zoom = 24; canvas.grid = false; canvas.show(); QTest::qWait(100);
        auto point = canvas.widgetPosition({1.5, 1.5}).toPoint(); auto base = canvas.grab().toImage();
        canvas.onion = {true, 1, 0, 50, false}; auto overlay = canvas.grab().toImage();
        const auto sample = (QPointF(point) * base.devicePixelRatio()).toPoint();
        QVERIFY(base.pixelColor(sample) != overlay.pixelColor(sample));
        QCOMPARE(doc->image.pixelColor(1, 1), QColor(Qt::transparent));
        auto plan = planAnimationExport(*doc); QVERIFY(plan.ok()); QCOMPARE(plan.sheet.pixelColor(1, 5), QColor(Qt::transparent));
        QCOMPARE(canvas.pixelPosition(point).toPoint(), QPoint(2, 2));
        canvas.hide();
    }
};
QTEST_MAIN(AnimationGuiTest)
#include "animation_gui_test.moc"
