// SPDX-License-Identifier: GPL-3.0-or-later
#include "creation.h"
#include "diagnostics.h"
#include "modelpanel.h"
#include "projectdialogs.h"
#include "recovery.h"
#include "search.h"
#include "window.h"
#include <QtTest>
#include <QtWidgets>

namespace nova {
class EditorTestAccess {
  public:
    static ModelPanel *panel(Window &w) { return w.modelPanel; }
    static bool busy(Window &w) { return w.indexBusy; }
    static QString project(Window &w) { return w.project; }
    static bool confirm(Window &w) { return w.confirmClose(w.current()); }
    static void recover(Window &w) { w.recoverSession(); }
    static void save(Window &w) { w.action("save"); }
};
}
using namespace nova;
namespace {
QImage image(QColor color = Qt::darkCyan) {
    QImage result(16, 16, QImage::Format_RGBA8888);
    result.fill(color);
    return result;
}
bool fixture(const QString &root) {
    const auto path = root + "/assets/nova/";
    QDir().mkpath(path + "textures/block");
    QDir().mkpath(path + "models/block");
    QFile model(path + "models/block/a.json");
    return image().save(path + "textures/block/a.png") && model.open(QIODevice::WriteOnly) &&
           model.write(QJsonDocument(mc::modelTemplate(mc::ModelTemplate::MultiElement,
                                                       "nova:block/a")).toJson()) > 0;
}
class Answer : public QTimer {
  public:
    int count = 0;
    Answer(QMessageBox::StandardButton choice) {
        setInterval(15);
        connect(this, &QTimer::timeout, this, [this, choice] {
            if (auto box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
                if (auto button = box->button(choice)) {
                    ++count;
                    button->click();
                }
        });
        start();
    }
};
void capture(QWidget &widget, const QString &name) {
    auto directory = qEnvironmentVariable("NOVA_PHASE3_EVIDENCE_DIR");
    if (!directory.isEmpty()) {
        QDir().mkpath(directory);
        widget.grab().save(directory + '/' + name + ".png");
    }
}
}
class Phase3Tests : public QObject {
    Q_OBJECT
  private slots:
    void closeProjectHonorsUnsavedModelCancel() {
        QTemporaryDir tmp;
        QVERIFY(fixture(tmp.path()));
        qApp->setProperty("settingsFile", tmp.path() + "/settings.ini");
        QElapsedTimer timer; timer.start();
        Window window(tmp.path(), {}, timer); window.show();
        QTRY_VERIFY_WITH_TIMEOUT(window.activeCanvas(), 10000);
        auto panel = EditorTestAccess::panel(window);
        QTRY_VERIFY_WITH_TIMEOUT(panel->catalog()->modelIds().contains("nova:block/a"), 10000);
        auto dock = window.findChild<QDockWidget *>("modelsUv");
        dock->show(); dock->raise();
        panel->openAsset("assets/nova/models/block/a.json");
        panel->findChild<QToolButton *>("displayToggle")->click();
        QTRY_VERIFY(panel->findChild<QWidget *>("displayEditor")->isVisible());
        panel->findChild<QDoubleSpinBox *>("displayRotationY")->setValue(37);
        panel->findChild<QPushButton *>("displayApply")->click();
        QVERIFY(!panel->documentSources().isEmpty());
        {
            QTemporaryDir other;
            QVERIFY(other.isValid());
            auto field = window.findChild<QLineEdit *>("projectPath");
            Answer answer(QMessageBox::Cancel);
            field->setText(other.path());
            emit field->returnPressed();
            QCOMPARE(answer.count, 1);
            QCOMPARE(field->text(), EditorTestAccess::project(window));
            QCOMPARE(field->text(), tmp.path());
            QVERIFY(!panel->documentSources().isEmpty());
        }
        {
            Answer answer(QMessageBox::Cancel);
            window.findChild<QAction *>("closeProjectCommand")->trigger();
            QCOMPARE(answer.count, 1);
        }
        QCOMPARE(EditorTestAccess::project(window), QDir(tmp.path()).absolutePath());
        QVERIFY(!panel->documentSources().isEmpty());
        QVERIFY(window.activeCanvas());
        {
            Answer answer(QMessageBox::Discard);
            window.findChild<QAction *>("closeProjectCommand")->trigger();
            QCOMPARE(answer.count, 1);
        }
        QVERIFY(EditorTestAccess::project(window).isEmpty());
        QVERIFY(panel->documentSources().isEmpty());
        QVERIFY(!panel->modelHistory(false)); // no history from the closed project remains routable
        QVERIFY(!EditorTestAccess::busy(window));
        QVERIFY(!window.findChild<QTimer *>("assetReconciliation")->isActive());
        QVERIFY(window.close());
    }
    void switchImmediatelyInvalidatesModelCatalog() {
        QTemporaryDir first, second;
        QVERIFY(fixture(first.path())); QVERIFY(fixture(second.path()));
        qApp->setProperty("settingsFile", first.path() + "/settings.ini");
        QElapsedTimer timer; timer.start();
        Window window(first.path(), {}, timer); window.show();
        QTRY_VERIFY_WITH_TIMEOUT(window.activeCanvas(), 10000);
        auto panel = EditorTestAccess::panel(window);
        QTRY_VERIFY_WITH_TIMEOUT(panel->catalog()->modelIds().contains("nova:block/a"), 10000);
        panel->openAsset("assets/nova/models/block/a.json");
        auto previous = panel->catalog();
        auto path = window.findChild<QLineEdit *>("projectPath");
        path->setText(second.path()); emit path->returnPressed();
        QVERIFY(panel->catalog() != previous);
        QVERIFY(panel->modelAsset().isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(window.activeCanvas(), 10000);
        QVERIFY(window.activeCanvas()->document->path.startsWith(second.path()));
        QVERIFY(window.close());
    }
    void pendingPasteParticipatesInCloseAndSave() {
        QTemporaryDir tmp; QVERIFY(fixture(tmp.path()));
        qApp->setProperty("settingsFile", tmp.path() + "/settings.ini");
        QElapsedTimer timer; timer.start();
        Window window(tmp.path(), {}, timer); window.show();
        QTRY_VERIFY_WITH_TIMEOUT(window.activeCanvas(), 10000);
        auto canvas = window.activeCanvas();
        QVERIFY(!canvas->document->modified());
        canvas->beginFloating(image(Qt::red).copy(0, 0, 2, 2), {2, 2}, {}, "Paste");
        QVERIFY(canvas->hasFloating());
        {
            Answer answer(QMessageBox::Cancel);
            QVERIFY(!EditorTestAccess::confirm(window));
            QCOMPARE(answer.count, 1);
        }
        QVERIFY(canvas->document->modified());
        QVERIFY(!canvas->hasFloating());
        QCOMPARE(canvas->document->image.pixelColor(2, 2), QColor(Qt::red));
        canvas->setFocus();
        QTest::keyClick(canvas, Qt::Key_S, Qt::ControlModifier);
        QTRY_VERIFY(!canvas->document->modified());
        QCOMPARE(loadPng(canvas->document->path).pixelColor(2, 2), QColor(Qt::red));
        QVERIFY(window.close());
    }
    void failedFloatingCommitRetainsPreview() {
        auto doc = std::make_shared<Document>(QString(), image());
        Metrics metrics; DocumentSession session;
        Canvas canvas(doc, &metrics); canvas.session = &session;
        canvas.beginFloating(image(Qt::red).copy(0, 0, 2, 2), {2, 2}, {}, "Paste");
        const auto before = canvas.displayed();
        QVERIFY(!canvas.commitFloating()); // injected failure: document not in this session
        QVERIFY(canvas.hasFloating());
        QCOMPARE(canvas.displayed(), before);
        QVERIFY(!doc->modified());
        QVERIFY(session.adopt(doc));
        QVERIFY(canvas.commitFloating());
        QVERIFY(!canvas.hasFloating());
        QCOMPARE(doc->image.pixelColor(2, 2), QColor(Qt::red));
    }
    void recoveredCanvasUsesWorkspaceTools_data() {
        QTest::addColumn<bool>("native");
        QTest::newRow("plain") << false;
        QTest::newRow("layered") << true;
    }
    void recoveredCanvasUsesWorkspaceTools() {
        QFETCH(bool, native);
        QTemporaryDir tmp;
        const auto path = tmp.path() + "/a.png";
        QVERIFY(image().save(path));
        auto doc = Document::open(path); QVERIFY(doc);
        if (native) {
            QVERIFY(doc->addLayerWithPixels("Overlay", image(Qt::transparent)));
            QVERIFY(doc->saveNative(tmp.path()));
        }
        doc->draw({1, 1}, {3, 1}, qRgba(240, 30, 60, 255)); doc->finish();
        const auto expected = doc->image;
        RecoveryStore store(tmp.path() + "/recovery");
        QVERIFY(store.writeDocument(*doc, tmp.path()));
        qApp->setProperty("settingsFile", tmp.path() + "/settings.ini");
        QElapsedTimer timer; timer.start();
        Window window({}, {}, timer); window.show();
        QTimer answer;
        connect(&answer, &QTimer::timeout, this, [] {
            auto box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (box && box->objectName() == "recoveryDialog")
                for (auto button : box->buttons())
                    if (button->text() == "Restore") { button->click(); break; }
        });
        answer.start(15);
        EditorTestAccess::recover(window);
        QTRY_VERIFY_WITH_TIMEOUT(window.activeCanvas(), 5000);
        answer.stop();
        auto canvas = window.activeCanvas();
        QCOMPARE(canvas->tools, &window.tools());
        QCOMPARE(canvas->session, &window.documents());
        QVERIFY(bool(canvas->contextMenu)); QVERIFY(bool(canvas->transformLayers));
        QCOMPARE(canvas->document->image, expected);
        QCOMPARE(canvas->document->nativeDocument(), native);
        Answer discard(QMessageBox::Discard);
        QVERIFY(window.close());
    }
    void recentPacksOpenFromTheWelcomeList() {
        QTemporaryDir tmp;
        const auto pack = tmp.filePath("Recent Pack");
        QVERIFY(fixture(pack));
        const auto settings = tmp.filePath("recent.ini");
        qApp->setProperty("settingsFile", settings);
        Preferences preferences;
        preferences.reopenLast = false;
        preferences.recentProjects = {pack};
        QVERIFY(Settings(settings).save(preferences));
        QElapsedTimer timer; timer.start();
        Window window({}, {}, timer); window.show();
        auto list = window.findChild<QListWidget *>("welcomeRecentPacks");
        QVERIFY(list);
        QCOMPARE(list->count(), 1);
        QCOMPARE(list->item(0)->data(Qt::UserRole).toString(), pack);
        QVERIFY(list->item(0)->toolTip().contains(QDir::toNativeSeparators(pack)));
        const auto index = window.searchIndex();
        const auto results = index.query(pack);
        QCOMPARE(results.size(), 1);
        const auto &recent = index.entries[results.first().entry];
        QCOMPARE(recent.title, QString("Open pack: Recent Pack"));
        QCOMPARE(recent.description, QDir::toNativeSeparators(pack));
        QCOMPARE(recent.action->property("recentPackPath").toString(), pack);
        list->setCurrentRow(0);
        list->setFocus();
        QTest::keyClick(list, Qt::Key_Return);
        QTRY_COMPARE(EditorTestAccess::project(window), pack);
        QTRY_VERIFY(!EditorTestAccess::busy(window));
        QVERIFY(window.close());
    }
    void recentPacksCanBeRemovedWithoutChangingFiles() {
        QTemporaryDir tmp;
        const auto missing = tmp.filePath("Moved Pack");
        const auto kept = tmp.filePath("Blocks & Items");
        const auto forgotten = tmp.filePath("Old Pack");
        QVERIFY(fixture(kept));
        QVERIFY(fixture(forgotten));
        const auto settings = tmp.filePath("recent.ini");
        qApp->setProperty("settingsFile", settings);
        Preferences prefs;
        prefs.recentProjects = {missing, kept, forgotten};
        QVERIFY(Settings(settings).save(prefs));
        QElapsedTimer timer; timer.start();
        Window window({}, {}, timer);
        window.show();
        auto welcome = window.findChild<QListWidget *>("welcomeRecentPacks");
        QCOMPARE(welcome->count(), 3);
        bool checked = false;
        QTimer::singleShot(50, &window, [&] {
            auto dialog = window.findChild<QDialog *>("recentPacksDialog");
            QVERIFY(dialog);
            const auto close = qScopeGuard([dialog] { dialog->reject(); });
            auto list = dialog->findChild<QListWidget *>("recentPackList");
            auto open = dialog->findChild<QPushButton *>("openRecentPack");
            auto remove = dialog->findChild<QPushButton *>("removeRecentPack");
            auto locate = dialog->findChild<QPushButton *>("locateRecentPack");
            auto undo = dialog->findChild<QPushButton *>("undoRecentChange");
            capture(*dialog, "recent-missing");
            QVERIFY(undo && !undo->isEnabled() && list->count() == 3 && !open->isEnabled() && locate->isEnabled());
            QVERIFY(dialog->findChild<QLabel *>("recentPackMessage")->text().contains("unavailable"));
            remove->click();
            list->setCurrentRow(1);
            remove->click();
            QVERIFY(list->count() == 1 && open->isEnabled());
            remove->click();
            QVERIFY(!list->count() && !open->isEnabled() && undo->isEnabled());
            auto empty = dialog->findChild<QLabel *>("recentPacksEmpty");
            QVERIFY(empty && empty->isVisible() && !list->isVisible());
            capture(*dialog, "recent-empty");
            QTest::keyClick(undo, Qt::Key_Z, Qt::ControlModifier);
            QTRY_COMPARE_WITH_TIMEOUT(list->count(), 1, 500);
            QVERIFY(list->isVisible() && !empty->isVisible());
            QVERIFY(list->currentRow() == 0 && open->isEnabled());
            undo->click();
            QCOMPARE(list->count(), 2);
            QCOMPARE(list->currentRow(), 1);
            undo->click();
            QCOMPARE(list->count(), 3);
            QVERIFY(!undo->isEnabled() && !open->isEnabled());
            remove->click();
            list->setCurrentRow(1);
            remove->click();
            checked = true;
        });
        welcome->itemActivated(welcome->item(0));
        QVERIFY(checked);
        QTRY_COMPARE(welcome->count(), 1);
        QCOMPARE(welcome->item(0)->data(Qt::UserRole).toString(), kept);
        QVERIFY(EditorTestAccess::project(window).isEmpty());
        QVERIFY(QFileInfo::exists(forgotten + "/assets/nova/textures/block/a.png"));
        QVERIFY(window.searchIndex().query(forgotten).isEmpty());
        QTimer::singleShot(50, &window, [&] {
            auto dialog = window.findChild<QDialog *>("recentPacksDialog");
            QVERIFY(dialog);
            dialog->findChild<QPushButton *>("openRecentPack")->click();
            if (dialog->isVisible())
                dialog->reject();
        });
        window.findChild<QPushButton *>("welcomeRecent")->click();
        QTRY_COMPARE(EditorTestAccess::project(window), kept);
        QTRY_VERIFY(!EditorTestAccess::busy(window));
        QVERIFY(window.close());
        QCOMPARE(Settings(settings).load().recentProjects, QStringList{kept});
    }
    void locateMovedPackReplacesTheMissingEntry() {
        QTemporaryDir tmp;
        const auto missing = tmp.filePath("Old location");
        const auto moved = tmp.filePath("New location");
        QVERIFY(fixture(moved));
        QStringList paths{missing, moved};
        const bool nonNative = QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
        QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
        const auto restore = qScopeGuard([nonNative] {
            QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, nonNative);
        });
        QTimer timer;
        timer.setInterval(50);
        int step = 0;
        bool restored = false;
        QElapsedTimer elapsed;
        elapsed.start();
        connect(&timer, &QTimer::timeout, this, [&] {
            auto dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog)
                return;
            if (elapsed.elapsed() > 5000) {
                dialog->reject();
                return;
            }
            if (auto chooser = qobject_cast<QFileDialog *>(dialog)) {
                chooser->setDirectory(moved);
                dialog->accept();
            } else if (step++ == 0) {
                QTimer::singleShot(0, dialog->findChild<QPushButton *>("locateRecentPack"), &QPushButton::click);
            } else if (step == 2) {
                dialog->findChild<QPushButton *>("undoRecentChange")->click();
                restored = paths == QStringList{missing, moved} && !dialog->findChild<QPushButton *>("openRecentPack")->isEnabled();
                QTimer::singleShot(0, dialog->findChild<QPushButton *>("locateRecentPack"), &QPushButton::click);
            } else {
                dialog->findChild<QPushButton *>("openRecentPack")->click();
                if (dialog->isVisible())
                    dialog->reject();
            }
        });
        timer.start();
        const auto chosen = recentPacksDialog(nullptr, paths, {}, missing);
        timer.stop();
        QVERIFY(restored);
        QCOMPARE(chosen, QDir(moved).canonicalPath());
        QCOMPARE(paths, QStringList{chosen});
        QVERIFY(!QFileInfo::exists(missing));
    }
    void newPackSuggestsFolderAndRespectsCustomPaths() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const auto custom = tmp.filePath("custom folder");
        QTimer::singleShot(50, this, [&] {
            auto dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            const auto close = qScopeGuard([dialog] {
                if (dialog->isVisible())
                    dialog->reject();
            });
            auto name = dialog->findChild<QLineEdit *>("projectName");
            auto dest = dialog->findChild<QLineEdit *>("projectDestination");
            auto ns = dialog->findChild<QLineEdit *>("projectNamespace");
            auto create = dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save);
            auto issue = dialog->findChild<QLabel *>("projectIssue");
            name->setText("Coastal Palette");
            QCOMPARE(dest->text(), QDir::home().filePath("Coastal Palette"));
            name->setText("../outside");
            QVERIFY(dest->text().isEmpty() && !create->isEnabled());
            name->setText("CON");
            QVERIFY(!create->isEnabled());
            name->setText("Coastal Palette");
            QVERIFY(create->isEnabled());
            capture(*dialog, "new-pack");
            dest->setText(tmp.path());
            create->click();
            QVERIFY(issue->isVisible() && issue->text().contains("already exists"));
            dest->setText(custom);
            name->setText("Coastal Nights");
            QCOMPARE(dest->text(), custom);
            ns->setText("Coastal Nights");
            QVERIFY(!create->isEnabled() && issue->text().contains("namespace"));
            capture(*dialog, "new-pack-error");
            ns->setText("coastal_nights");
            QVERIFY(create->isEnabled() && !issue->isVisible());
            create->click();
        });
        const auto result = newProjectDialog(nullptr);
        QCOMPARE(result.path, custom);
        QVERIFY(result.open);
        QVERIFY(QFileInfo::exists(custom + "/pack.mcmeta"));
        QVERIFY(QFileInfo(custom + "/assets/coastal_nights/textures/block").isDir());
    }
    void createWithoutOpeningKeepsTheCurrentWorkspace() {
        QTemporaryDir pack, output;
        QVERIFY(fixture(pack.path()) && output.isValid());
        qApp->setProperty("settingsFile", output.filePath("settings.ini"));
        QElapsedTimer timer;
        timer.start();
        Window window(pack.path(), {}, timer);
        window.show();
        QTRY_VERIFY(window.activeCanvas());
        auto canvas = window.activeCanvas();
        const auto destination = output.filePath("Another Pack");
        QTimer::singleShot(50, &window, [&] {
            auto dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            dialog->findChild<QLineEdit *>("projectDestination")->setText(destination);
            dialog->findChild<QCheckBox *>("projectOpenAfterCreation")->setChecked(false);
            dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
            if (dialog->isVisible())
                dialog->reject();
        });
        window.findChild<QAction *>("newProjectCommand")->trigger();
        QVERIFY(QFileInfo::exists(destination + "/pack.mcmeta"));
        QCOMPARE(EditorTestAccess::project(window), pack.path());
        QCOMPARE(window.activeCanvas(), canvas);
        QVERIFY(window.statusBar()->currentMessage().contains("Another Pack"));
        QVERIFY(window.close());
    }
    void propertyEditsPreserveCustomFormatsAndStructuredDescriptions() {
        QTemporaryDir pack;
        QFile metadata(pack.filePath("pack.mcmeta"));
        const QByteArray original = R"({"pack": {"description":"Old", "min_format":[75,0],
            "max_format":[97,1], "extra":"keep"}, "custom":{"value":23}})";
        QVERIFY(metadata.open(QIODevice::WriteOnly));
        QCOMPARE(metadata.write(original), original.size());
        metadata.close();
        auto edit = [&](std::function<void(QDialog *)> inspect) {
            QTimer::singleShot(50, this, [inspect] {
                auto dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                inspect(dialog);
                if (dialog->isVisible())
                    dialog->reject();
            });
            projectPropertiesDialog(nullptr, pack.path());
        };
        edit([&](QDialog *dialog) {
            auto field = dialog->findChild<QLineEdit *>("metadataDescription");
            auto source = dialog->findChild<QPlainTextEdit *>("metadataSource");
            auto version = dialog->findChild<QComboBox *>("metadataVersion");
            QCOMPARE(version->currentIndex(), -1);
            QCOMPARE(field->text(), "Old");
            field->setText("Preview only");
            QVERIFY(source->isReadOnly());
            dialog->findChild<QPushButton *>("revertMetadataFields")->click();
            QCOMPARE(field->text(), "Old");
            QVERIFY(!source->isReadOnly());
            field->setText("Preview only");
            dialog->findChild<QPushButton *>("applyMetadataFields")->click();
            QVERIFY(source->toPlainText().contains("Preview only"));
            source->undo();
            QCOMPARE(source->toPlainText().toUtf8(), original);
            QCOMPARE(field->text(), "Old");
            field->setText("New description");
            capture(*dialog, "properties-pending");
            dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
        });
        auto expected = QJsonDocument::fromJson(original).object();
        auto data = expected["pack"].toObject();
        data["description"] = "New description";
        expected["pack"] = data;
        QCOMPARE(Project::inspect(pack.path()).json, expected);
        const QJsonObject rich{{"text", QStringLiteral("Part\u00a0one")}, {"bold", true}};
        data["description"] = rich;
        expected["pack"] = data;
        edit([&](QDialog *dialog) {
            auto field = dialog->findChild<QLineEdit *>("metadataDescription");
            auto source = dialog->findChild<QPlainTextEdit *>("metadataSource");
            auto version = dialog->findChild<QComboBox *>("metadataVersion");
            source->setPlainText("{\n  \"pack\": ?");
            QVERIFY(!field->isEnabled() && !version->isEnabled());
            QVERIFY(dialog->findChild<QLabel *>("metadataDiagnostics")->text().contains("Line 2"));
            QCOMPARE(source->extraSelections().size(), 1);
            QCOMPARE(source->extraSelections().first().cursor.blockNumber(), 1);
            source->setPlainText(QString::fromUtf8(QJsonDocument(expected).toJson()));
            QVERIFY(source->extraSelections().isEmpty());
            QVERIFY(!field->isEnabled() && version->isEnabled());
            version->setCurrentIndex(version->findText("Java 1.21.11", Qt::MatchStartsWith));
            dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
        });
        data["min_format"] = QJsonArray{75, 0};
        data["max_format"] = QJsonArray{75, 0};
        expected["pack"] = data;
        QCOMPARE(Project::inspect(pack.path()).json, expected);
        // The single-line field is limited to 32,767 characters. A version
        // change must preserve descriptions that only fit in the JSON editor.
        data["description"] = QString(33000, 'x');
        expected["pack"] = data;
        edit([&](QDialog *dialog) {
            auto field = dialog->findChild<QLineEdit *>("metadataDescription");
            auto source = dialog->findChild<QPlainTextEdit *>("metadataSource");
            auto version = dialog->findChild<QComboBox *>("metadataVersion");
            source->setPlainText(QString::fromUtf8(QJsonDocument(expected).toJson()));
            QVERIFY(!field->isEnabled() && !source->isReadOnly());
            version->setCurrentIndex(version->findText("Java 26.3", Qt::MatchStartsWith));
            dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
        });
        data["min_format"] = QJsonArray{97, 1};
        data["max_format"] = QJsonArray{97, 1};
        expected["pack"] = data;
        QCOMPARE(Project::inspect(pack.path()).json, expected);
    }
    void reopenClosedTabsInOrderAndForgetOnProjectSwitch() {
        QTemporaryDir pack, next, settings;
        QVERIFY(fixture(pack.path()));
        QVERIFY(fixture(next.path()));
        qApp->setProperty("settingsFile", settings.filePath("settings.ini"));
        QElapsedTimer timer;
        timer.start();
        Window window(pack.path(), {}, timer);
        window.show();
        QTRY_VERIFY_WITH_TIMEOUT(window.activeCanvas(), 10000);
        auto tabs = window.findChild<QTabWidget *>("editorTabs");
        auto close = window.findChild<QAction *>("closeDocumentCommand");
        auto reopen = window.findChild<QAction *>("reopenClosedTab");
        QVERIFY(tabs && close && reopen && close->isEnabled() && !reopen->isEnabled());
        QCOMPARE(reopen->shortcut(), QKeySequence("Ctrl+Shift+T"));
        const QString texture = "assets/nova/textures/block/a.png";
        const QString model = "assets/nova/models/block/a.json";
        QTRY_VERIFY_WITH_TIMEOUT(EditorTestAccess::panel(window)->catalog()->editable(model), 10000);
        window.searchIndex().openAsset(model);
        QCOMPARE(tabs->count(), 2);
        emit tabs->tabCloseRequested(0);
        QVERIFY(reopen->isEnabled());
        reopen->trigger();
        QCOMPARE(tabs->currentIndex(), 0);
        QCOMPARE(tabs->count(), 2);
        QVERIFY(window.activeCanvas());
        QCOMPARE(window.activeCanvas()->document->path, pack.filePath(texture));
        QVERIFY(!reopen->isEnabled());
        close->trigger();
        close->trigger();
        QCOMPARE(tabs->count(), 0);
        QVERIFY(!close->isEnabled());
        reopen->trigger();
        QCOMPARE(tabs->count(), 1);
        QCOMPARE(tabs->tabToolTip(0), model);
        QVERIFY(reopen->isEnabled());
        window.searchIndex().openAsset(texture);
        QCOMPARE(tabs->count(), 2);
        QVERIFY(!reopen->isEnabled());
        close->trigger();
        QVERIFY(reopen->isEnabled());
        auto path = window.findChild<QLineEdit *>("projectPath");
        path->setText(next.path());
        emit path->returnPressed();
        QVERIFY(!reopen->isEnabled());
        QTRY_VERIFY_WITH_TIMEOUT(window.activeCanvas(), 10000);
        QCOMPARE(window.activeCanvas()->document->path, next.filePath(texture));
        QVERIFY(window.close());
    }
    void closeSavedTabsPreservesEditsAndReopenOrder() {
        QTemporaryDir pack, settings;
        QVERIFY(fixture(pack.path()));
        const QString dir = "assets/nova/textures/block/";
        const QString model = "assets/nova/models/block/a.json";
        for (const auto name : {"b.png", "c.png", "d.png"})
            QVERIFY(image().save(pack.filePath(dir + name)));
        qApp->setProperty("settingsFile", settings.filePath("settings.ini"));
        QElapsedTimer timer;
        timer.start();
        Window window(pack.path(), {}, timer);
        window.show();
        QTRY_VERIFY(window.activeCanvas());
        auto tabs = window.findChild<QTabWidget *>("editorTabs");
        auto bar = tabs->tabBar();
        QTRY_VERIFY(EditorTestAccess::panel(window)->catalog()->editable(model));
        window.searchIndex().openAsset(dir + "a.png");
        window.searchIndex().openAsset(dir + "b.png");
        auto keep = window.activeCanvas();
        window.searchIndex().openAsset(dir + "c.png");
        auto edited = window.activeCanvas();
        edited->document->draw({0, 0}, {1, 1}, qRgb(255, 0, 0));
        edited->document->finish();
        edited->changed();
        window.searchIndex().openAsset(dir + "d.png");
        window.searchIndex().openAsset(model);
        QCOMPARE(tabs->count(), 5);
        auto choose = [&](int index, const QString &title, bool enabled = true) {
            bool found = false;
            QTimer::singleShot(0, &window, [&] {
                auto menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
                if (!menu)
                    return;
                for (auto action : menu->actions()) {
                    if (action->text() != title || action->isEnabled() != enabled)
                        continue;
                    found = true;
                    if (enabled) {
                        menu->setActiveAction(action);
                        capture(*menu, "tab-commands");
                        QTest::keyClick(menu, Qt::Key_Return);
                        return;
                    }
                }
                menu->close();
            });
            emit bar->customContextMenuRequested(bar->tabRect(index).center());
            QVERIFY2(found, qPrintable(title));
        };
        Answer cancel(QMessageBox::Cancel);
        choose(1, "Close Saved Tabs to the Right (2)");
        QCOMPARE(tabs->count(), 3);
        QCOMPARE(window.activeCanvas(), keep);
        QCOMPARE(tabs->widget(2), edited);
        choose(1, "Close Saved Tabs to the Right (0)", false);
        auto reopen = window.findChild<QAction *>("reopenClosedTab");
        reopen->trigger();
        QCOMPARE(tabs->currentIndex(), 3);
        QVERIFY(window.activeCanvas()->document->path.endsWith("d.png"));
        reopen->trigger();
        QCOMPARE(tabs->currentIndex(), 4);
        QCOMPARE(tabs->tabToolTip(4), model);
        tabs->setCurrentWidget(edited);
        choose(1, "Close Other Saved Tabs (3)");
        QCOMPARE(tabs->count(), 2);
        QCOMPARE(tabs->widget(0), keep);
        QCOMPARE(window.activeCanvas(), edited);
        QVERIFY(edited->document->modified());
        choose(0, "Close Other Saved Tabs (0)", false);
        QCOMPARE(cancel.count, 0);
        cancel.stop();
        Answer discard(QMessageBox::Discard);
        QVERIFY(window.close());
        QCOMPARE(discard.count, 1);
    }
    void reopeningRespectsDiscardCancelAndMissingFiles() {
        QTemporaryDir pack, settings;
        QVERIFY(fixture(pack.path()));
        const QString original = "assets/nova/textures/block/a.png";
        const QString other = "assets/nova/textures/block/b.png";
        QVERIFY(image().save(pack.filePath(other)));
        qApp->setProperty("settingsFile", settings.filePath("settings.ini"));
        QElapsedTimer timer;
        timer.start();
        Window window(pack.path(), {}, timer);
        window.show();
        QTRY_VERIFY_WITH_TIMEOUT(window.activeCanvas(), 10000);
        auto close = window.findChild<QAction *>("closeDocumentCommand");
        auto reopen = window.findChild<QAction *>("reopenClosedTab");
        window.searchIndex().openAsset(original);
        auto canvas = window.activeCanvas();
        canvas->document->draw({0, 0}, {1, 1}, qRgb(255, 0, 0));
        canvas->document->finish();
        canvas->changed();
        {
            Answer answer(QMessageBox::Cancel);
            close->trigger();
            QCOMPARE(answer.count, 1);
            QCOMPARE(window.activeCanvas(), canvas);
            QVERIFY(!reopen->isEnabled());
        }
        {
            Answer answer(QMessageBox::Discard);
            close->trigger();
            QCOMPARE(answer.count, 1);
        }
        QVERIFY(reopen->isEnabled());
        window.searchIndex().openAsset(other);
        close->trigger();
        QVERIFY(QFile::remove(pack.filePath(other)));
        reopen->trigger();
        QVERIFY(window.activeCanvas());
        auto doc = window.activeCanvas()->document;
        QCOMPARE(doc->path, pack.filePath(original));
        QCOMPARE(doc->image.pixelColor(0, 0), QColor(Qt::darkCyan));
        QVERIFY(!doc->modified());
        QVERIFY(!reopen->isEnabled());
        close->trigger();
        QVERIFY(QFile::remove(pack.filePath(original)));
        reopen->trigger();
        QVERIFY(!window.activeCanvas());
        QVERIFY(!reopen->isEnabled());
        QVERIFY(window.close());
    }
    void duplicateTabsShowDistinctFoldersUntilClosed() {
        QTemporaryDir pack, settings;
        const QString first = "assets/a/textures/block/stone.png";
        const QString second = "assets/b/textures/block/stone.png";
        for (const auto &path : {first, second}) {
            QVERIFY(QDir().mkpath(QFileInfo(pack.filePath(path)).absolutePath()));
            QVERIFY(image().save(pack.filePath(path)));
        }
        qApp->setProperty("settingsFile", settings.filePath("settings.ini"));
        QElapsedTimer timer;
        timer.start();
        Window window(pack.path(), {}, timer);
        window.show();
        auto tabs = window.findChild<QTabWidget *>("editorTabs");
        QTRY_COMPARE(tabs->count(), 1);
        QCOMPARE(tabs->tabText(0), "stone.png");
        const auto search = window.searchIndex();
        search.openAsset(first);
        search.openAsset(second);
        QCOMPARE(tabs->count(), 2);
        QCOMPARE(tabs->tabText(tabs->currentIndex()), "stone.png · b");
        auto canvas = window.activeCanvas();
        QVERIFY(canvas);
        canvas->document->draw({0, 0}, {1, 1}, qRgb(255, 0, 0));
        canvas->document->finish();
        canvas->changed();
        QCOMPARE(tabs->tabText(tabs->currentIndex()), "stone.png · b  ●");
        tabs->tabBar()->moveTab(tabs->currentIndex(), 0);
        QCOMPARE(tabs->tabText(1), "stone.png · a");
        emit tabs->tabCloseRequested(1);
        QCOMPARE(tabs->tabText(0), "stone.png  ●");
        QCOMPARE(window.activeCanvas(), canvas);
        EditorTestAccess::save(window);
        QVERIFY(!canvas->document->modified());
        QCOMPARE(tabs->tabText(0), "stone.png");
        QVERIFY(window.close());
    }
    void compactAndNormalWorkspaceGallery_data() {
        QTest::addColumn<bool>("dark");
        QTest::newRow("dark") << true;
        QTest::newRow("light") << false;
    }
    void compactAndNormalWorkspaceGallery() {
        QFETCH(bool, dark);
        QTemporaryDir tmp;
        qApp->setProperty("settingsFile", tmp.path() + "/settings.ini");
        Preferences preferences; preferences.dark = dark;
        QVERIFY(Settings(tmp.path() + "/settings.ini").save(preferences));
        QElapsedTimer timer; timer.start();
        Window window({}, {}, timer); window.show();
        QTest::qWait(100);
        QVERIFY(!window.windowIcon().pixmap(32, 32).isNull());
        for (const auto name : {"welcomeLogo", "toolbarLogo"}) {
            const auto logo = window.findChild<QLabel *>(name);
            QVERIFY(logo);
            QVERIFY(!logo->pixmap().isNull());
            QCOMPARE(logo->accessibleName(), "Nova Studio logo");
        }
        QTRY_COMPARE(window.focusWidget(), window.findChild<QPushButton *>("welcomeCreate"));
        capture(window, dark ? "welcome-normal-dark" : "welcome-normal-light");
        window.resize(800, 550); QTest::qWait(60);
        capture(window, dark ? "welcome-compact-dark" : "welcome-compact-light");
        auto welcome = window.findChild<QScrollArea *>("welcomeActions");
        QVERIFY(welcome);
        auto status = window.statusBar();
        auto hint = window.findChild<QLabel *>("statusToolHint");
        QVERIFY(status->height() < 3 * status->fontMetrics().lineSpacing());
        QVERIFY(!status->currentMessage().isEmpty());
        QVERIFY(!hint->isVisible());
        status->clearMessage();
        QTRY_VERIFY(hint->isVisible());
        QVERIFY(status->height() < 3 * status->fontMetrics().lineSpacing());
        status->showMessage("Ready");
        QVERIFY(!hint->isVisible());
        QCOMPARE(welcome->horizontalScrollBar()->maximum(), 0);
        QVERIFY(!window.findChild<QPushButton *>("welcomeRecent")->isVisible());
        for (auto name : {"welcomeCreate", "welcomeOpen", "welcomeGettingStarted"}) {
            auto button = window.findChild<QPushButton *>(name);
            QVERIFY(button);
            welcome->ensureWidgetVisible(button);
            QVERIFY(button->height() >= button->sizeHint().height());
            QVERIFY(welcome->viewport()->rect().contains(
                QRect(button->mapTo(welcome->viewport(), QPoint()), button->size())));
        }
        QVERIFY(window.close());
    }
    void helpAndAccessibleAssetControls() {
        QTemporaryDir tmp;
        qApp->setProperty("settingsFile", tmp.path() + "/settings.ini");
        QElapsedTimer timer; timer.start();
        Window window({}, {}, timer); window.show();
        QCOMPARE(window.findChild<QLineEdit *>("assetSearch")->accessibleName(),
                 QString("Search project assets"));
        QCOMPARE(window.findChild<QTreeView *>("assetTree")->accessibleName(), QString("Project assets"));
        auto help = window.findChild<QAction *>("gettingStartedCommand");
        QVERIFY(help); QCOMPARE(help->shortcut(), QKeySequence::HelpContents);
        window.findChild<QPushButton *>("welcomeGettingStarted")->click();
        auto dialog = window.findChild<QDialog *>("gettingStartedDialog");
        QVERIFY(dialog && dialog->isVisible());
        QVERIFY(!dialog->isModal());
        auto guide = dialog->findChild<QTextBrowser *>();
        auto search = dialog->findChild<QLineEdit *>("guideSearch");
        auto topics = dialog->findChild<QComboBox *>("guideTopic");
        auto panel = dialog->findChild<QPushButton *>("guideOpenPanel");
        QVERIFY(topics && panel);
        QVERIFY(guide->toPlainText().contains("Ctrl+S"));
        capture(*dialog, "getting-started");
        topics->setCurrentIndex(topics->findText("Time an animation"));
        QVERIFY(guide->toPlainText().contains("Mixed"));
        QVERIFY(!guide->toPlainText().contains("Work with layers"));
        search->setText("TABS unsaved");
        QCOMPARE(topics->count(), 2);
        QCOMPARE(topics->currentIndex(), 0);
        QVERIFY(guide->extraSelections().size() >= 2);
        QVERIFY(!panel->isVisible());
        QTest::keyClick(search, Qt::Key_Return);
        QVERIFY(dialog->isVisible());
        QVERIFY(guide->toPlainText().contains("Ctrl+P"));
        QVERIFY(guide->toPlainText().contains("Ctrl+Shift+T"));
        QVERIFY(!guide->toPlainText().contains("Edit and save"));
        help->trigger();
        QCOMPARE(window.findChildren<QDialog *>("gettingStartedDialog").size(), 1);
        QCOMPARE(search->text(), "TABS unsaved");
        search->setText("safe fixes");
        QVERIFY(guide->toPlainText().contains("F8"));
        search->setText("layers rename");
        QVERIFY(guide->toPlainText().contains("Move Layer to Top"));
        search->setText("color");
        const auto highlights = guide->extraSelections().size();
        QVERIFY(highlights > 0);
        search->setText(QString("color COLOUR ").repeated(100));
        QCOMPARE(guide->extraSelections().size(), highlights);
        QVERIFY(guide->toPlainText().contains("Choose colours"));
        search->setText("nothing-matches");
        QVERIFY(!topics->isEnabled());
        QVERIFY(guide->toPlainText().contains("No matching topics"));
        QTRY_VERIFY(dialog->isActiveWindow());
        QTest::keyClick(search, Qt::Key_Escape);
        QVERIFY(dialog->isVisible() && search->text().isEmpty());
        QVERIFY(guide->toPlainText().contains("Edit and save"));
        QVERIFY(guide->toPlainText().contains("Ctrl+S"));
        QVERIFY(topics->isEnabled());
        QVERIFY(guide->extraSelections().isEmpty());
        dialog->close();
        QVERIFY(window.close());
    }
    void guideOpensMatchingEditorPanel() {
        QTemporaryDir pack, settings;
        QVERIFY(fixture(pack.path()));
        qApp->setProperty("settingsFile", settings.filePath("guide.ini"));
        QElapsedTimer timer;
        timer.start();
        Window window(pack.path(), {}, timer);
        window.show();
        QTRY_VERIFY(window.activeCanvas());
        const auto document = window.activeCanvas()->document;
        for (auto [query, name] : {std::pair{"palette hex", "colors"}, {"History saved step", "history"},
                                  {"layers rename", "layers"}, {"Minecraft ID", "assets"}}) {
            auto dock = window.findChild<QDockWidget *>(name);
            QVERIFY(dock);
            dock->hide();
            window.findChild<QAction *>("gettingStartedCommand")->trigger();
            QPointer<QDialog> guide = window.findChild<QDialog *>("gettingStartedDialog");
            QVERIFY(guide);
            guide->findChild<QLineEdit *>("guideSearch")->setText(query);
            if (QString(name) == "assets") {
                auto topics = guide->findChild<QComboBox *>("guideTopic");
                topics->setCurrentIndex(topics->findText("Find an asset or open tab"));
            }
            auto panel = guide->findChild<QPushButton *>("guideOpenPanel");
            QVERIFY(panel->isVisible());
            QCOMPARE(panel->text(), "Show " + dock->windowTitle());
            QTRY_VERIFY(panel->width() >= panel->sizeHint().width());
            if (QString(name) == "colors")
                capture(*guide, "guide-colours");
            panel->click();
            QTRY_VERIFY(guide.isNull());
            // Opaque children can cover the entire dock. Check what a click in
            // its centre would actually reach, including when two panels share tabs.
            QTRY_VERIFY(dock->isVisible() && dock->isAncestorOf(window.childAt(dock->geometry().center())));
            QCOMPARE(window.activeCanvas()->document, document);
            QVERIFY(!document->modified());
        }
        window.findChild<QAction *>("gettingStartedCommand")->trigger();
        auto guide = window.findChild<QDialog *>("gettingStartedDialog");
        guide->findChild<QLineEdit *>("guideSearch")->setText("layers rename");
        auto show = guide->findChild<QPushButton *>("guideOpenPanel");
        QVERIFY(show->isVisible());
        window.findChild<QAction *>("closeProjectCommand")->trigger();
        QVERIFY(!show->isVisible());
        guide->close();
        QVERIFY(window.close());
    }
    void problemsPreviewHighlightsMalformedJsonAndFindsText() {
        QTemporaryDir pack, settings;
        QVERIFY(fixture(pack.path()));
        const auto path = pack.filePath("assets/nova/models/block/broken.json");
        const QByteArray bytes = "{\n  \"parent\": \"block/cube_all\",\n  \"textures\": ?\n}";
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(bytes), bytes.size());
        file.close();
        qApp->setProperty("settingsFile", settings.filePath("settings.ini"));
        QElapsedTimer timer;
        timer.start();
        Window window(pack.path(), {}, timer);
        window.show();
        QTRY_VERIFY(window.activeCanvas());
        window.findChild<QAction *>("validateResources")->trigger();
        auto list = window.findChild<QTreeWidget *>("problemsList");
        QVERIFY(list);
        QTRY_VERIFY(!list->findItems("Malformed JSON", Qt::MatchContains, 3).isEmpty());
        auto item = list->findItems("Malformed JSON", Qt::MatchContains, 3).first();
        list->setCurrentItem(item);
        bool inspected = false;
        QTimer::singleShot(70, &window, [&] {
            auto dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            auto close = qScopeGuard([dialog] { dialog->reject(); });
            QCOMPARE(dialog->objectName(), "problemSourceDialog");
            auto source = dialog->findChild<QPlainTextEdit *>("problemSource");
            auto find = dialog->findChild<QLineEdit *>("problemSourceFind");
            auto status = dialog->findChild<QLabel *>("problemSourceStatus");
            QVERIFY(dialog->findChild<QLabel *>("problemSourceMessage")->text().contains("Malformed JSON"));
            QVERIFY(source->isReadOnly());
            QCOMPARE(source->textCursor().blockNumber(), 2);
            QCOMPARE(source->extraSelections().size(), 1);
            QCOMPARE(status->text(), "Line 3 of 4");
            capture(*dialog, "problem-source");
            auto numbers = source->findChild<QWidget *>("jsonLineNumbers");
            QVERIFY(numbers && numbers->isVisible());
            QVERIFY(numbers->geometry().right() < source->viewport()->geometry().left());
            const auto second = source->document()->findBlockByNumber(1);
            QVERIFY(!second.layout()->formats().isEmpty());
            const int y = source->cursorRect(QTextCursor(second)).center().y();
            QTest::mouseClick(numbers, Qt::LeftButton, {}, QPoint(numbers->width() / 2, y));
            QCOMPARE(source->textCursor().selectedText(), second.text());
            QTest::keyClick(source, Qt::Key_F, Qt::ControlModifier);
            QCOMPARE(dialog->focusWidget(), find);
            find->setText("PARENT");
            QTest::keyClick(find, Qt::Key_Return);
            QVERIFY(dialog->isVisible());
            QCOMPARE(source->textCursor().selectedText(), "parent");
            QCOMPARE(status->text(), "Line 2 of 4");
            find->setText("absent");
            QTest::keyClick(find, Qt::Key_Return);
            QVERIFY(status->text().contains("No matches"));
            dialog->findChild<QPushButton *>("jumpToIssue")->click();
            QCOMPARE(source->textCursor().blockNumber(), 2);
            QCOMPARE(status->text(), "Line 3 of 4");
            inspected = true;
        });
        emit list->itemActivated(item, 3);
        QVERIFY(inspected);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), bytes);
        QVERIFY(window.close());
    }
    void diagnosticExportAndFailure() {
        QTemporaryDir tmp;
        const auto path = tmp.path() + "/diagnostics.json";
        QString error;
        QVERIFY(diagnostics::exportReport(path, &error));
        QFile file(path); QVERIFY(file.open(QIODevice::ReadOnly));
        const auto bytes = file.readAll();
        QVERIFY(bytes.size() < 96 * 1024);
        const auto json = QJsonDocument::fromJson(bytes).object();
        QCOMPARE(json["format"].toString(), QString("nova-local-diagnostics"));
        QCOMPARE(json["application_version"].toString(), QString("0.3.0"));
        QVERIFY(!json["source_revision"].toString().isEmpty());
        QVERIFY(!json["automatic_upload"].toBool(true));
        QVERIFY(!json.contains("environment")); QVERIFY(!json.contains("project"));
        QVERIFY(!diagnostics::exportReport(tmp.path() + "/missing/diagnostics.json", &error));
        QVERIFY(!error.isEmpty());
    }
    void diagnosticLogBudgetAndRotation() {
        QTemporaryDir tmp;
        struct RestoreHandler {
            QtMessageHandler previous = qInstallMessageHandler(nullptr);
            ~RestoreHandler() { qInstallMessageHandler(previous); }
        } restore;
        QVERIFY(diagnostics::start(tmp.path()));
        QFile file(diagnostics::logPath());
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Append));
        const qint64 limit = 1024 * 1024;
        const auto padding = QByteArray(int(limit - 128 - file.size()), 'x');
        QCOMPARE(file.write(padding), qint64(padding.size()));
        file.close();
        const auto before = QFileInfo(file).size();
        qWarning().noquote() << QString(1024, 'y');
        // A message that would pass the limit rotates the log instead of being dropped.
        QFile previous(tmp.path() + "/studio-previous.log");
        QCOMPARE(QFileInfo(previous).size(), before);
        QVERIFY(QFileInfo(file).size() > 1024);
        qWarning("small test message");
        QVERIFY(QFileInfo(file).size() <= limit);
        QVERIFY(file.open(QIODevice::ReadOnly));
        auto current = file.readAll(); file.close();
        QVERIFY(current.contains(QByteArray(1024, 'y')));
        QVERIFY(current.contains("small test message"));
        // A second rotation replaces the earlier previous log.
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Append));
        const auto second = QByteArray(int(limit - 128 - current.size()), 'x');
        QCOMPARE(file.write(second), qint64(second.size()));
        file.close();
        qWarning().noquote() << QString(1024, 'w');
        QCOMPARE(QFileInfo(previous).size(), limit - 128);
        QVERIFY(QFileInfo(file).size() < 4096);
        // Restarting also rotates a log that is already half full.
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Append));
        const auto half = QByteArray(int(limit / 2), 'z');
        QCOMPARE(file.write(half), qint64(half.size()));
        file.close();
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto expected = file.readAll(); file.close();
        QVERIFY(diagnostics::start(tmp.path()));
        QVERIFY(previous.open(QIODevice::ReadOnly));
        QCOMPARE(previous.readAll(), expected);
        QVERIFY(QFileInfo(diagnostics::logPath()).size() < 4096);
    }
    void nativeExceptionContextIsLocalAndBounded() {
        QTemporaryDir tmp;
        QProcess child;
        child.setProcessChannelMode(QProcess::MergedChannels);
        child.start(QCoreApplication::applicationDirPath() + "/nova-diagnostics-crash-probe.exe", {tmp.path()});
        QVERIFY(child.waitForFinished(10000));
        QVERIFY(child.exitCode() != 0);
        QFile context(tmp.path() + "/native-crash-context.txt");
        QVERIFY(context.open(QIODevice::ReadOnly));
        const auto bytes = context.readAll();
        QVERIFY(bytes.size() < 512);
        QVERIFY(bytes.contains("Nova Studio 0.3.0 source="));
        QVERIFY(bytes.contains("native exception=0xE0424E56 address=0x"));
    }
};
QTEST_MAIN(Phase3Tests)
#include "phase3_test.moc"
