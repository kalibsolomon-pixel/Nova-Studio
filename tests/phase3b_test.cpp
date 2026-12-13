// SPDX-License-Identifier: GPL-3.0-or-later
// Phase 3-B workspace and interaction regression tests: task workspaces never
// touch documents, layouts persist and recover, every existing feature stays
// reachable from the menu bar (and therefore the command palette), shortcuts
// are unambiguous and destructive keys are scoped to the document area.
#include "layers.h"
#include "modelpanel.h"
#include "panels.h"
#include "creation.h"
#include "imageops.h"
#include "theme.h"
#include "window.h"
#include <QtTest>
#include <QtWidgets>

namespace nova {
class EditorTestAccess {
  public:
    static bool busy(Window &w) { return w.indexBusy; }
    static QDockWidget *dock(Window &w, const char *name) { return w.findChild<QDockWidget *>(name); }
    static Preferences &preferences(Window &w) { return w.preferences; }
    static ModelPanel *models(Window &w) { return w.modelPanel; }
    static void related(Window &w, const QString &path) { w.showRelatedAssets(path); }
    static void openTexture(Window &w, const QString &path) { w.openTexture(path); }
    static QByteArray layout(Window &w) { return w.currentLayout(); }
    static void closeTexture(Window &w) { emit w.tabs->tabCloseRequested(w.tabs->currentIndex()); }
};
} // namespace nova
using namespace nova;

namespace {
QString makePack(const QString &root) {
    QDir().mkpath(root + "/assets/nova/textures/block");
    QDir().mkpath(root + "/assets/nova/models/block");
    QFile meta(root + "/pack.mcmeta");
    if (!meta.open(QIODevice::WriteOnly))
        qFatal("Cannot create the 3-B fixture pack.mcmeta");
    meta.write(R"({"pack":{"pack_format":46,"description":"3-B"}})");
    for (int i = 0; i < 3; ++i) {
        QImage image(16, 16, QImage::Format_RGBA8888);
        image.fill(QColor::fromHsv(i * 90, 160, 200));
        savePng(root + QString("/assets/nova/textures/block/t%1.png").arg(i), image);
    }
    QFile model(root + "/assets/nova/models/block/m.json");
    if (!model.open(QIODevice::WriteOnly))
        qFatal("Cannot create the 3-B fixture model");
    model.write(R"({"parent":"block/cube_all","textures":{"all":"nova:block/t0"}})");
    return root;
}
class Answer : public QTimer {
  public:
    Answer(QMessageBox::StandardButton choice) {
        setInterval(20);
        connect(this, &QTimer::timeout, this, [choice] {
            if (auto box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
                if (auto button = box->button(choice))
                    button->click();
        });
        start();
    }
};
// Raised panels only: Qt parks non-current tabbed docks off-screen but visible.
bool shown(QDockWidget *dock) { return dock->isVisible() && !dock->visibleRegion().isEmpty(); }
bool reachable(QMenu *menu, QAction *target) {
    for (auto a : menu->actions()) {
        if (a == target)
            return true;
        if (a->menu() && reachable(a->menu(), target))
            return true;
    }
    return false;
}
bool inMenuBar(QMainWindow &window, QAction *target) {
    for (auto a : window.menuBar()->actions())
        if (a == target || (a->menu() && reachable(a->menu(), target)))
            return true;
    return false;
}
} // namespace

class Phase3BTests : public QObject {
    Q_OBJECT
    QTemporaryDir temporary;
    std::unique_ptr<Window> open(const QString &settings, const QString &project = {}) {
        // Each test gets its own settings folder (and therefore its own recovery store).
        qApp->setProperty("settingsFile", temporary.filePath(QFileInfo(settings).baseName() + "/" + settings));
        QElapsedTimer timer;
        timer.start();
        auto window = std::make_unique<Window>(project, QString(), timer);
        window->resize(1280, 800);
        window->show();
        if (!QTest::qWaitForWindowExposed(window.get()))
            return {};
        if (!project.isEmpty()) {
            QElapsedTimer wait;
            wait.start();
            while ((EditorTestAccess::busy(*window) || !window->activeCanvas()) && wait.elapsed() < 10000)
                QTest::qWait(20);
            QTest::qWait(30); // initial fit-to-view runs on the next event-loop turn
        }
        return window;
    }

