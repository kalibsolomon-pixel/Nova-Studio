// SPDX-License-Identifier: GPL-3.0-or-later
#include "monitor.h"
#include "window.h"
#include <QAbstractItemModelTester>
#include <QComboBox>
#include <QMenu>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>
class IndexingTests : public QObject {
    Q_OBJECT
    void file(const QString &path, QRgb color = 0) {
        QImage im(16, 16, QImage::Format_RGBA8888);
        im.fill(QColor::fromRgba(color));
        // The model's thumbnail pool may still be reading the previous file. The production
        // writer must replace it without help from the fixture (Phase 4-F).
        QString error;
        const bool saved = nova::savePng(path, im, &error);
        QVERIFY2(saved, qPrintable(error));
    }
  private slots:
    void refreshedSubtreesMatchFullScan() {
        QTemporaryDir tmp;
        const auto folder = QString("assets/nova/textures/block");
        QVERIFY(QDir().mkpath(tmp.path() + '/' + folder));
        for (int i = 0; i < 80; ++i) file(tmp.path() + '/' + folder + QString("/t%1.png").arg(i));
        auto writeMeta = [&](const QString &name) {
            QFile f(tmp.path() + '/' + folder + '/' + name + ".mcmeta");
            QVERIFY(f.open(QIODevice::WriteOnly)); f.write("{}");
        };
        writeMeta("t0.png");
        auto index = nova::Index::scan(tmp.path());
        auto equalScan = [&] {
            const auto full = nova::Index::scan(tmp.path());
            QCOMPARE(index.error, QString());
            QCOMPARE(index.files, full.files);
            QCOMPARE(index.directories, full.directories);
            QCOMPARE(index.records.size(), full.records.size());
            for (auto it = full.records.cbegin(); it != full.records.cend(); ++it) {
                const auto actual = index.records.value(it.key());
                QCOMPARE(actual.metadataReference, it->metadataReference);
                QCOMPARE(actual.nameSpace, it->nameSpace);
                QCOMPARE(actual.category, it->category);
                QCOMPARE(actual.filesystemPath, it->filesystemPath);
                QCOMPARE(actual.size, it->size);
            }
        };
        index = nova::Index::refresh(tmp.path(), index, {folder + "/t0.png"}); equalScan();
        writeMeta("t1.png");
        index = nova::Index::refresh(tmp.path(), index, {folder + "/t1.png.mcmeta"}); equalScan();
        // Remove only a test-owned sidecar; every other source must remain intact.
        QVERIFY(QFile::remove(tmp.path() + '/' + folder + "/t0.png.mcmeta"));
        index = nova::Index::refresh(tmp.path(), index, {folder + "/t0.png.mcmeta"}); equalScan();
        index = nova::Index::refresh(tmp.path(), index, {"assets", folder}); equalScan();
        QVERIFY(QDir(tmp.path() + "/assets/nova/textures").rename("block", "renamed"));
        index = nova::Index::refresh(tmp.path(), index, {folder, "assets/nova/textures/renamed"}); equalScan();
    }
    void incrementalModel() {
        QTemporaryDir tmp;
        QDir().mkpath(tmp.path() + "/assets/a/textures/block/empty");
        file(tmp.path() + "/assets/a/textures/block/x.png");
        auto index = nova::Index::scan(tmp.path());
        nova::AssetModel model;
        model.setIndex(index, tmp.path());
        QAbstractItemModelTester tester(&model,
                                        QAbstractItemModelTester::FailureReportingMode::QtTest);
        QSignalSpy reset(&model, &QAbstractItemModel::modelReset);
        file(tmp.path() + "/assets/a/textures/block/y.png", 1);
        auto next = nova::Index::refresh(tmp.path(), index, {"assets/a/textures/block/y.png"});
        model.applyIndex(next, {"assets/a/textures/block/y.png"});
        QVERIFY(model.indexFor("assets/a/textures/block/y.png").isValid());
        QCOMPARE(reset.count(), 0);
        QVERIFY(QDir(tmp.path() + "/assets/a/textures").rename("block", "renamed"));
        next = nova::Index::refresh(tmp.path(), next,
                                    {"assets/a/textures/block", "assets/a/textures/renamed"});
        model.applyIndex(next, {"assets/a/textures/block", "assets/a/textures/renamed"});
        QVERIFY(!model.indexFor("assets/a/textures/block/x.png").isValid());
        QVERIFY(model.indexFor("assets/a/textures/renamed/empty").isValid());
        QVERIFY(QFile::remove(tmp.path() + "/assets/a/textures/renamed/x.png"));
        next = nova::Index::refresh(tmp.path(), next, {"assets/a/textures/renamed/x.png"});
        model.applyIndex(next, {"assets/a/textures/renamed/x.png"});
        QVERIFY(!model.indexFor("assets/a/textures/renamed/x.png").isValid());
        QCOMPARE(reset.count(), 0);
        QVERIFY(QDir().rmdir(tmp.path() + "/assets/a/textures/renamed/empty"));
        QFile replacement(tmp.path() + "/assets/a/textures/renamed/empty");
        QVERIFY(replacement.open(QIODevice::WriteOnly));
        replacement.write("asset");
        replacement.close();
        next = nova::Index::refresh(tmp.path(), next, {"assets/a/textures/renamed/empty"});
        model.applyIndex(next, {"assets/a/textures/renamed/empty"});
        QVERIFY(!model.isDirectory(model.indexFor("assets/a/textures/renamed/empty")));
        auto cancel = std::make_shared<std::atomic_bool>(true);
        QCOMPARE(nova::Index::scan(tmp.path(), cancel).error, QString("Cancelled"));
    }
    void nativeMonitor() {
        QTemporaryDir tmp;
        nova::DirectoryMonitor monitor;
        QVERIFY(monitor.watch(tmp.path()));
        QSignalSpy changed(&monitor, &nova::DirectoryMonitor::changed),
            uncertain(&monitor, &nova::DirectoryMonitor::uncertain);
        for (int i = 0; i < 100; ++i)
            file(tmp.path() + QString("/%1.png").arg(i));
        QTRY_VERIFY_WITH_TIMEOUT(changed.count() > 0, 5000);
        monitor.simulateOverflow();
        QCOMPARE(uncertain.count(), 1);
        monitor.stop();
    }
    void searchRevealsMatchesInBothViewsAndRestoresLocation() {
        QTemporaryDir pack, settings;
        const QString stone = "assets/nova/textures/block/stone.png";
        const QString apple = "assets/nova/textures/item/apple.png";
        for (const auto &path : {stone, apple}) {
            QVERIFY(QDir().mkpath(QFileInfo(pack.filePath(path)).absolutePath()));
            file(pack.filePath(path));
        }
        qApp->setProperty("settingsFile", settings.filePath("settings.ini"));
        QElapsedTimer time;
        time.start();
        nova::Window window(pack.path(), {}, time);
        window.show();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        auto tree = window.findChild<QTreeView *>("assetTree");
        auto grid = window.findChild<QListView *>("assetGrid");
        auto search = window.findChild<QLineEdit *>("assetSearch");
        auto category = window.findChild<QComboBox *>("assetCategory");
        auto crumb = window.findChild<QLabel *>("assetBreadcrumb");
        auto empty = window.findChild<QLabel *>("assetGridEmptyState");
        auto up = window.findChild<QToolButton *>("assetParent");
        QTRY_VERIFY(window.activeCanvas());
        QTRY_COMPARE(tree->currentIndex().data(Qt::UserRole).toString(), stone);
        auto previous = window.findChild<QToolButton *>("previousAssetMatch");
        auto next = window.findChild<QToolButton *>("nextAssetMatch");
        QVERIFY(previous->isHidden() && next->isHidden());
        search->setFocus();
        search->setText(".png");
        QVERIFY(previous->isVisible() && next->isVisible());
        QTest::keyClick(search, Qt::Key_Down);
        QCOMPARE(tree->currentIndex().data(Qt::UserRole).toString(), apple);
        QTest::keyClick(search, Qt::Key_Down);
        QCOMPARE(tree->currentIndex().data(Qt::UserRole).toString(), stone);
        QTest::keyClick(search, Qt::Key_Up);
        QCOMPARE(tree->currentIndex().data(Qt::UserRole).toString(), apple);
        window.findChild<QPushButton *>("assetModeGrid")->click();
        auto slider = window.findChild<QSlider *>("thumbnailSize");
        auto sizeLabel = window.findChild<QLabel *>("thumbnailSizeLabel");
        QVERIFY(slider->isVisible() && sizeLabel->isVisible());
        slider->setValue(96);
        QCOMPARE(sizeLabel->text(), "96 px");
        QCOMPARE(grid->iconSize(), QSize(96, 96));
        QCOMPARE(grid->currentIndex().data(Qt::UserRole).toString(), apple);
        previous->click();
        QCOMPARE(grid->currentIndex().data(Qt::UserRole).toString(), stone);
        next->click();
        QCOMPARE(grid->currentIndex().data(Qt::UserRole).toString(), apple);
        QCOMPARE(window.focusWidget(), search);
        QTest::keyClick(search, Qt::Key_Escape);
        QCOMPARE(grid->currentIndex().data(Qt::UserRole).toString(), stone);
        search->setFocus();
        search->setText("NoVa:item/apple");
        QCOMPARE(grid->currentIndex().data(Qt::UserRole).toString(), apple);
        search->setText("another:item/apple");
        QVERIFY(!grid->currentIndex().isValid());
        search->setText("nova:item/app.*");
        QVERIFY(!grid->currentIndex().isValid());
        search->setText('"' + QDir::toNativeSeparators(pack.filePath(apple)) + '"');
        QCOMPARE(tree->currentIndex().data(Qt::UserRole).toString(), apple);
        search->setText(pack.path() + "-backup/" + apple);
        QVERIFY(!tree->currentIndex().isValid());
        search->setText(R"(item\APPLE)");
        QCOMPARE(tree->currentIndex().data(Qt::UserRole).toString(), apple);
        QCOMPARE(grid->currentIndex().data(Qt::UserRole).toString(), apple);
        QCOMPARE(crumb->text(), "item");
        QCOMPARE(grid->rootIndex(), grid->currentIndex().parent());
        QVERIFY(window.activeCanvas()->document->path.endsWith(stone));
        // Inspect the context menu without writing to the desktop clipboard.
        QTRY_VERIFY(grid->visualRect(grid->currentIndex()).isValid());
        QString copyId;
        QTimer::singleShot(0, &window, [&] {
            auto menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (menu) {
                if (auto copy = menu->findChild<QAction *>("copyMinecraftId"))
                    copyId = copy->statusTip();
                menu->close();
            }
        });
        emit grid->customContextMenuRequested(grid->visualRect(grid->currentIndex()).center());
        QCOMPARE(copyId, "nova:item/apple");
        search->setText("no-such-asset");
        QVERIFY(!empty->isHidden());
        QVERIFY(!next->isEnabled() && !previous->isEnabled());
        QVERIFY(!grid->currentIndex().isValid());
        QTest::keyClick(search, Qt::Key_Escape);
        QVERIFY(search->text().isEmpty());
        QVERIFY(empty->isHidden());
        QCOMPARE(crumb->text(), "block");
        QCOMPARE(grid->currentIndex().data(Qt::UserRole).toString(), stone);
        category->setCurrentText("Models");
        QVERIFY(!empty->isHidden() && up->isHidden());
        category->setCurrentText("Items");
        QVERIFY(empty->isHidden());
        QCOMPARE(crumb->text(), "Items");
        search->setText("apple");
        QTest::keyClick(search, Qt::Key_Return);
        QTRY_VERIFY(window.activeCanvas()->document->path.endsWith(apple));
        category->setCurrentIndex(0);
        search->clear();
        QCOMPARE(crumb->text(), "item");
        up->click();
        QCOMPARE(crumb->text(), "textures");
        QCOMPARE(grid->currentIndex().data(Qt::UserRole).toString(), "assets/nova/textures/item");
        search->setText("apple");
        QCOMPARE(grid->currentIndex().data(Qt::UserRole).toString(), apple);
        search->clear();
        QCOMPARE(grid->currentIndex().data(Qt::UserRole).toString(), "assets/nova/textures/item");
        search->setText("missing");
        category->setCurrentText("Models");
        // Reveal a background tab with a hidden panel and an unrelated filter.
        auto dock = window.findChild<QDockWidget *>("assets");
        auto bar = window.findChild<QTabBar *>("documentTabs");
        QCOMPARE(bar->count(), 2);
        dock->hide();
        copyId.clear();
        QTimer::singleShot(0, &window, [&] {
            auto menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu)
                return;
            if (auto copy = menu->findChild<QAction *>("copyMinecraftId"))
                copyId = copy->statusTip();
            auto reveal = menu->findChild<QAction *>("revealTabInAssets");
            if (reveal && reveal->isEnabled()) {
                menu->setActiveAction(reveal);
                QTest::keyClick(menu, Qt::Key_Return);
            } else
                menu->close();
        });
        emit bar->customContextMenuRequested(bar->tabRect(0).center());
        QCOMPARE(copyId, "nova:block/stone");
        QVERIFY(dock->isVisible());
        QVERIFY(search->text().isEmpty());
        QCOMPARE(category->currentIndex(), 0);
        QCOMPARE(grid->currentIndex().data(Qt::UserRole).toString(), stone);
        QCOMPARE(crumb->text(), "block");
        QVERIFY(window.activeCanvas()->document->path.endsWith(apple));
        auto parents = up->menu();
        emit parents->aboutToShow();
        QCOMPARE(parents->actions().size(), 4);
        QCOMPARE(parents->actions().first()->text(), "textures");
        QCOMPARE(parents->actions().last()->text(), "Project");
        parents->actions().at(1)->trigger();
        QCOMPARE(crumb->text(), "nova");
        QCOMPARE(grid->currentIndex().data(Qt::UserRole).toString(), "assets/nova/textures");
        window.findChild<QPushButton *>("assetModeTree")->click();
        QVERIFY(!sizeLabel->isVisible() && !slider->isVisible());
        search->setText("missing");
        category->setCurrentText("Models");
        window.findChild<QAction *>("closeProjectCommand")->trigger();
        QVERIFY(search->text().isEmpty());
        QCOMPARE(category->currentIndex(), 0);
        QVERIFY(crumb->isHidden() && up->isHidden());
        QVERIFY(empty->text().contains("No resource pack open"));
        QVERIFY(window.close());
    }
    void liveUpdatesAndSwitching() {
        QTemporaryDir tmp, other;
        QDir().mkpath(tmp.path() + "/assets/a/textures/block");
        file(tmp.path() + "/assets/a/textures/block/x.png");
        qApp->setProperty("settingsFile", other.path() + "/settings.ini");
        QElapsedTimer time;
        time.start();
        nova::Window window(tmp.path(), {}, time);
        window.show();
        auto model = window.findChild<nova::AssetModel *>();
        auto tree = window.findChild<QTreeView *>("assetTree");
        QTRY_VERIFY(model->indexFor("assets/a/textures/block/x.png").isValid());
        for (int i = 0; i < 20; ++i)
            file(tmp.path() + QString("/assets/a/textures/block/new%1.png").arg(i));
        QTRY_VERIFY_WITH_TIMEOUT(model->indexFor("assets/a/textures/block/new19.png").isValid(),
                                 10000);
        QVERIFY(QFile::remove(tmp.path() + "/assets/a/textures/block/new19.png"));
        QTRY_VERIFY(!model->indexFor("assets/a/textures/block/new19.png").isValid());
        auto category = window.findChild<QComboBox *>("assetCategory");
        category->setCurrentText("Blocks");
        QVERIFY(tree->model()->rowCount() > 0);
        category->setCurrentIndex(0);
        auto path = window.findChild<QLineEdit *>("projectPath");
        path->setText(other.path());
        emit path->returnPressed();
        path->setText(tmp.path());
        emit path->returnPressed();
        QTRY_VERIFY_WITH_TIMEOUT(model->indexFor("assets/a/textures/block/x.png").isValid(), 10000);
        window.findChild<nova::DirectoryMonitor *>()->simulateOverflow();
        QTest::qWait(800);
        QVERIFY(model->indexFor("assets/a/textures/block/x.png").isValid());
        QVERIFY(window.close());
    }
    void cacheLimits() {
        QTemporaryDir tmp;
        for (int i = 0; i < 400; ++i)
            file(tmp.path() + QString("/%1.png").arg(i), QRgb(i));
        nova::AssetModel model;
        model.setIndex(nova::Index::scan(tmp.path()), tmp.path());
        for (int pass = 0; pass < 5; ++pass) {
            for (int i = 0; i < 400; ++i)
                model.data(model.indexFor(QString("%1.png").arg(i)), Qt::DecorationRole);
            QTest::qWait(100);
            QVERIFY(model.cachedBytes() <= 4 * 1024 * 1024);
            QVERIFY(model.pendingCount() <= 128);
        }
        file(tmp.path() + "/0.png", 123);
        model.applyIndex(nova::Index::scan(tmp.path()), {"0.png"});
        QVERIFY(model.cachedBytes() <= 4 * 1024 * 1024);
        auto index = nova::Index::scan(tmp.path());
        for (int i = 0; i < 12; ++i) {
            file(tmp.path() + "/0.png", qRgba(i, 30, 60, 255));
            index = nova::Index::refresh(tmp.path(), index, {"0.png"});
            model.applyIndex(index, {"0.png"});
            model.data(model.indexFor("0.png"), Qt::DecorationRole);
        }
        auto expected = QColor(11, 30, 60, 255);
        QTRY_COMPARE_WITH_TIMEOUT(model.data(model.indexFor("0.png"), Qt::DecorationRole)
                                      .value<QIcon>()
                                      .pixmap(64, 64)
                                      .toImage()
                                      .pixelColor(0, 0),
                                  expected, 10000);
    }
    void contentUpdatesPreserveCategoryAndPersistentIndexes() {
        QTemporaryDir tmp;
        const auto path = QString("assets/nova/textures/block/t.png");
        QVERIFY(QDir().mkpath(QFileInfo(tmp.path() + '/' + path).absolutePath()));
        file(tmp.path() + '/' + path, qRgb(13, 81, 120));
        auto index = nova::Index::scan(tmp.path());
        nova::AssetModel model;
        model.setIndex(index, tmp.path());
        model.setCategory("Blocks");
        QAbstractItemModelTester tester(&model, QAbstractItemModelTester::FailureReportingMode::QtTest);
        QPersistentModelIndex persistent(model.indexFor(path));
        QSignalSpy resets(&model, &QAbstractItemModel::modelReset), updates(&model, &QAbstractItemModel::dataChanged);
        file(tmp.path() + '/' + path, qRgb(99, 47, 201));
        index = nova::Index::refresh(tmp.path(), index, {path});
        model.applyIndex(index, {path});
        QCOMPARE(resets.count(), 0);
        QVERIFY(persistent.isValid());
        QCOMPARE(model.pathFor(persistent), path);
        QVERIFY(!updates.isEmpty());
        QTRY_COMPARE_WITH_TIMEOUT(model.data(persistent, Qt::DecorationRole).value<QIcon>()
            .pixmap(64, 64).toImage().pixelColor(0, 0), QColor(99, 47, 201), 10000);
        file(tmp.path() + "/assets/nova/textures/block/new.png", qRgb(1, 2, 3));
        index = nova::Index::refresh(tmp.path(), index, {"assets/nova/textures/block/new.png"});
        model.applyIndex(index, {"assets/nova/textures/block/new.png"});
        QCOMPARE(resets.count(), 1);
        QVERIFY(model.indexFor("assets/nova/textures/block/new.png").isValid());
    }
    void contentUpdatesInvalidateThumbnailsOutsideVisibleCategory() {
        QTemporaryDir tmp;
        const auto path = QString("assets/nova/textures/item/t.png");
        QVERIFY(QDir().mkpath(QFileInfo(tmp.path() + '/' + path).absolutePath()));
        QVERIFY(QDir().mkpath(tmp.path() + "/assets/nova/textures/block"));
        file(tmp.path() + '/' + path, qRgb(10, 20, 30));
        file(tmp.path() + "/assets/nova/textures/block/b.png", qRgb(80, 90, 100));
        auto index = nova::Index::scan(tmp.path());
        nova::AssetModel model; model.setIndex(index, tmp.path());
        auto color = [&] { return model.data(model.indexFor(path), Qt::DecorationRole)
            .value<QIcon>().pixmap(64, 64).toImage().pixelColor(0, 0); };
        QTRY_COMPARE_WITH_TIMEOUT(color(), QColor(10, 20, 30), 10000);
        model.setCategory("Blocks");
        QVERIFY(!model.indexFor(path).isValid());
        file(tmp.path() + '/' + path, qRgb(200, 70, 90));
        index = nova::Index::refresh(tmp.path(), index, {path});
        model.applyIndex(index, {path});
        model.setCategory("Items");
        QTRY_COMPARE_WITH_TIMEOUT(color(), QColor(200, 70, 90), 10000);
    }
};
QTEST_MAIN(IndexingTests)
#include "indexing_test.moc"
