// SPDX-License-Identifier: GPL-3.0-or-later
// Phase 4-G: application-wide search (Ctrl+K). Coverage, ranking for the example queries,
// keyboard-only use from every workspace, activation through the existing handlers, settings
// navigation, context-dependent availability, shortcut conflicts and responsiveness.
#include "search.h"
#include "window.h"
#include <QDockWidget>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QTemporaryDir>
#include <QtTest>
#include <QtWidgets>

using namespace nova;

class Phase4gSearchTest : public QObject {
    Q_OBJECT
    QTemporaryDir temporary;
    QString evidence = qEnvironmentVariable("NOVA_PHASE4G_EVIDENCE");
    QString root;
    std::unique_ptr<Window> window;

    QString scaleLabel() const { return qEnvironmentVariable("QT_SCALE_FACTOR", "1"); }
    static bool displaysTexture(QListWidget *list, int row, QColor expected) {
        const auto rect = list->visualItemRect(list->item(row));
        if (!rect.isValid())
            return false;
        const auto pixels = list->viewport()->grab(rect).toImage();
        for (int y = 0; y < pixels.height(); ++y)
            for (int x = 0; x < pixels.width() / 4; ++x)
                if (pixels.pixelColor(x, y) == expected)
                    return true;
        return false;
    }
    static QStringList titles(const SearchIndex &index, const QString &query, int count) {
        QStringList out;
        for (const auto &result : index.query(query, count))
            out << (result.entry >= 0 ? index.entries[result.entry].title : "asset:" + result.asset);
        return out;
    }
    // Runs body against the next modal dialog with this object name.
    void onModal(const QString &name, std::function<void(QDialog *)> body) {
        auto timer = new QTimer(this);
        timer->setInterval(10);
        auto started = std::make_shared<QElapsedTimer>();
        started->start();
        connect(timer, &QTimer::timeout, this, [=] {
            auto dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (dialog && dialog->objectName() == name && dialog->isVisible()) {
                timer->stop();
                timer->deleteLater();
                body(dialog);
                // A failed check returns from body early; never leave the modal open.
                if (dialog->isVisible())
                    dialog->reject();
            } else if (started->elapsed() > 10000) {
                timer->stop();
                timer->deleteLater();
                if (auto stray = QApplication::activeModalWidget())
                    stray->close();
                QFAIL(qPrintable("Modal did not appear: " + name));
            }
        });
        timer->start();
    }
    // Opens Search with the keyboard and types a query; body inspects the open dialog.
    void search(const QString &query, std::function<void(QDialog *, QLineEdit *, QListWidget *)> body) {
        onModal("commandPalette", [=](QDialog *dialog) {
            auto edit = dialog->findChild<QLineEdit *>("commandQuery");
            auto list = dialog->findChild<QListWidget *>("commandList");
            QVERIFY(edit && list);
            QCOMPARE(dialog->focusWidget(), edit);
            QTest::keyClicks(edit, query);
            body(dialog, edit, list);
            if (dialog->isVisible())
                QTest::keyClick(edit, Qt::Key_Escape);
            QVERIFY(!dialog->isVisible());
        });
        window->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(window.get()));
        QTest::keyClick(window.get(), Qt::Key_K, Qt::ControlModifier);
        QTRY_VERIFY(!QApplication::activeModalWidget());
    }

  private slots:
    void initTestCase() {
        root = temporary.filePath("Search Pack");
        QDir().mkpath(root + "/assets/nova/textures/block");
        QDir().mkpath(root + "/assets/nova/models/block");
        QFile meta(root + "/pack.mcmeta");
        QVERIFY(meta.open(QIODevice::WriteOnly));
        meta.write(R"({"pack":{"pack_format":75,"description":"search"}})");
        meta.close();
        QImage image(16, 16, QImage::Format_RGBA8888);
        for (int i = 0; i < 3000; ++i) {
            image.fill(QColor::fromHsv((37 * i) % 360, 120, 160));
            QVERIFY(image.save(QString("%1/assets/nova/textures/block/stone_variant_%2.png").arg(root).arg(i)));
        }
        image.fill(QColor(80, 120, 160));
        QVERIFY(image.save(root + "/assets/nova/textures/block/ruby_ore.png"));
        qApp->setProperty("settingsFile", temporary.filePath("search.ini"));
        QElapsedTimer started;
        started.start();
        window = std::make_unique<Window>(root, QString{}, started);
        window->resize(1280, 800);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        QTRY_VERIFY_WITH_TIMEOUT(window->searchIndex().assets.size() >= 3001, 30000);
    }
    void cleanupTestCase() {
        if (window)
            window->close();
        window.reset();
    }

    void indexCoversTheApplication() {
        const auto index = window->searchIndex();
        QMap<QString, int> categories;
        for (const auto &entry : index.entries)
            ++categories[entry.category];
        for (const auto &category : {"Command", "Tool", "Setting", "Workspace", "Panel"})
            QVERIFY2(categories.value(category) > 0, category);
        QVERIFY(categories["Workspace"] == 5);
        QVERIFY(categories["Tool"] >= 8);
        QVERIFY(index.entries.size() > 120);
        // Search lists commands from the menus themselves; it never lists itself.
        QStringList objects;
        for (const auto &entry : index.entries)
            if (entry.action)
                objects << entry.action->objectName();
        for (const auto &name : {"editUndo", "editRedo", "saveCommand", "exportAnimation", "testInMinecraft",
                                 "syncTestPack", "mcpAccess", "validateResources", "workspacePreset-uv", "tool-pencil"})
            QVERIFY2(objects.contains(name), name);
        QVERIFY(!objects.contains("commandPaletteCommand"));
        // Every curated alias names an action or panel that exists, so aliases cannot drift silently.
        for (const auto &name : searchAliasNames())
            QVERIFY2(window->findChild<QAction *>(name) || window->findChild<QDockWidget *>(name), qPrintable(name));
        if (!evidence.isEmpty()) {
            QJsonArray rows;
            for (const auto &entry : index.entries)
                rows.append(QJsonObject{{"title", entry.title}, {"category", entry.category}, {"location", entry.location},
                                        {"shortcut", entry.shortcut}, {"keywords", QJsonArray::fromStringList(entry.keywords)},
                                        {"unavailable", entry.unavailable}});
            QDir().mkpath(evidence);
            QFile file(evidence + "/search-index.json");
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(QJsonDocument(QJsonObject{{"entries", rows}, {"assets", index.assets.size()},
                                                 {"categories", QJsonObject::fromVariantMap(QVariantMap(
                                                     [&] { QVariantMap m; for (auto it = categories.begin(); it != categories.end(); ++it) m[it.key()] = it.value(); return m; }()))}})
                           .toJson());
        }
    }
    void exampleQueriesFindTheirDestination() {
        const auto index = window->searchIndex();
        const QList<std::tuple<QString, QString, int>> cases{
            {"export animation", "Export Minecraft Animation…", 1},
            {"minecraft", "Test in Minecraft…", 3},
            {"layers", "Layers", 3},
            {"opacity", "Layer opacity", 3},
            {"uv", "UV Editing", 3},
            {"undo", "Undo", 1},
            {"mcp", "MCP Integration…", 3},
            {"appearance", "Theme", 3},
            {"test in minecraft", "Test in Minecraft…", 1},
            {"ctrl+z", "Undo", 1},
            {"F8", "Validate Resources", 1},
            {"PREFERENCES", "Preferences…", 1},
            {"agent", "Set up an AI agent (MCP)", 3},
            {"flip image hor", "Flip Image Horizontally", 1},
            {"ruby", "asset:assets/nova/textures/block/ruby_ore.png", 1},
        };
        QJsonArray rows;
        for (const auto &[query, expected, within] : cases) {
            const auto found = titles(index, query, 8);
            rows.append(QJsonObject{{"query", query}, {"expected", expected}, {"top", QJsonArray::fromStringList(found)}});
            QVERIFY2(found.mid(0, within).contains(expected),
                     qPrintable(QString("%1 → %2").arg(query, found.join(" | "))));
        }
        QVERIFY(titles(index, "zzzz-no-such-thing", 5).isEmpty());
        if (!evidence.isEmpty()) {
            QFile file(evidence + "/search-examples.json");
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(QJsonDocument(rows).toJson());
        }
    }
    void ranksExactAssetsBeforeVariantsAndUnderstandsResourceIds() {
        SearchIndex index;
        for (int i = 0; i < 100; ++i)
            index.assets << QString("assets/nova/textures/block/ruby_%1.png").arg(i);
        const QString texture = "assets/nova/textures/block/ruby.png";
        const QString model = "assets/nova/models/block/ruby.json";
        index.assets << "assets/other/textures/block/ruby.png" << texture << model;
        index.finish();
        using Scope = SearchIndex::Scope;
        QCOMPARE(index.query("ruby").first().asset, index.assets.at(100));
        QCOMPARE(index.query("NOVA:block/ruby", 1).first().asset, texture);
        QCOMPARE(index.query("nova:block/ruby", 1, Scope::Models).first().asset, model);
        QCOMPARE(index.query(R"(assets\nova\textures\block\ruby.png)").first().asset, texture);
        index.projectRoot = "C:/My Packs/Example";
        const auto quoted = QStringLiteral(R"("C:\My Packs\Example\assets\nova\textures\block\ruby.png")");
        QCOMPARE(index.query(quoted, 1, Scope::Textures).value(0).asset, texture);
        QCOMPARE(index.query("file:///C:/My%20Packs/Example/" + texture).value(0).asset, texture);
        QVERIFY(index.query("C:/My Packs/Example Two/" + texture, 1, Scope::Textures).isEmpty());
        QVERIFY(index.query("C:/Other/" + texture, 1, Scope::Textures).isEmpty());
        QCOMPARE(index.query("", 20, Scope::Models).size(), 1);
        QCOMPARE(index.query("r", 10, Scope::Textures).size(), 10);
        QVERIFY(index.query("ruby", 10, Scope::Actions).isEmpty());
        QVERIFY(index.query("unknown:block/ruby").isEmpty());
    }
    void matchesAlternateShortcutsAndRequiresEveryWord() {
        SearchEntry entry;
        entry.title = "Export Animation";
        entry.shortcut = "Ctrl+E, Ctrl+Shift+E, F6";
        QVERIFY(searchScore(entry, "ctrl+e") >= 150);
        QVERIFY(searchScore(entry, "ctrl shift e") >= 150);
        QVERIFY(searchScore(entry, "f6") >= 150);
        QCOMPARE(searchScore(entry, "export export export export missing"), -1);
    }
    void thumbnailsFollowTheViewportAcrossAssetCategories() {
        AssetModel previews;
        previews.setIndex(Index::scan(root), root);
        previews.setCategory("Items"); // All 3,001 test textures live under block.
        SearchIndex index;
        index.previews = &previews;
        index.assets = previews.files();
        index.finish();
        QSet<QString> loaded;
        connect(&previews, &AssetModel::assetIconReady, this, [&](const QString &path) { loaded.insert(path); });
        SearchDialog dialog(index, window.get(), SearchIndex::Scope::Textures);
        auto list = dialog.findChild<QListWidget *>("commandList");
        QCOMPARE(list->count(), 60);
        QCOMPARE(previews.pendingCount(), 0);
        const auto first = list->item(0)->toolTip();
        const auto distant = list->item(45)->toolTip();
        QVERIFY(!previews.indexFor(first).isValid());
        dialog.show();
        QTRY_VERIFY(loaded.contains(first));
        QTRY_COMPARE(previews.pendingCount(), 0);
        QVERIFY(!loaded.contains(distant));
        QVERIFY(loaded.size() < 25);
        auto icon = previews.assetIcon(first).pixmap(22, 22);
        QCOMPARE(icon.toImage().pixelColor(10, 10), QColor(80, 120, 160));
        QVERIFY(displaysTexture(list, 0, QColor(80, 120, 160)));
        list->scrollToItem(list->item(45), QAbstractItemView::PositionAtCenter);
        QTRY_VERIFY(loaded.contains(distant));
        QTRY_COMPARE(previews.pendingCount(), 0);
        QVERIFY(loaded.size() < 50);
        QVERIFY(displaysTexture(list, 45, QImage(root + '/' + distant).pixelColor(0, 0)));
        dialog.close();
    }
    void assetScopeKeepsQueryAndDistinguishesFolders() {
        search("stone_variant_1", [&](QDialog *dialog, QLineEdit *edit, QListWidget *list) {
            auto scope = dialog->findChild<QComboBox *>("searchScope");
            QVERIFY(scope);
            QTest::keyClick(edit, Qt::Key_Tab, Qt::ControlModifier);
            QCOMPARE(scope->currentText(), "Actions");
            QVERIFY(!list->currentItem());
            QTest::keyClick(edit, Qt::Key_Tab, Qt::ControlModifier);
            QCOMPARE(scope->currentText(), "Textures");
            QCOMPARE(dialog->findChild<QLabel *>("searchEnterHint")->text(), "open");
            QCOMPARE(dialog->focusWidget(), edit);
            QCOMPARE(edit->text(), "stone_variant_1");
            QCOMPARE(list->currentItem()->text(), "stone_variant_1.png");
            QCOMPARE(list->currentItem()->toolTip(), "assets/nova/textures/block/stone_variant_1.png");
            const auto expected = QImage(root + '/' + list->currentItem()->toolTip()).pixelColor(0, 0);
            QTRY_VERIFY_WITH_TIMEOUT(displaysTexture(list, 0, expected), 3000);
            if (!evidence.isEmpty()) {
                QTest::qWait(50);
                QVERIFY(dialog->grab().save(evidence + "/search-textures.png"));
            }
            QCOMPARE(list->count(), 60);
            list->scrollToBottom();
            QTRY_VERIFY(list->count() > 60);
            list->setCurrentRow(list->count() - 1);
            const int previous = list->currentRow();
            QTest::keyClick(edit, Qt::Key_PageDown);
            QCOMPARE(list->currentRow(), previous + 8);
            list->setFocus();
            QTest::keyClick(list, Qt::Key_Backspace);
            QCOMPARE(edit->text(), "stone_variant_");
            QCOMPARE(list->currentRow(), 0);
            QCOMPARE(dialog->focusWidget(), edit);
            QTest::keyClick(edit, Qt::Key_Tab, Qt::ControlModifier);
            QCOMPARE(scope->currentText(), "Models");
            QVERIFY(!list->currentItem());
            QTest::keyClick(edit, Qt::Key_Return);
            QVERIFY(dialog->isVisible());
        });
    }
    void opensFromEveryWorkspaceWithTheKeyboard() {
        for (const auto &preset : {"essentials", "texture", "animation", "model", "uv"}) {
            window->findChild<QAction *>(QString("workspacePreset-") + preset)->trigger();
            QCOMPARE(window->workspacePreset(), QString(preset));
            bool sawCurrent = false;
            search("workspace", [&](QDialog *, QLineEdit *, QListWidget *list) {
                for (int i = 0; i < list->count(); ++i)
                    if (list->item(i)->text().endsWith("(current)"))
                        sawCurrent = true;
            });
            QVERIFY2(sawCurrent, preset);
        }
        // Switching workspace through Search uses the existing preset action.
        window->findChild<QAction *>("workspacePreset-essentials")->trigger();
        search("uv editing", [](QDialog *, QLineEdit *edit, QListWidget *list) {
            QCOMPARE(list->currentItem()->text(), QString("UV Editing"));
            QTest::keyClick(edit, Qt::Key_Return);
        });
        QCOMPARE(window->workspacePreset(), QString("uv"));
        window->findChild<QAction *>("workspacePreset-essentials")->trigger();
        // Ctrl+Shift+P keeps working.
        onModal("commandPalette", [](QDialog *dialog) { dialog->reject(); });
        window->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(window.get()));
        QTest::keyClick(window.get(), Qt::Key_P, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY(!QApplication::activeModalWidget());
    }
    void resultsRunTheSameHandlersAsMenus() {
        auto validate = window->findChild<QAction *>("validateResources");
        QSignalSpy triggered(validate, &QAction::triggered);
        search("validate res", [](QDialog *, QLineEdit *edit, QListWidget *list) {
            // Arrow keys move through results; Enter runs the selected one.
            QTest::keyClick(edit, Qt::Key_Down);
            QTest::keyClick(edit, Qt::Key_Up);
            QCOMPARE(list->currentRow(), 0);
            QTest::keyClick(edit, Qt::Key_Return);
        });
        QCOMPARE(triggered.count(), 1);
        QTRY_VERIFY(window->findChild<QDockWidget *>("resourceProblems")->isVisible());
        // A panel result shows the panel; it never hides an open one.
        auto layers = window->findChild<QDockWidget *>("layers");
        layers->hide();
        search("layers", [](QDialog *, QLineEdit *edit, QListWidget *list) {
            QCOMPARE(list->currentItem()->text(), QString("Layers"));
            QTest::keyClick(edit, Qt::Key_Return);
        });
        QTRY_VERIFY(layers->isVisible());
        search("layers", [](QDialog *, QLineEdit *edit, QListWidget *) { QTest::keyClick(edit, Qt::Key_Return); });
        QVERIFY(layers->isVisible());
        // Assets open through the same path as related-asset navigation.
        search("ruby_ore", [](QDialog *, QLineEdit *edit, QListWidget *) { QTest::keyClick(edit, Qt::Key_Return); });
        QTRY_VERIFY(window->activeCanvas());
        QVERIFY(window->activeCanvas()->document->path.endsWith("ruby_ore.png"));
    }
    void switchOpenTabKeepsUnsavedPixels() {
        auto tabs = window->findChild<QTabWidget *>("editorTabs");
        QVERIFY(tabs);
        const auto index = window->searchIndex();
        index.openAsset("assets/nova/textures/block/ruby_ore.png");
        auto ruby = window->activeCanvas();
        QVERIFY(ruby && ruby->document->path.endsWith("ruby_ore.png"));
        ruby->document->draw({0, 0}, {0, 0}, qRgba(1, 2, 3, 255));
        ruby->document->finish();
        ruby->changed();
        const auto revert = qScopeGuard([ruby] {
            ruby->document->undo();
            ruby->changed();
        });
        index.openAsset("assets/nova/textures/block/stone_variant_1.png");
        QVERIFY(window->activeCanvas() != ruby);
        const auto count = tabs->count();
        onModal("commandPalette", [&](QDialog *dialog) {
            auto edit = dialog->findChild<QLineEdit *>("commandQuery");
            auto list = dialog->findChild<QListWidget *>("commandList");
            QCOMPARE(dialog->findChild<QComboBox *>("searchScope")->currentText(), "Open tabs");
            QCOMPARE(list->count(), count);
            edit->setText("nova:block/ruby_ore");
            QCOMPARE(list->count(), 1);
            QVERIFY(displaysTexture(list, 0, QColor(1, 2, 3)));
            edit->setText('"' + QDir::toNativeSeparators(ruby->document->path) + '"');
            QCOMPARE(list->count(), 1);
            edit->clear();
            if (!evidence.isEmpty())
                QVERIFY(dialog->grab().save(evidence + "/search-tabs.png"));
            QTest::keyClicks(edit, "ruby unsaved");
            QCOMPARE(dialog->findChild<QLabel *>("searchEnterHint")->text(), "switch");
            QCOMPARE(list->count(), 1);
            QVERIFY(list->currentItem());
            QVERIFY(list->currentItem()->text().contains("ruby_ore.png"));
            QVERIFY(list->currentItem()->data(Qt::AccessibleTextRole).toString().contains("unsaved"));
            QTest::keyClick(edit, Qt::Key_Return);
        });
        window->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(window.get()));
        QTest::keyClick(window.get(), Qt::Key_P, Qt::ControlModifier);
        QCOMPARE(tabs->count(), count);
        QCOMPARE(window->activeCanvas(), ruby);
        QCOMPARE(ruby->document->image.pixel(0, 0), qRgba(1, 2, 3, 255));
    }
    void footerNeverCutsResultText() {
        search("", [](QDialog *, QLineEdit *edit, QListWidget *list) {
            const int rowHeight = list->sizeHintForRow(1);
            list->setFixedHeight(list->sizeHintForRow(0) + 3 * rowHeight + rowHeight / 2 + 2 * list->frameWidth());
            QApplication::processEvents();
            int partial = -1;
            for (int i = 0; i < list->count(); ++i) {
                const auto r = list->visualItemRect(list->item(i));
                if (r.top() < list->viewport()->height() && r.bottom() >= list->viewport()->height()) {
                    partial = i;
                    break;
                }
            }
            QVERIFY(partial > 0);
            QImage untouched(list->viewport()->size(), QImage::Format_ARGB32_Premultiplied);
            untouched.fill(Qt::magenta);
            auto painted = untouched;
            const auto index = list->model()->index(partial, 0);
            QStyleOptionViewItem option;
            option.initFrom(list);
            option.rect = list->visualItemRect(list->item(partial));
            {
                QPainter painter(&painted);
                list->itemDelegate()->paint(&painter, option, index);
            }
            QCOMPARE(painted, untouched); // no half-painted label at the footer
            for (int i = 0; i < partial; ++i)
                QTest::keyClick(edit, Qt::Key_Down);
            QCOMPARE(list->currentRow(), partial);
            QTRY_VERIFY(list->viewport()->rect().contains(list->visualItemRect(list->currentItem())));
            option.rect = list->visualItemRect(list->currentItem());
            option.state |= QStyle::State_Selected;
            {
                QPainter painter(&painted);
                list->itemDelegate()->paint(&painter, option, index);
            }
            QVERIFY(painted != untouched); // keyboard scrolling reveals the complete result
        });
    }
    void settingsResultsFocusTheControl() {
        QString focused;
        onModal("preferencesDialog", [&](QDialog *dialog) {
            QTest::qWait(50); // the focus request runs on the next event-loop turn
            QVERIFY(dialog->focusWidget());
            focused = dialog->focusWidget()->objectName();
            if (!evidence.isEmpty())
                dialog->grab().save(QString("%1/preferences-from-search-%2.png").arg(evidence, scaleLabel()));
            dialog->reject();
        });
        search("accent colour", [](QDialog *, QLineEdit *edit, QListWidget *list) {
            QCOMPARE(list->currentItem()->text(), QString("Accent colour"));
            QTest::keyClick(edit, Qt::Key_Return);
        });
        QTRY_COMPARE(focused, QString("preferenceAccent"));
        onModal("preferencesDialog", [&](QDialog *dialog) {
            QTest::qWait(50);
            if (dialog->focusWidget())
                focused = dialog->focusWidget()->objectName();
            dialog->reject();
        });
        search("vanilla texture cache location", [](QDialog *, QLineEdit *edit, QListWidget *list) {
            QCOMPARE(list->currentItem()->text(), "Vanilla texture cache location");
            QTest::keyClick(edit, Qt::Key_Return);
        });
        QTRY_COMPARE(focused, QString("preferenceBaselineLocation"));
        // MCP results open the matching page of the MCP Integration window.
        search("set up an ai agent", [](QDialog *, QLineEdit *edit, QListWidget *) { QTest::keyClick(edit, Qt::Key_Return); });
        auto mcp = window->findChild<QDialog *>("mcpAccessDialog");
        QTRY_VERIFY(mcp && mcp->isVisible());
        QCOMPARE(mcp->findChild<QTabWidget *>("mcpTabs")->currentIndex(), 1);
        mcp->close();
    }
    void unavailableCommandsExplainWhy() {
        // With every texture closed, image commands are listed but explain what they need.
        while (window->activeCanvas())
            window->findChild<QAction *>("closeDocumentCommand")->trigger();
        auto entryFor = [&](const QString &title) {
            for (const auto &entry : window->searchIndex().entries)
                if (entry.title == title)
                    return entry;
            return SearchEntry{};
        };
        QCOMPARE(entryFor("Flip Image Horizontally").unavailable, QString("Open a texture to use this command."));
        // Availability mirrors the menu exactly: search never invents its own rules for an action.
        QCOMPARE(entryFor("Undo").unavailable.isEmpty(), window->findChild<QAction *>("editUndo")->isEnabled());
        search("flip image horizontal", [](QDialog *dialog, QLineEdit *edit, QListWidget *) {
            QTest::keyClick(edit, Qt::Key_Return);
            QVERIFY(dialog->isVisible()); // nothing ran
            QVERIFY(dialog->findChild<QLabel *>("searchDetail")->text().contains("Unavailable: Open a texture"));
        });
        if (!evidence.isEmpty())
            search("flip image", [&](QDialog *dialog, QLineEdit *, QListWidget *) {
                QTest::qWait(50);
                QVERIFY(dialog->grab().save(QString("%1/search-unavailable-%2.png").arg(evidence, scaleLabel())));
            });
        // Context changes are reflected the next time Search opens.
        search("ruby_ore", [](QDialog *, QLineEdit *edit, QListWidget *) { QTest::keyClick(edit, Qt::Key_Return); });
        QTRY_VERIFY(window->activeCanvas());
        QVERIFY(entryFor("Flip Image Horizontally").unavailable.isEmpty());
    }
    void shortcutsDoNotConflict() {
        QMultiMap<QString, QString> owners;
        for (auto action : window->findChildren<QAction *>()) {
            if (action->objectName().isEmpty() || action->shortcutContext() == Qt::WidgetShortcut ||
                action->shortcutContext() == Qt::WidgetWithChildrenShortcut)
                continue;
            for (const auto &key : action->shortcuts())
                if (!owners.values(key.toString()).contains(action->objectName()))
                    owners.insert(key.toString(), action->objectName());
        }
        QStringList conflicts;
        for (const auto &key : owners.uniqueKeys())
            if (owners.count(key) > 1)
                conflicts << key + ": " + owners.values(key).join(", ");
        QVERIFY2(conflicts.isEmpty(), qPrintable(conflicts.join("; ")));
        QCOMPARE(owners.values("Ctrl+K"), QStringList{"commandPaletteCommand"});
        QCOMPARE(owners.values("Ctrl+Shift+P"), QStringList{"commandPaletteCommand"});
    }
    void staysResponsiveWithLargeAssetCollections() {
        // The live window index (3,001 assets) is built when Search opens.
        QList<double> builds;
        for (int i = 0; i < 9; ++i) {
            QElapsedTimer timer;
            timer.start();
            const auto index = window->searchIndex();
            builds << timer.nsecsElapsed() / 1e6;
            QVERIFY(index.assets.size() >= 3001);
        }
        // A synthetic 50,000-asset project, queried one keystroke at a time.
        auto index = window->searchIndex();
        index.assets.clear();
        for (int i = 0; i < 50000; ++i)
            index.assets << QString("assets/minecraft/textures/%1/item_%2_%3.png")
                                .arg(i % 7 ? "block" : "item").arg(i).arg(i % 13 ? "plain" : "glowing");
        index.finish();
        QCOMPARE(index.query("item", -1, SearchIndex::Scope::Textures).size(), 50000);
        QList<double> keystrokes;
        for (const auto &query : {"g", "gl", "glo", "glow", "glowi", "glowing", "glowing 4", "glowing 42"}) {
            QElapsedTimer timer;
            timer.start();
            const auto results = index.query(query);
            keystrokes << timer.nsecsElapsed() / 1e6;
            QVERIFY(!results.isEmpty());
        }
        std::sort(builds.begin(), builds.end());
        std::sort(keystrokes.begin(), keystrokes.end());
        const auto buildMedian = builds[builds.size() / 2], keyMedian = keystrokes[keystrokes.size() / 2];
        qInfo("search index build median %.2f ms (max %.2f); 50k-asset keystroke median %.2f ms (max %.2f)",
              buildMedian, builds.last(), keyMedian, keystrokes.last());
        // One frame at 60 Hz is 16.7 ms. Bounds leave room for a loaded test machine.
        QVERIFY2(buildMedian < 50, qPrintable(QString::number(buildMedian)));
        QVERIFY2(keyMedian < 33, qPrintable(QString::number(keyMedian)));
        if (!evidence.isEmpty()) {
            QFile file(QString("%1/search-performance-%2.json").arg(evidence, scaleLabel()));
            QVERIFY(file.open(QIODevice::WriteOnly));
            QJsonArray b, k;
            for (auto v : builds) b.append(v);
            for (auto v : keystrokes) k.append(v);
            file.write(QJsonDocument(QJsonObject{{"windowAssets", 3001}, {"indexBuildMs", b},
                                                 {"syntheticAssets", 50000}, {"keystrokeMs", k}}).toJson());
        }
    }
    void screenshots() {
        if (evidence.isEmpty())
            QSKIP("Set NOVA_PHASE4G_EVIDENCE to capture screenshots.");
        for (const auto &[query, name] : {std::pair{"minecraft", "minecraft"}, std::pair{"opacity", "opacity"},
                                          std::pair{"mcp", "mcp"}}) {
            search(query, [&, name = QString(name)](QDialog *dialog, QLineEdit *, QListWidget *) {
                QTest::qWait(50);
                QVERIFY(dialog->grab().save(QString("%1/search-%2-%3.png").arg(evidence, name, scaleLabel())));
            });
        }
    }
};

QTEST_MAIN(Phase4gSearchTest)
#include "phase4g_search_test.moc"