  private slots:
    void createMissingReference() {
        const auto pack = makePack(temporary.filePath("missing-reference"));
        const auto source = QString("assets/nova/models/block/orphan.json");
        QFile file(pack + '/' + source);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(R"({"textures":{"all":"nova:block/ruby"}})");
        file.close();
        auto window = open("missing-reference.ini", pack);
        QVERIFY(window && window->activeCanvas());
        const auto path = QString("assets/nova/textures/block/ruby.png");
        QTRY_VERIFY(EditorTestAccess::models(*window)->catalog()->dependencies(source).contains(path));
        EditorTestAccess::related(*window, source);
        auto dialog = window->findChild<QDialog *>("relatedAssetsDialog");
        auto list = dialog->findChild<QListWidget *>("relatedAssetsList");
        auto create = dialog->findChild<QPushButton *>("relatedAssetsCreate");
        QVERIFY(!list->findItems(path, Qt::MatchContains).isEmpty());
        list->setCurrentItem(list->findItems(path, Qt::MatchContains).first());
        QVERIFY(create->isVisible());
        QVERIFY(!dialog->findChild<QPushButton *>("relatedAssetsOpen")->isEnabled());
        QTimer::singleShot(50, window.get(), [&] {
            auto form = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(form);
            auto close = qScopeGuard([form] { if (form->isVisible()) form->reject(); });
            QCOMPARE(form->findChild<QComboBox *>("assetType")->currentText(), "Texture template");
            QCOMPARE(form->findChild<QLineEdit *>("assetIdentifier")->text(), "nova:block/ruby");
            auto apply = form->findChild<QPushButton *>("createAssetApply");
            QTRY_VERIFY(apply->isEnabled());
            QVERIFY(!QFileInfo::exists(pack + '/' + path));
            apply->click();
        });
        create->click();
        QVERIFY(QFileInfo::exists(pack + '/' + path));
        QCOMPARE(window->activeCanvas()->document->path, pack + '/' + path);
        QVERIFY(!create->isVisible());
        QVERIFY(dialog->findChild<QPushButton *>("relatedAssetsOpen")->isEnabled());
    }
    void exploreRelatedBeyondFirstPage() {
        const auto pack = makePack(temporary.filePath("related-navigation"));
        for (int i = 0; i < 78; ++i) {
            QFile file(pack + QString("/assets/nova/models/block/tile_%1.json").arg(i, 2, 10, QChar('0')));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(R"({"textures":{"all":"nova:block/t1"}})");
        }
        auto window = open("reference-pages.ini", pack);
        QVERIFY(window && window->activeCanvas());
        const auto origin = window->activeCanvas()->document;
        const auto texture = QString("assets/nova/textures/block/t1.png");
        QTRY_COMPARE(EditorTestAccess::models(*window)->catalog()->dependents(texture, false).size(), 78);
        EditorTestAccess::related(*window, texture);
        auto dialog = window->findChild<QDialog *>("relatedAssetsDialog");
        QVERIFY(dialog);
        auto list = dialog->findChild<QListWidget *>("relatedAssetsList");
        auto search = dialog->findChild<QLineEdit *>("relatedAssetsFilter");
        auto path = dialog->findChild<QLabel *>("relatedAssetsPath");
        auto previous = dialog->findChild<QPushButton *>("relatedAssetsPrevious");
        auto explore = dialog->findChild<QPushButton *>("relatedAssetsExplore");
        QCOMPARE(list->count(), 64);
        dialog->findChild<QPushButton *>("relatedAssetsPageNext")->click();
        QCOMPARE(list->count(), 14);
        list->setCurrentRow(13);
        explore->click();
        QVERIFY(path->text().endsWith("tile_77.json"));
        QVERIFY(!list->findItems(texture, Qt::MatchContains).isEmpty());
        previous->click();
        QCOMPARE(list->currentRow(), 13);
        QCOMPARE(list->count(), 14);
        search->setText("USES tile_74");
        QCOMPARE(list->count(), 1);
        QVERIFY(list->currentItem()->text().contains("tile_74.json"));
        explore->click();
        QVERIFY(path->text().endsWith("tile_74.json"));
        QVERIFY(search->text().isEmpty());
        previous->click();
        QCOMPARE(search->text(), "USES tile_74");
        QCOMPARE(path->text(), texture);
        QCOMPARE(window->activeCanvas()->document, origin);
        search->setText("missing item");
        QVERIFY(!explore->isEnabled());
        search->clear();
        QTest::qWait(60);
        if (qEnvironmentVariableIsSet("NOVA_AGENT_EVIDENCE"))
            dialog->grab().save(qEnvironmentVariable("NOVA_AGENT_EVIDENCE") + "/related-pages.png");
        dialog->close();
    }
    void useOperationInBatch() {
        const auto pack = makePack(temporary.filePath("operation-batch"));
        auto window = open("batch-operation.ini", pack);
        QVERIFY(window && window->activeCanvas());
        const auto doc = window->activeCanvas()->document;
        const auto before = doc->image;
        auto adjust = window->findChild<QAction *>("op-hue_saturation");
        QVERIFY(adjust && adjust->isEnabled());
        bool transferred = false;
        QTimer::singleShot(60, window.get(), [&] {
            auto dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            auto close = qScopeGuard([dialog] { if (dialog->isVisible()) dialog->reject(); });
            QCOMPARE(dialog->objectName(), "operationDialog");
            dialog->findChild<QSpinBox *>("param-hue")->setValue(74);
            auto batch = dialog->findChild<QPushButton *>("operationBatch");
            QVERIFY(batch && batch->isVisible());
            QTRY_VERIFY(batch->isEnabled());
            QTimer::singleShot(80, window.get(), [&] {
                auto form = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                QVERIFY(form);
                auto close = qScopeGuard([form] { form->reject(); });
                QCOMPARE(form->objectName(), "batchDialog");
                QCOMPARE(form->findChild<QSpinBox *>("param-hue")->value(), 74);
                QCOMPARE(form->findChild<QListWidget *>("batchTargets")->count(), 3);
                auto run = form->findChild<QPushButton *>("batchRun");
                QVERIFY(!run->isEnabled());
                form->findChild<QPushButton *>("batchDryRun")->click();
                QVERIFY(run->isEnabled());
                auto summary = form->findChild<QLabel *>("batchSummary");
                QCOMPARE(summary->text(), "3 ready");
                QTRY_VERIFY(summary->height() >= summary->heightForWidth(summary->width()));
                if (qEnvironmentVariableIsSet("NOVA_AGENT_EVIDENCE"))
                    form->grab().save(qEnvironmentVariable("NOVA_AGENT_EVIDENCE") + "/batch-settings.png");
                transferred = true;
            });
            batch->click();
        });
        adjust->trigger();
        QVERIFY(transferred);
        QCOMPARE(doc->image, before);
        QVERIFY(!doc->modified());
    }
    void linkedAssetPreviewAndCreate() {
        const auto pack = makePack(temporary.filePath("linked-assets"));
        auto window = open("linked-assets.ini", pack);
        QVERIFY(window);
        QTimer::singleShot(50, window.get(), [&] {
            auto form = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(form);
            auto close = qScopeGuard([form] { if (form->isVisible()) form->reject(); });
            QCOMPARE(form->objectName(), "createAssetDialog");
            auto type = form->findChild<QComboBox *>("assetType");
            auto id = form->findChild<QLineEdit *>("assetIdentifier");
            auto reuse = form->findChild<QCheckBox *>("reuseTexture");
            auto ref = form->findChild<QLineEdit *>("assetReference");
            auto size = form->findChild<QSpinBox *>("assetTextureSize");
            auto files = form->findChild<QTreeWidget *>("assetFiles");
            auto issue = form->findChild<QLabel *>("assetPlanIssue");
            auto after = form->findChild<QComboBox *>("assetAfterCreate");
            auto apply = form->findChild<QPushButton *>("createAssetApply");
            QTRY_VERIFY(apply->isEnabled());
            QCOMPARE(files->topLevelItemCount(), 3);
            id->setText("nova:t0");
            QVERIFY(!apply->isEnabled());
            QTRY_VERIFY(issue->isVisible());
            QVERIFY(issue->text().contains("textures/block/t0.png"));
            reuse->click();
            QCOMPARE(ref->text(), "nova:block/t0");
            ref->clear();
            auto browse = form->findChild<QPushButton *>("browseAssetReferences");
            QVERIFY(browse && browse->isVisible() && browse->isEnabled());
            browse->click();
            auto suggestions = ref->completer()->popup();
            QTRY_VERIFY(suggestions->isVisible());
            QCOMPARE(suggestions->model()->rowCount(), 3);
            QCOMPARE(suggestions->currentIndex().data().toString(), "nova:block/t0");
            QTest::keyClick(suggestions, Qt::Key_Return);
            QTRY_COMPARE(ref->text(), "nova:block/t0");
            QTRY_VERIFY(apply->isEnabled());
            QVERIFY(!size->isVisible());
            QCOMPARE(files->topLevelItemCount(), 2);
            const auto source = pack + "/assets/nova/textures/block/t0.png";
            QVERIFY(QFile::rename(source, source + ".moved"));
            apply->click();
            QVERIFY(form->isVisible() && !apply->isEnabled());
            QVERIFY(issue->text().contains("no longer available"));
            QVERIFY(!QFileInfo::exists(pack + "/assets/nova/models/block/t0.json"));
            QVERIFY(QFile::rename(source + ".moved", source));
            reuse->click();
            QVERIFY(!browse->isVisible());
            type->setCurrentText("Basic blockstate");
            ref->setFocus();
            QTest::keyClick(ref, Qt::Key_Down, Qt::AltModifier);
            QTRY_VERIFY(suggestions->isVisible());
            QCOMPARE(suggestions->model()->rowCount(), 1);
            QCOMPARE(suggestions->currentIndex().data().toString(), "nova:block/m");
            QTest::keyClick(suggestions, Qt::Key_Return);
            QTRY_COMPARE(ref->text(), "nova:block/m");
            type->setCurrentText("Item set");
            id->setText("nova:ruby");
            size->setValue(32);
            QTRY_VERIFY(apply->isEnabled());
            QCOMPARE(files->topLevelItemCount(), 3);
            QCOMPARE(files->topLevelItem(1)->text(1), "assets/nova/items/ruby.json");
            QVERIFY(form->findChild<QPlainTextEdit *>("assetPlan")->toPlainText().contains("nova:item/ruby"));
            files->setCurrentItem(files->topLevelItem(2));
            QVERIFY(!form->findChild<QLabel *>("assetTexturePreview")->pixmap().isNull());
            after->setCurrentText("Open texture");
            if (qEnvironmentVariableIsSet("NOVA_AGENT_EVIDENCE"))
                form->grab().save(qEnvironmentVariable("NOVA_AGENT_EVIDENCE") + "/asset-set.png");
            apply->click();
            close.dismiss();
        });
        window->findChild<QAction *>("createResourceAsset")->trigger();
        QVERIFY(QFileInfo::exists(pack + "/assets/nova/items/ruby.json"));
        QVERIFY(QFileInfo::exists(pack + "/assets/nova/models/item/ruby.json"));
        QVERIFY(window->activeCanvas());
        QCOMPARE(window->activeCanvas()->document->path, pack + "/assets/nova/textures/item/ruby.png");
        QCOMPARE(window->activeCanvas()->document->image.size(), QSize(32, 32));
    }
    void linkedSetFromTextureTab() {
        const auto pack = makePack(temporary.filePath("link-tab"));
        auto window = open("link-tab.ini", pack);
        QVERIFY(window);
        const auto texture = pack + "/assets/nova/textures/block/t2.png";
        EditorTestAccess::openTexture(*window, texture);
        auto tabs = window->findChild<QTabWidget *>("editorTabs");
        auto bar = tabs->tabBar();
        bool verified = false;
        QTimer::singleShot(50, window.get(), [&] {
            auto menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            QVERIFY(menu);
            auto link = menu->findChild<QAction *>("linkSelectedTexture");
            if (!link)
                menu->close();
            QVERIFY(link);
            menu->setActiveAction(link);
            QTimer::singleShot(60, window.get(), [&] {
                auto form = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                QVERIFY(form);
                auto close = qScopeGuard([form] { form->reject(); });
                QCOMPARE(form->findChild<QComboBox *>("assetType")->currentText(), "Block set");
                QCOMPARE(form->findChild<QLineEdit *>("assetIdentifier")->text(), "nova:t2");
                QCOMPARE(form->findChild<QLineEdit *>("assetReference")->text(), "nova:block/t2");
                QVERIFY(form->findChild<QCheckBox *>("reuseTexture")->isChecked());
                QTRY_VERIFY(form->findChild<QPushButton *>("createAssetApply")->isEnabled());
                QCOMPARE(form->findChild<QTreeWidget *>("assetFiles")->topLevelItemCount(), 2);
                verified = true;
            });
            QTest::keyClick(menu, Qt::Key_Return);
        });
        emit bar->customContextMenuRequested(bar->tabRect(tabs->currentIndex()).center());
        QVERIFY(verified);
        QVERIFY(!QFileInfo::exists(pack + "/assets/nova/blockstates/t2.json"));
        QCOMPARE(window->activeCanvas()->document->path, texture);
    }
    void welcomeRestoresEditorLayout() {
        const auto pack = makePack(temporary.filePath("welcome-restore"));
        auto window = open("welcome-restore.ini");
        QVERIFY(window);
        auto tools = window->findChild<QToolBar *>("toolBox");
        auto options = window->findChild<QToolBar *>("toolOptions");
        auto commands = window->findChild<QToolBar *>("commands");
        QVERIFY(tools->isHidden());
        QVERIFY(options->isHidden());
        QVERIFY(commands->isHidden());
        // Emphasised controls must keep the same UI family as ordinary labels.
        auto create = window->findChild<QPushButton *>("welcomeCreate");
        QVERIFY(create);
        QCOMPARE(QFontInfo(create->font()).family(), QFontInfo(qApp->font()).family());
        for (auto dock : window->findChildren<QDockWidget *>())
            QVERIFY(dock->isHidden());
        QVERIFY(!EditorTestAccess::layout(*window).isEmpty());
        EditorTestAccess::openTexture(*window, pack + "/assets/nova/textures/block/t0.png");
        QTRY_VERIFY(window->activeCanvas());
        QVERIFY(tools->isVisible());
        QVERIFY(options->isVisible());
        QVERIFY(commands->isVisible());
        QVERIFY(EditorTestAccess::dock(*window, "assets")->isVisible());
        auto assetsBody = EditorTestAccess::dock(*window, "assets")->widget();
        QCOMPARE(assetsBody->palette().color(QPalette::Window), ui::current().window);
        QCOMPARE(assetsBody->grab().toImage().pixelColor(1, 1), ui::current().window);
        const auto editorLayout = EditorTestAccess::layout(*window);
        EditorTestAccess::closeTexture(*window);
        QTRY_VERIFY(!window->activeCanvas());
        QVERIFY(tools->isHidden());
        QCOMPARE(EditorTestAccess::layout(*window), editorLayout);
        QVERIFY(window->close());
    }
    void teardownWithAnimationDoesNotRefreshDestroyedViews() {
        const auto pack = makePack(temporary.filePath("teardown"));
        auto window = open("teardown.ini", pack);
        QVERIFY(window);
        window->findChild<QAction *>("convertAnimation")->trigger();
        QVERIFY(window->activeCanvas()->document->animated());
        // Exercise direct QObject ownership teardown (also used on exceptional
        // exits), while an animation tab/timeline still owns document views.
        window.reset();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
    void modelAndUvSourcesSurviveWorkspaceSwitches() {
        const auto pack = makePack(temporary.filePath("model-workspaces"));
        const auto asset = QString("assets/nova/models/block/m.json");
        auto source = mc::modelTemplate(mc::ModelTemplate::MultiElement, "nova:block/t0");
        source["unknown_root"] = QJsonObject{{"retained", 73}};
        QFile file(pack + '/' + asset);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(QJsonDocument(source).toJson()); file.close();
        const auto diskRevision = Revision::read(file.fileName());
        auto window = open("model-workspaces.ini", pack);
        QVERIFY(window);
        auto panel = EditorTestAccess::models(*window);
        panel->openAsset(asset);
        panel->authorModel();
        auto author = window->findChild<QDialog *>("modelAuthorDialog");
        QVERIFY(author);
        auto fromX = author->findChild<QDoubleSpinBox *>("authorNumber0");
        QVERIFY(fromX); fromX->setValue(fromX->value() + .25);
        auto directions = author->findChild<QListWidget *>("authorDirections");
        QVERIFY(directions); directions->setCurrentRow(0);
        author->findChild<QDoubleSpinBox *>("authorBulkOffsetU")->setValue(.5);
        author->findChild<QPushButton *>("authorBulkOffset")->click();
        author->findChild<QPushButton *>("authorApply")->click();
        const auto sources = panel->documentSources();
        QVERIFY(!sources.isEmpty());
        QCOMPARE(sources.value(asset)["unknown_root"], source["unknown_root"]);
        const auto pixels = window->activeCanvas()->document->image;
        const auto target = panel->selectedTarget();
        for (const auto &name : {"texture", "animation", "model", "uv", "essentials"}) {
            window->findChild<QAction *>(QString("workspacePreset-") + name)->trigger();
            QApplication::processEvents();
            QCOMPARE(panel->documentSources(), sources);
            QCOMPARE(panel->selectedTarget(), target);
            QCOMPARE(window->activeCanvas()->document->image, pixels);
            QVERIFY(diskRevision.sameContent(Revision::read(file.fileName())));
        }
        author->findChild<QPushButton *>("authorUndo")->click();
        QVERIFY(panel->documentSources() != sources);
        author->findChild<QPushButton *>("authorRedo")->click();
        QCOMPARE(panel->documentSources(), sources);
        Answer discard(QMessageBox::Discard);
        QVERIFY(window->close());
    }
    void presetsArrangePanelsWithoutChangingDocuments() {
        const auto pack = makePack(temporary.filePath("presets"));
        auto window = open("presets.ini", pack);
        QVERIFY(window);
        auto doc = window->activeCanvas()->document;
        doc->draw({1, 1}, {3, 3}, qRgba(1, 2, 3, 255));
        doc->finish();
        const auto pixels = doc->image;
        const auto operations = doc->historyOperations();
        const bool modified = doc->modified();
        auto box = window->findChild<QComboBox *>("workspacePresetBox");
        QVERIFY(box);
        QCOMPARE(box->count(), 5);
        auto preview = EditorTestAccess::dock(*window, "preview");
        for (const auto &name : {"texture", "animation", "model", "uv", "essentials"}) {
            QElapsedTimer switching;
            switching.start();
            window->findChild<QAction *>(QString("workspacePreset-") + name)->trigger();
            const double arranged = switching.nsecsElapsed() / 1e6;
            QApplication::processEvents(); // deferred relayout and repaint of the new arrangement
            qInfo() << "workspace switch" << name << "arranged" << arranged << "ms; laid out and painted"
                    << switching.nsecsElapsed() / 1e6 << "ms";
            QTest::qWait(30);
            QCOMPARE(window->workspacePreset(), QString(name));
            QCOMPARE(box->currentData().toString(), QString(name));
            QCOMPARE(doc->image, pixels);
            QCOMPARE(doc->historyOperations(), operations);
            QCOMPARE(doc->modified(), modified);
            QVERIFY(!doc->animated()); // switching never converts or edits
            QVERIFY(!EditorTestAccess::dock(*window, "animationDock")->isVisible());
            if (QString(name) == "texture" || QString(name) == "uv")
                QCOMPARE(window->dockWidgetArea(preview), Qt::RightDockWidgetArea);
            if (QString(name) == "essentials" || QString(name) == "model")
                QCOMPARE(window->dockWidgetArea(preview), Qt::BottomDockWidgetArea);
            if (QString(name) == "texture")
                QVERIFY(shown(EditorTestAccess::dock(*window, "colors")));
            if (QString(name) == "model" || QString(name) == "uv")
                QVERIFY(shown(EditorTestAccess::dock(*window, "modelsUv")));
            for (auto dock : window->findChildren<QDockWidget *>())
                if (shown(dock) && !dock->isFloating())
                    QVERIFY2(window->rect().contains(QRect(dock->mapTo(window.get(), QPoint()), dock->size())),
                             qPrintable(QString("%1 %2: %3,%4 %5x%6 in %7x%8").arg(name, dock->objectName())
                                            .arg(dock->mapTo(window.get(), QPoint()).x()).arg(dock->mapTo(window.get(), QPoint()).y())
                                            .arg(dock->width()).arg(dock->height()).arg(window->width()).arg(window->height())));
        }
        // The combo box drives the same presets.
        box->setCurrentIndex(box->findData("texture"));
        emit box->activated(box->currentIndex());
        QCOMPARE(window->workspacePreset(), QString("texture"));
        // Animation documents keep their timeline across workspace switches.
        window->findChild<QAction *>("convertAnimation")->trigger();
        QTRY_VERIFY(doc->animated());
        const auto frames = doc->animationState().frames.size();
        window->findChild<QAction *>("workspacePreset-animation")->trigger();
        QTRY_VERIFY(EditorTestAccess::dock(*window, "animationDock")->isVisible());
        window->findChild<QAction *>("workspacePreset-model")->trigger();
        QTRY_VERIFY(EditorTestAccess::dock(*window, "animationDock")->isVisible());
        QCOMPARE(doc->animationState().frames.size(), frames);
        QVERIFY(doc->editFrame(FrameCommand::Duplicate));
        QVERIFY(doc->editFrame(FrameCommand::Duplicate));
        const auto animation = doc->animationState();
        const auto animationHistory = doc->historyOperations(), animationCursor = doc->historyCursor();
        const auto identity = doc->id();
        const bool animationModified = doc->modified();
        for (const auto &name : {"essentials", "texture", "animation", "model", "uv"}) {
            window->findChild<QAction *>(QString("workspacePreset-") + name)->trigger();
            QApplication::processEvents();
            QCOMPARE(window->activeCanvas()->document->id(), identity);
            const auto after = doc->animationState();
            QCOMPARE(after.active, animation.active);
            QCOMPARE(after.defaultTicks, animation.defaultTicks);
            QCOMPARE(after.interpolate, animation.interpolate);
            QCOMPARE(after.metadata, animation.metadata);
            QCOMPARE(after.target, animation.target);
            QCOMPARE(after.entries.size(), animation.entries.size());
            for (size_t i = 0; i < after.entries.size(); ++i) {
                QCOMPARE(after.entries[i].frame, animation.entries[i].frame);
                QCOMPARE(after.entries[i].ticks, animation.entries[i].ticks);
            }
            QCOMPARE(after.frames.size(), animation.frames.size());
            for (size_t i = 0; i < after.frames.size(); ++i) {
                const auto &a = after.frames[i], &b = animation.frames[i];
                QCOMPARE(a.id, b.id); QCOMPARE(a.name, b.name); QCOMPARE(a.activeLayer, b.activeLayer);
                QCOMPARE(a.layers.size(), b.layers.size());
                for (size_t j = 0; j < a.layers.size(); ++j) {
                    QCOMPARE(a.layers[j].id, b.layers[j].id);
                    QCOMPARE(a.layers[j].name, b.layers[j].name);
                    QCOMPARE(a.layers[j].pixels, b.layers[j].pixels);
                    QCOMPARE(a.layers[j].visible, b.layers[j].visible);
                    QCOMPARE(a.layers[j].opacity, b.layers[j].opacity);
                    QCOMPARE(a.layers[j].extensions, b.layers[j].extensions);
                }
            }
            QCOMPARE(doc->historyOperations(), animationHistory);
            QCOMPARE(doc->historyCursor(), animationCursor);
            QCOMPARE(doc->modified(), animationModified);
        }
        Answer discard(QMessageBox::Discard);
        QVERIFY(window->close());
    }
    void presetAndLayoutPersistAndRecover() {
        {
            auto window = open("persist.ini");
            QVERIFY(window);
            window->findChild<QAction *>("workspacePreset-model")->trigger();
            QVERIFY(window->close());
        }
        Settings settings(temporary.filePath("persist/persist.ini"));
        QCOMPARE(settings.load().workspacePreset, QString("model"));
        {
            auto window = open("persist.ini");
            QCOMPARE(window->workspacePreset(), QString("model"));
            QCOMPARE(window->findChild<QComboBox *>("workspacePresetBox")->currentData().toString(), QString("model"));
            QVERIFY(window->findChild<QAction *>("workspacePreset-model")->isChecked());
            QVERIFY(window->close());
        }
        // Unknown preset names and corrupt layouts fall back safely.
        QSettings raw(temporary.filePath("persist/persist.ini"), QSettings::IniFormat);
        raw.setValue("workspace/preset", "not-a-workspace");
        raw.setValue("workspace/layout", QByteArray("corrupt"));
        raw.setValue("workspace/geometry", QByteArray("corrupt"));
        raw.sync();
        auto window = open("persist.ini");
        QCOMPARE(window->workspacePreset(), QString("essentials"));
        QCOMPARE(window->dockWidgetArea(EditorTestAccess::dock(*window, "preview")), Qt::BottomDockWidgetArea);
        // Reset restores Essentials and every panel.
        const auto pack = makePack(temporary.filePath("reset-layout"));
        EditorTestAccess::openTexture(*window, pack + "/assets/nova/textures/block/t0.png");
        QTRY_VERIFY(window->activeCanvas());
        EditorTestAccess::dock(*window, "assets")->hide();
        EditorTestAccess::dock(*window, "layers")->setFloating(true);
        window->findChild<QAction *>("resetWorkspaceCommand")->trigger();
        QVERIFY(EditorTestAccess::dock(*window, "assets")->isVisible());
        QVERIFY(!EditorTestAccess::dock(*window, "layers")->isFloating());
        QCOMPARE(window->workspacePreset(), QString("essentials"));
        QVERIFY(window->close());
    }
    void everyFeatureIsReachableFromTheMenuBar() {
        auto window = open("reach.ini");
        QStringList names = {
            "newProjectCommand", "openProjectCommand", "openTextureCommand", "openMinecraftModel",
            "closeProjectCommand", "saveCommand", "saveAsCommand", "saveNativeCommand", "exportPngCommand",
            "closeDocumentCommand", "exportPackCommand", "projectPropertiesCommand", "reviewConflictCommand",
            "exitCommand", "editUndo", "editRedo", "editCut", "editCopy", "editPaste", "editPasteLayer",
            "editDuplicateSelection", "editFill", "editClear", "defineStamp", "stampLibrary", "numericShape",
            "swapColors", "defaultColors", "brushSmaller", "brushLarger", "preferencesCommand", "selectAll",
            "selectNone", "selectInvert", "imageFlipH", "imageFlipV", "imageRotateCW", "imageRotate180",
            "imageRotateCCW", "imageResize", "imageCanvas", "imageCropSelection", "imageCrop", "imageTrim",
            "imageFlatten", "imageTilePreview", "layerAdd", "layerDuplicate", "layerDelete", "layerRename",
            "layerRaise", "layerLower", "layerTransformSelected", "layerFlipH", "layerFlipV", "layerRotate90",
            "layerRotate180", "layerRotate", "layerScale", "layerOffset", "layerCentre", "layerAlign",
            "layerMergeDown", "generatorBrowser", "newAnimation", "convertAnimation", "importAnimation",
            "playAnimation", "stopAnimation", "previousFrame", "nextFrame", "firstFrame", "lastFrame",
            "addAnimationFrame", "duplicateAnimationFrame", "toggleOnion", "animationMetadata", "animationScope",
            "exportAnimation", "recoverAnimationExport", "animationLimits", "flattenAnimation",
            "createResourceAsset", "editResourceModel", "restoreModelSnapshot", "validateResources",
            "processModelTextures", "selectModelFacePixels", "recoverAssetCreation", "batchProcessorCommand",
            "saveLayoutCommand", "saveWorkspaceCommand", "resetWorkspaceCommand", "zoomInCommand",
            "zoomOutCommand", "fitCanvasCommand", "actualPixelsCommand", "centerCanvasCommand",
            "pixelGridCommand", "darkThemeCommand", "accent-violet", "accent-blue", "commandPaletteCommand",
            "gettingStartedCommand", "keyboardShortcutsCommand", "exportDiagnosticsCommand", "aboutCommand"};
        for (const auto &info : toolInfos())
            names << "tool-" + info.id;
        // Effects-menu families; other registered operations (fill, flip, resize, crop, …)
        // are reached through their dedicated Image/Layer/Edit commands and tools.
        for (const auto &info : ops::registry())
            if (QStringList{"Adjust", "Filters", "Shading", "Generate"}.contains(info.category))
                names << "op-" + info.id;
        for (const auto &p : {"essentials", "texture", "animation", "model", "uv"})
            names << QString("workspacePreset-") + p;
        QStringList missing;
        for (const auto &name : names) {
            auto action = window->findChild<QAction *>(name);
            if (!action || !inMenuBar(*window, action))
                missing << name;
        }
        QVERIFY2(missing.isEmpty(), qPrintable("Not reachable from the menu bar: " + missing.join(", ")));
        for (auto dock : window->findChildren<QDockWidget *>())
            QVERIFY2(inMenuBar(*window, dock->toggleViewAction()), qPrintable(dock->objectName()));
        // Standard menu order and unique mnemonics.
        QStringList titles, mnemonics;
        for (auto a : window->menuBar()->actions()) {
            titles << a->text().remove('&');
            const int at = a->text().indexOf('&');
            QVERIFY2(at >= 0, qPrintable(a->text()));
            mnemonics << a->text().mid(at + 1, 1).toLower();
        }
        QCOMPARE(titles, (QStringList{"File", "Edit", "Image", "Layer", "Select", "Effects", "Animation",
                                      "Resources", "Tools", "View", "Help"}));
        QCOMPARE(QSet<QString>(mnemonics.begin(), mnemonics.end()).size(), mnemonics.size());
        QVERIFY(window->close());
    }
    void shortcutsAreUnambiguous() {
        auto window = open("shortcuts.ini");
        QHash<QKeySequence, QStringList> owners;
        for (auto action : window->findChildren<QAction *>())
            for (const auto &key : action->shortcuts())
                if (!key.isEmpty() && action->shortcutContext() != Qt::WidgetShortcut)
                    owners[key] << (action->objectName().isEmpty() ? action->text() : action->objectName());
        QStringList conflicts;
        for (auto it = owners.begin(); it != owners.end(); ++it)
            if (it.value().size() > 1)
                conflicts << it.key().toString() + " → " + it.value().join(" / ");
        QVERIFY2(conflicts.isEmpty(), qPrintable(conflicts.join("; ")));
        // The generated reference lists the same commands and reports no conflicts.
        window->findChild<QAction *>("keyboardShortcutsCommand")->trigger();
        auto dialog = window->findChild<QDialog *>("keyboardShortcutsDialog");
        QVERIFY(dialog && dialog->isVisible() && !dialog->isModal());
        auto tree = dialog->findChild<QTreeWidget *>("shortcutTree");
        QVERIFY(!tree->findItems("Fit on Screen", Qt::MatchRecursive).isEmpty());
        QVERIFY(!dialog->findChild<QLabel *>("shortcutNote")->text().startsWith("Shared"));
        auto filter = dialog->findChild<QLineEdit *>("shortcutFilter");
        filter->setText("Ctrl+Shift+P");
        int shown = 0;
        for (auto item : tree->findItems("*", Qt::MatchWildcard | Qt::MatchRecursive))
            shown += item->parent() && !item->isHidden();
        QCOMPARE(shown, 1);
        auto count = dialog->findChild<QLabel *>("shortcutCount");
        auto empty = dialog->findChild<QLabel *>("shortcutEmpty");
        QVERIFY(count && empty);
        QTRY_VERIFY(filter->hasFocus());
        filter->setText("ctrl shift t");
        QCOMPARE(count->text(), "1 shortcut");
        QCOMPARE(tree->currentItem()->text(0), "Reopen Closed Tab");
        QTest::keyClick(filter, Qt::Key_Return);
        QTRY_VERIFY(tree->hasFocus());
        QTest::keyClick(tree, Qt::Key_F, Qt::ControlModifier);
        QTRY_VERIFY(filter->hasFocus());
        QCOMPARE(filter->selectedText(), "ctrl shift t");
        filter->setText("Ctrl + S");
        QCOMPARE(count->text(), "1 shortcut");
        QCOMPARE(tree->currentItem()->text(1), "Ctrl+S");
        filter->setText("Ctrl++");
        QCOMPARE(count->text(), "1 shortcut");
        QCOMPARE(tree->currentItem()->text(0), "Zoom In");
        filter->setText("ctrl f4");
        QCOMPARE(count->text(), "1 shortcut");
        QCOMPARE(tree->currentItem()->text(0), "Close Document");
        filter->setText("file reopen");
        QCOMPARE(count->text(), "1 shortcut");
        QCOMPARE(tree->currentItem()->text(0), "Reopen Closed Tab");
        filter->setText("ctrl shift tab");
        QCOMPARE(tree->currentItem()->text(0), "Previous document tab");
        filter->setText("no such command");
        QCOMPARE(count->text(), "0 shortcuts");
        QVERIFY(empty->isVisible() && !tree->isVisible());
        QTest::keyClick(filter, Qt::Key_Return);
        QVERIFY(dialog->isVisible());
        QTest::keyClick(filter, Qt::Key_Escape);
        QVERIFY(filter->text().isEmpty());
        QVERIFY(tree->isVisible() && !empty->isVisible());
        const auto evidence = qEnvironmentVariable("NOVA_PHASE3_EVIDENCE_DIR");
        if (!evidence.isEmpty()) {
            QApplication::processEvents();
            QVERIFY(dialog->grab().save(evidence + "/shortcuts.png"));
        }
        QPointer<QDialog> guard(dialog);
        QTest::keyClick(filter, Qt::Key_Escape);
        QTRY_VERIFY(!guard || !guard->isVisible());
        QVERIFY(window->close());
    }
    void destructiveKeysNeedDocumentFocus() {
        const auto pack = makePack(temporary.filePath("focus"));
        auto window = open("focus.ini", pack);
        auto canvas = window->activeCanvas();
        const auto pixels = canvas->document->image;
        window->findChild<QAction *>("selectAll")->trigger(); // Clear needs a selection
        QVERIFY(canvas->document->hasSelection());
        auto tree = window->findChild<QTreeView *>("assetTree");
        tree->setFocus();
        QTRY_VERIFY(tree->hasFocus());
        QTest::keyClick(tree, Qt::Key_Delete);
        QTest::keyClick(tree, Qt::Key_Backspace, Qt::AltModifier);
        QCOMPARE(canvas->document->image, pixels);
        auto search = window->findChild<QLineEdit *>("assetSearch");
        search->setFocus();
        QTest::keyClicks(search, "be");    // tool letters type text
        QTest::keyClick(search, Qt::Key_A, Qt::ControlModifier); // select-all text, not pixels
        QCOMPARE(search->text(), QString("be"));
        QCOMPARE(search->selectedText(), QString("be"));
        QCOMPARE(ops::maskBounds(canvas->document->selection()), QRect(0, 0, 16, 16)); // unchanged
        QCOMPARE(window->tools().tool, Tool::Pencil);
        search->clear();
        canvas->setFocus();
        QTRY_VERIFY(canvas->hasFocus());
        QTest::keyClick(canvas, Qt::Key_Delete);
        QVERIFY(canvas->document->image != pixels); // Clear applies in the document area
        window->findChild<QAction *>("editUndo")->trigger();
        QCOMPARE(canvas->document->image, pixels);
        Answer discard(QMessageBox::Discard);
        QVERIFY(window->close());
    }
    void dragLayer() {
        const auto pack = makePack(temporary.filePath("reorder"));
        DocumentSession session;
        session.setProject(pack);
        QString error;
        auto doc = session.open(pack + "/assets/nova/textures/block/t0.png", &error);
        QVERIFY2(doc, qPrintable(error));
        LayersPanel panel(&session);
        panel.setDocument(doc);
        const auto original = doc->activeLayer();
        panel.addLayer();
        panel.addLayer();
        panel.resize(360, 310);
        panel.show();
        QVERIFY(QTest::qWaitForWindowExposed(&panel));
        auto list = panel.findChild<QListWidget *>("layerList");
        auto viewport = list->viewport();
        auto handle = panel.windowHandle();
        auto gesture = [&](int from, int target, bool escape = false) {
            const auto start = list->visualItemRect(list->item(from)).center();
            auto finish = target < 0 ? QPoint(-2, 1) : list->visualItemRect(list->item(target)).center();
            if (target >= 0)
                finish.ry() += target < from ? -3 : 3;
            const auto a = viewport->mapTo(&panel, start);
            const auto b = viewport->mapTo(&panel, finish);
            QTest::mousePress(handle, Qt::LeftButton, Qt::NoModifier, a);
            QTest::mouseMove(handle, (a + b) / 2);
            QTest::mouseMove(handle, b);
            if (escape) {
                QTest::keyClick(list, Qt::Key_Escape);
                QTest::mouseMove(handle, b + QPoint(2, 0));
            }
            QTest::mouseRelease(handle, Qt::LeftButton, Qt::NoModifier, b);
        };
        gesture(2, 0, true);
        QCOMPARE(doc->layers().front().id, original);
        gesture(2, -1);
        QCOMPARE(doc->layers().front().id, original);
        gesture(2, 0);
        QCOMPARE(doc->layers().back().id, original);
        QCOMPARE(doc->activeLayer(), original);
        QCOMPARE(list->currentRow(), 0);
        gesture(0, 2);
        QCOMPARE(doc->layers().front().id, original);
        QCOMPARE(list->currentRow(), 2);
        QVERIFY(session.dispatch(doc, Command::Undo));
        QCOMPARE(doc->layers().back().id, original);
        QVERIFY(session.dispatch(doc, Command::Undo));
        QCOMPARE(doc->layers().front().id, original);
        QCOMPARE(list->count(), 3);
        list->item(1)->setSelected(true);
        QCOMPARE(list->selectedItems().size(), 2);
        gesture(2, 0);
        QCOMPARE(doc->layers().front().id, original);
    }
    void layerContextMenuMovesTheClickedLayerAndPreservesSelection() {
        const auto pack = makePack(temporary.filePath("layer-menu"));
        auto window = open("layer-menu.ini", pack);
        auto doc = window->activeCanvas()->document;
        auto list = window->findChild<QListWidget *>("layerList");
        auto add = window->findChild<QAction *>("layerAdd");
        auto toTop = window->findChild<QAction *>("layerToTop");
        auto toBottom = window->findChild<QAction *>("layerToBottom");
        auto remove = window->findChild<QAction *>("layerDelete");
        auto undo = window->findChild<QAction *>("editUndo");
        QVERIFY(list && add && toTop && toBottom && remove && undo);
        QVERIFY(!remove->isEnabled() && !toTop->isEnabled() && !toBottom->isEnabled());
        const auto original = doc->activeLayer();
        add->trigger();
        add->trigger();
        QCOMPARE(list->count(), 3);
        const auto top = doc->activeLayer();
        QVERIFY(remove->isEnabled() && !toTop->isEnabled() && toBottom->isEnabled());
        auto dock = window->findChild<QDockWidget *>("layers");
        dock->raise();
        QTRY_VERIFY(list->isVisible());
        list->scrollToItem(list->item(2));
        bool menuReady = false;
        QTimer::singleShot(25, window.get(), [&] {
            auto menu = window->findChild<QMenu *>("layerContextMenu");
            if (!menu)
                return;
            menuReady = menu->actions().contains(toTop) && toTop->isEnabled() && !toBottom->isEnabled()
                        && doc->activeLayer() == original;
            if (menuReady) {
                menu->setActiveAction(toTop);
                QTest::keyClick(menu, Qt::Key_Return);
            }
            menu->close();
        });
        emit list->customContextMenuRequested(list->visualItemRect(list->item(2)).center());
        QVERIFY(menuReady);
        QCOMPARE(doc->layers().back().id, original);
        QCOMPARE(list->currentRow(), 0);
        undo->trigger();
        QCOMPARE(doc->layers().front().id, original);
        QCOMPARE(doc->layers().back().id, top);
        QCOMPARE(list->currentRow(), 2);
        toTop->trigger();
        QCOMPARE(list->currentRow(), 0);
        list->item(1)->setSelected(true);
        QCOMPARE(list->selectedItems().size(), 2);
        toBottom->trigger();
        QCOMPARE(list->currentRow(), 2);
        QCOMPARE(doc->layers().front().id, original);
        QCOMPARE(list->selectedItems().size(), 2);
        QVERIFY(list->item(0)->isSelected() && list->item(2)->isSelected());
        window->findChild<QAction *>("saveCommand")->trigger();
        QVERIFY(window->close());
    }
    void coloursWrapAndNavigateWithKeyboard() {
        const auto pack = makePack(temporary.filePath("colours"));
        auto window = open("colours.ini", pack);
        QVERIFY(window && window->activeCanvas());
        auto dock = EditorTestAccess::dock(*window, "colors");
        dock->show();
        dock->raise();
        auto panel = window->findChild<ColorPanel *>();
        auto scroll = dock->findChild<QScrollArea *>();
        QVERIFY(panel && scroll);
        auto grid = panel->findChild<QListWidget *>("paletteSwatches");
        auto recent = panel->findChild<QListWidget *>("recentSwatches");
        QVERIFY(grid && recent);
        auto &tools = window->tools();
        for (int i = 0; i < 16; ++i)
            tools.setForeground(QColor::fromHsv(i * 20, 156, 224).rgba());
        std::vector<QRgb> colours;
        for (int i = 0; i < 256; ++i)
            colours.push_back(QColor::fromHsv(i, 200, 200, i).rgba());
        QVERIFY(panel->createPalette("Keyboard", colours));
        QTRY_VERIFY(shown(dock));
        QTest::qWait(60);
        const auto evidence = qEnvironmentVariable("NOVA_PHASE3_EVIDENCE_DIR");
        if (!evidence.isEmpty())
            QVERIFY(dock->grab().save(evidence + "/colours.png"));
        QVERIFY(panel->width() <= scroll->viewport()->width());
        QCOMPARE(recent->count(), 16);
        const auto lastRecent = recent->visualItemRect(recent->item(15));
        QVERIFY(recent->viewport()->rect().contains(lastRecent));
        QTest::mouseClick(recent->viewport(), Qt::RightButton, {}, lastRecent.center());
        QCOMPARE(tools.background, QColor::fromHsv(0, 156, 224).rgba());
        QTest::mouseClick(recent->viewport(), Qt::LeftButton, {}, lastRecent.center());
        QCOMPARE(tools.foreground, tools.background);
        QCOMPARE(recent->count(), 16);
        QCOMPARE(recent->item(0)->data(Qt::UserRole).value<QColor>().rgba(), tools.foreground);
        QCOMPARE(recent->currentRow(), 0);
        const auto before = tools.foreground;
        grid->setFocus();
        QTest::keyClick(grid, Qt::Key_Home);
        QTest::keyClick(grid, Qt::Key_Right);
        QCOMPARE(tools.foreground, before);
        QCOMPARE(grid->currentRow(), 1);
        if (QGuiApplication::platformName() == "offscreen") {
            QTest::keyClick(grid, Qt::Key_C, Qt::ControlModifier);
            QCOMPARE(QGuiApplication::clipboard()->text(), ops::colorName(colours[1]));
        }
        QTest::keyClick(grid, Qt::Key_Return);
        QCOMPARE(tools.foreground, colours[1]);
        QTest::keyClick(grid, Qt::Key_End);
        QTest::keyClick(grid, Qt::Key_Return, Qt::ShiftModifier);
        QCOMPARE(tools.background, colours.back());
        QCOMPARE(tools.foreground, colours[1]);
        QVERIFY(scroll->verticalScrollBar()->value() > 0);
        QVERIFY(grid->viewport()->rect().contains(grid->visualItemRect(grid->currentItem())));
        QCOMPARE(grid->verticalScrollBar()->maximum(), 0);
        if (!evidence.isEmpty())
            QVERIFY(dock->grab().save(evidence + "/colours-end.png"));
    }
    void recentColoursCreateAnIndependentPalette() {
        const auto pack = makePack(temporary.filePath("recent-colours"));
        auto window = open("recent-colours.ini", pack);
        QVERIFY(window && window->activeCanvas());
        auto panel = window->findChild<ColorPanel *>();
        auto save = panel->findChild<QToolButton *>("saveRecentPalette");
        QVERIFY(save && save->isHidden());
        const QRgb first = qRgba(4, 80, 160, 72), second = qRgb(1, 5, 9);
        window->tools().setForeground(first);
        window->tools().setForeground(second);
        window->tools().setForeground(first);
        QVERIFY(!save->isHidden());
        auto submit = [&](bool accept) {
            QTimer::singleShot(0, window.get(), [accept] {
                auto dialog = qobject_cast<QInputDialog *>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                dialog->setTextValue("Rain");
                if (accept)
                    dialog->accept();
                else
                    dialog->reject();
            });
            save->click();
        };
        const auto original = panel->activePaletteName();
        submit(false);
        QCOMPARE(panel->activePaletteName(), original);
        submit(true);
        QCOMPARE(panel->activePaletteName(), "Rain");
        const std::vector<QRgb> expected{first, second};
        QCOMPARE(panel->activePalette(), expected);
        window->tools().setForeground(qRgb(90, 100, 110));
        QCOMPARE(panel->activePalette(), expected);
        submit(true);
        QCOMPARE(panel->activePaletteName(), "Rain 2");
        PaletteStore loaded(temporary.filePath("recent-colours/palettes.json"));
        QVERIFY(loaded.load());
        QVERIFY(loaded.find("Rain") && loaded.find("Rain 2"));
        QCOMPARE(loaded.find("Rain")->colors, expected);
        QCOMPARE(loaded.find("Rain 2")->colors.size(), size_t(3));
        // A second window saves first. A rejected edit leaves the selector, the
        // palette used for painting and the library on disk unchanged.
        loaded.find("Rain 2")->colors = {second};
        QVERIFY(loaded.save());
        {
            Answer dismiss(QMessageBox::Ok);
            QVERIFY(!panel->createPalette("Unsaved", {first}));
        }
        QCOMPARE(panel->activePaletteName(), "Rain 2");
        QCOMPARE(window->tools().palette.size(), size_t(3));
        QCOMPARE(panel->findChild<QComboBox *>("paletteSelector")->findData("Unsaved"), -1);
        panel->findChild<QAction *>("reloadPalettes")->trigger();
        QCOMPARE(panel->activePaletteName(), "Rain 2");
        QCOMPARE(panel->activePalette(), std::vector<QRgb>{second});
        QVERIFY(panel->createPalette("Retry", {first}));
        QVERIFY(loaded.load());
        QVERIFY(loaded.find("Retry"));
        QVERIFY(!loaded.find("Unsaved"));
        QCOMPARE(loaded.find("Rain 2")->colors, std::vector<QRgb>{second});
        QVERIFY(!window->activeCanvas()->document->modified());
    }
    void hexEntryRejectsMistakesAndCopiesAlpha() {
        const auto pack = makePack(temporary.filePath("hex"));
        auto window = open("hex.ini", pack);
        QVERIFY(window && window->activeCanvas());
        auto dock = EditorTestAccess::dock(*window, "colors");
        dock->show();
        dock->raise();
        auto hex = dock->findChild<QLineEdit *>("colorHex");
        auto error = dock->findChild<QLabel *>("colourHexError");
        auto copy = dock->findChild<QPushButton *>("copyForegroundHex");
        QVERIFY(hex && error && copy);
        QTRY_VERIFY(shown(dock));
        hex->setFocus();
        auto submit = [&](const QString &text) {
            hex->selectAll();
            QTest::keyClicks(hex, text);
            QTest::keyClick(hex, Qt::Key_Return);
        };
        submit("80aabbcc");
        QCOMPARE(hex->text(), "#80AABBCC");
        QCOMPARE(window->tools().foreground, qRgba(170, 187, 204, 128));
        submit("#G00F00");
        QVERIFY(error->isVisible());
        QCOMPARE(hex->text(), "#80AABBCC");
        QCOMPARE(window->tools().foreground, qRgba(170, 187, 204, 128));
        if (QGuiApplication::platformName() == "offscreen") {
            copy->click();
            QCOMPARE(QGuiApplication::clipboard()->text(), "#80AABBCC");
        }
        submit("abc123");
        QCOMPARE(hex->text(), "#ABC123");
        QVERIFY(!error->isVisible());
        if (QGuiApplication::platformName() == "offscreen") {
            copy->click();
            QCOMPARE(QGuiApplication::clipboard()->text(), "#ABC123");
        }
        // Leave a pending edit focused as the window is destroyed. A late focus-out
        // must not commit the colour or rewrite the field after ToolState is gone.
        hex->setFocus();
        hex->selectAll();
        QTest::keyClicks(hex, "112233");
        QSignalSpy rewritten(hex, &QLineEdit::textChanged);
        window.reset();
        QCOMPARE(rewritten.count(), 0);
    }
    void historyMarksSavedStepAndKeepsRedo() {
        const auto pack = makePack(temporary.filePath("history"));
        auto window = open("history.ini", pack);
        QVERIFY(window && window->activeCanvas());
        auto doc = window->activeCanvas()->document;
        auto dock = EditorTestAccess::dock(*window, "history");
        dock->show();
        dock->raise();
        auto list = dock->findChild<QListWidget *>("historyList");
        auto saved = dock->findChild<QPushButton *>("historyGoToSaved");
        auto position = dock->findChild<QLabel *>("historyPosition");
        QVERIFY(list && saved && position);
        QTRY_VERIFY(shown(dock));
        auto marked = [&](int i) { return list->item(i)->data(Qt::AccessibleTextRole).toString().contains("Saved"); };
        QVERIFY(marked(0));
        QVERIFY(!saved->isEnabled());
        auto trigger = [&](const char *name) { window->findChild<QAction *>(name)->trigger(); };
        trigger("layerAdd");
        QVERIFY(!doc->savedHistoryCursor());
        QVERIFY(!saved->isEnabled());
        trigger("saveCommand");
        QTRY_VERIFY(!doc->modified());
        QTRY_VERIFY(marked(1));
        QVERIFY(!marked(0));
        trigger("layerAdd");
        trigger("layerLower");
        QTRY_COMPARE(position->text(), "Step 3 of 3");
        QVERIFY(saved->isEnabled());
        QTest::mouseClick(saved, Qt::LeftButton);
        QCOMPARE(doc->historyCursor(), 1);
        QCOMPARE(doc->layers().size(), size_t(2));
        QVERIFY(!doc->modified());
        QVERIFY(doc->canRedo());
        QTRY_COMPARE(list->currentRow(), 1);
        QVERIFY(!saved->isEnabled());
        trigger("editRedo");
        QCOMPARE(doc->layers().size(), size_t(3));
        QTRY_COMPARE(position->text(), "Step 2 of 3");
        const auto evidence = qEnvironmentVariable("NOVA_PHASE3_EVIDENCE_DIR");
        if (!evidence.isEmpty())
            QVERIFY(dock->grab().save(evidence + "/history.png"));
        list->setCurrentRow(0);
        QVERIFY(saved->isEnabled());
        saved->click();
        QCOMPARE(doc->historyCursor(), 1);
        list->setCurrentRow(0);
        trigger("layerAdd");
        QTRY_COMPARE(list->count(), 2);
        QVERIFY(!saved->isEnabled());
        QVERIFY(!marked(1));
        QVERIFY(doc->modified());
    }
    void zoomLayerAndActivityCommands() {
        const auto pack = makePack(temporary.filePath("commands"));
        auto window = open("commands.ini", pack);
        auto canvas = window->activeCanvas();
        window->findChild<QAction *>("fitCanvasCommand")->trigger();
        const double fit = canvas->zoom;
        QVERIFY(16 * fit <= canvas->width() && 16 * fit <= canvas->height());
        window->findChild<QAction *>("zoomInCommand")->trigger();
        QVERIFY(canvas->zoom > fit);
        window->findChild<QAction *>("zoomOutCommand")->trigger();
        window->findChild<QAction *>("zoomOutCommand")->trigger();
        QVERIFY(canvas->zoom < fit);
        window->findChild<QAction *>("actualPixelsCommand")->trigger();
        QCOMPARE(canvas->zoom, 1.0);
        QCOMPARE(window->findChild<QLabel *>("inspectorZoom")->text(), QString("100%"));
        // Layer menu reuses the panel commands and history.
        auto doc = canvas->document;
        window->findChild<QAction *>("layerAdd")->trigger();
        QCOMPARE(doc->layers().size(), size_t(2));
        const auto top = doc->activeLayer();
        window->findChild<QAction *>("layerLower")->trigger();
        QCOMPARE(doc->layers().front().id, top);
        window->findChild<QAction *>("layerRaise")->trigger();
        QCOMPARE(doc->layers().back().id, top);
        window->findChild<QAction *>("layerDelete")->trigger();
        QCOMPARE(doc->layers().size(), size_t(1));
        window->findChild<QAction *>("editUndo")->trigger();
        QCOMPARE(doc->layers().size(), size_t(2));
        QCOMPARE(window->findChild<QLabel *>("inspector-layers")->text(), QString("2"));
        // Transient messages stay reviewable in the activity log.
        window->statusBar()->showMessage("Phase 3-B activity check", 10);
        QTest::qWait(40);
        auto activity = window->findChild<QToolButton *>("activityButton");
        QVERIFY(!activity->text().isEmpty());
        auto menu = window->findChild<QMenu *>("activityMenu");
        emit menu->aboutToShow();
        bool found = false;
        for (auto a : menu->actions())
            found |= a->text().contains("Phase 3-B activity check");
        QVERIFY(found);
        QVERIFY(activity->text().isEmpty());
        Answer discard(QMessageBox::Discard);
        QVERIFY(window->close());
    }
    void activityShowsFullMessagesAndKeepsSelection() {
        auto window = open("activity.ini");
        QVERIFY(window);
        for (int i = 0; i < 205; ++i)
            window->statusBar()->showMessage(QString("Saved item %1").arg(i));
        const QString message = "Failed to open Blocks & Items/assets/nova/textures/block/gold.png\nFile is missing";
        window->statusBar()->showMessage(message);
        auto menu = window->findChild<QMenu *>("activityMenu");
        emit menu->aboutToShow();
        QVERIFY(menu->actions().size() <= 10);
        auto item = menu->actions().first();
        QVERIFY(item->isEnabled());
        item->trigger();
        auto dialog = window->findChild<QDialog *>("activityDialog");
        QVERIFY(dialog && dialog->isVisible());
        auto list = dialog->findChild<QTreeWidget *>("activityList");
        auto detail = dialog->findChild<QPlainTextEdit *>("activityDetail");
        auto filter = dialog->findChild<QLineEdit *>("activityFilter");
        auto copy = dialog->findChild<QPushButton *>("copyActivityMessage");
        QCOMPARE(list->topLevelItemCount(), 200);
        QCOMPARE(detail->toPlainText(), message);
        QVERIFY(copy->isEnabled());
        if (QGuiApplication::platformName() == "offscreen") {
            copy->click();
            QCOMPARE(QApplication::clipboard()->text(), message);
        }
        window->statusBar()->showMessage("A newer message");
        QCOMPARE(list->topLevelItemCount(), 200);
        QCOMPARE(detail->toPlainText(), message);
        const auto evidence = qEnvironmentVariable("NOVA_PHASE3_EVIDENCE_DIR");
        if (!evidence.isEmpty()) {
            QApplication::processEvents();
            QVERIFY(dialog->grab().save(evidence + "/activity.png"));
        }
        filter->setText("MISSING gold");
        QVERIFY(list->topLevelItem(0)->isHidden());
        QCOMPARE(detail->toPlainText(), message);
        filter->setText("saved 201");
        QTest::keyClick(filter, Qt::Key_Return);
        QVERIFY(dialog->isVisible());
        QCOMPARE(dialog->focusWidget(), list);
        QCOMPARE(detail->toPlainText(), "Saved item 201");
        filter->setText("no matches here");
        QVERIFY(!copy->isEnabled() && detail->toPlainText().isEmpty());
        QTRY_VERIFY(dialog->isActiveWindow());
        QTest::keyClick(filter, Qt::Key_Escape);
        QVERIFY(dialog->isVisible() && filter->text().isEmpty());
        QVERIFY(copy->isEnabled() && !detail->toPlainText().isEmpty());
        window->findChild<QAction *>("activityHistoryCommand")->trigger();
        QCOMPARE(window->findChildren<QDialog *>("activityDialog").size(), 1);
        dialog->findChild<QPushButton *>("clearActivity")->click();
        QVERIFY(filter->text().isEmpty());
        QCOMPARE(list->topLevelItemCount(), 0);
        window->statusBar()->showMessage("Back again");
        QCOMPARE(detail->toPlainText(), "Back again");
        dialog->close();
        QVERIFY(window->close());
    }
    void preferencesPreviewCancelsAndResetWaitsForApply() {
        auto window = open("preview.ini", makePack(temporary.filePath("preview-pack")));
        window->findChild<QAction *>("workspacePreset-model")->trigger();
        const auto original = ui::current();
        const auto doc = window->activeCanvas()->document;
        const auto evidence = qEnvironmentVariable("NOVA_PHASE3_EVIDENCE_DIR");
        auto action = window->findChild<QAction *>("preferencesCommand");
        bool inspected = false;
        QTimer::singleShot(100, window.get(), [&] {
            auto dialog = window->findChild<QDialog *>("preferencesDialog");
            QVERIFY(dialog);
            const auto close = qScopeGuard([dialog] { dialog->reject(); });
            auto tabs = dialog->findChild<QTabWidget *>("preferencePages");
            QVERIFY(tabs);
            QCOMPARE(tabs->count(), 3);
            QCOMPARE(tabs->currentIndex(), 0);
            const auto capture = [&](const QString &name) {
                QTest::qWait(50);
                if (!evidence.isEmpty())
                    QVERIFY(dialog->grab().save(evidence + "/preferences-" + name + ".png"));
            };
            capture("general");
            dialog->findChild<QComboBox *>("preferenceTheme")->setCurrentIndex(original.dark ? 1 : 0);
            dialog->findChild<QComboBox *>("preferenceAccent")->setCurrentIndex(1);
            QCOMPARE(ui::current().dark, !original.dark);
            QCOMPARE(ui::current().accent, ui::tokens(!original.dark, "blue").accent);
            capture("preview");
            tabs->setCurrentIndex(1);
            dialog->findChild<QCheckBox *>("preferenceResetWorkspace")->click();
            QCOMPARE(window->workspacePreset(), "model");
            capture("editing");
            tabs->setCurrentIndex(2);
            auto path = dialog->findChild<QLineEdit *>("preferenceBaselineLocation");
            QVERIFY(path && path->isReadOnly() && path->toolTip() == path->text());
            auto size = dialog->findChild<QLabel *>("preferenceBaselineSize");
            QTRY_VERIFY(size->text().contains("on disk"));
            if (QGuiApplication::platformName() == "offscreen") {
                dialog->findChild<QPushButton *>("preferenceCopyCachePath")->click();
                QCOMPARE(QApplication::clipboard()->text(), path->text());
            }
            capture("storage");
            inspected = true;
        });
        action->trigger();
        QVERIFY(inspected);
        QCOMPARE(ui::current().dark, original.dark);
        QCOMPARE(ui::current().accent, original.accent);
        QCOMPARE(window->workspacePreset(), "model");
        QCOMPARE(window->activeCanvas()->document, doc);
        QTimer::singleShot(50, window.get(), [&] {
            auto dialog = window->findChild<QDialog *>("preferencesDialog");
            QVERIFY(dialog);
            dialog->findChild<QCheckBox *>("preferenceResetWorkspace")->setChecked(true);
            dialog->accept();
        });
        action->trigger();
        QCOMPARE(window->workspacePreset(), "essentials");
        QCOMPARE(window->activeCanvas()->document, doc);
        QVERIFY(window->close());
    }
    void preferencesApplyAndPersist() {
        {
            auto window = open("preferences.ini");
            QTimer::singleShot(150, window.get(), [] {
                auto dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                QVERIFY(dialog && dialog->objectName() == "preferencesDialog");
                dialog->findChild<QComboBox *>("preferenceTheme")->setCurrentIndex(1);
                dialog->findChild<QComboBox *>("preferenceAccent")->setCurrentIndex(1);
                dialog->findChild<QSpinBox *>("preferenceHistory")->setValue(8);
                dialog->findChild<QCheckBox *>("preferenceReopen")->setChecked(false);
                dialog->findChild<QCheckBox *>("preferenceTips")->setChecked(false);
                dialog->findChild<QCheckBox *>("preferencePixelGrid")->setChecked(false);
                dialog->accept();
            });
            window->findChild<QAction *>("preferencesCommand")->trigger();
            QVERIFY(!window->findChild<QAction *>("darkThemeCommand")->isChecked());
            QVERIFY(window->findChild<QAction *>("accent-blue")->isChecked());
            QVERIFY(!window->findChild<QCheckBox *>("pixelGrid")->isChecked());
            QVERIFY(!window->findChild<QAction *>("pixelGridCommand")->isChecked());
            QCOMPARE(qApp->palette().color(QPalette::Window), ui::tokens(false, "blue").window);
            QVERIFY(window->close());
        }
        const auto saved = Settings(temporary.filePath("preferences/preferences.ini")).load();
        QVERIFY(!saved.dark);
        QCOMPARE(saved.accent, QString("blue"));
        QCOMPARE(saved.historyMiB, 8);
        QVERIFY(!saved.reopenLast);
        QVERIFY(!saved.showTips);
        QVERIFY(!saved.pixelGrid);
        // Placeholder text stays legible in the light theme (a baseline defect).
        const auto placeholder = qApp->palette().color(QPalette::PlaceholderText);
        const auto base = qApp->palette().color(QPalette::Base);
        QVERIFY(qAbs(placeholder.lightness() - base.lightness()) > 80);
        auto window = open("preferences.ini");
        QVERIFY(!window->findChild<QAction *>("darkThemeCommand")->isChecked());
        window->findChild<QAction *>("darkThemeCommand")->setChecked(true);
        QVERIFY(window->close());
    }
    void compactWindowKeepsWorkspaceUsable() {
        const auto pack = makePack(temporary.filePath("compact"));
        auto window = open("compact.ini", pack);
        window->resize(window->minimumSize());
        QTest::qWait(60);
        QCOMPARE(window->size(), QSize(800, 550));
        for (const auto &name : {"essentials", "texture", "animation", "model", "uv"}) {
            qInfo() << "compact preset" << name;
            window->findChild<QAction *>(QString("workspacePreset-") + name)->trigger();
            QTest::qWait(30);
            auto central = window->centralWidget();
            QVERIFY2(central->width() >= 200 && central->height() >= 150,
                     qPrintable(QString("%1: %2x%3").arg(name).arg(central->width()).arg(central->height())));
            for (auto dock : window->findChildren<QDockWidget *>())
                if (shown(dock) && !dock->isFloating())
                    QVERIFY2(dock->width() > 40 && dock->height() > 40, qPrintable(dock->objectName()));
            // Toolbars overflow into extension menus/scroll rather than clipping off-window.
            for (auto bar : window->findChildren<QToolBar *>())
                if (bar->isVisible())
                    QVERIFY(window->rect().contains(QRect(bar->mapTo(window.get(), QPoint()), bar->size())));
        }
        QVERIFY(window->close());
    }
};
QTEST_MAIN(Phase3BTests)
#include "phase3b_test.moc"
