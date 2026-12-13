// SPDX-License-Identifier: GPL-3.0-or-later
// The dialogs behind the pack tools: the Problems panel's Fix, Fix All Safe and Undo last fix, the
// Migrate Pack Version dialog (dry-run plan, migrate, roll back) and the Palette Harmonizer (hero
// swatches, strength, dry run, apply with backups). Synthetic packs only.
#include "harmonizer_dialog.h"
#include "migrate_dialog.h"
#include "resourcetools.h"
#include "theme.h"
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMenu>
#include <QPushButton>
#include <QSignalSpy>
#include <QSlider>
#include <QTemporaryDir>
#include <QTimer>
#include <QTreeWidget>
#include <QtTest>

using namespace nova;

namespace {
void write(const QString &file, const QByteArray &data) {
    QVERIFY(QDir().mkpath(QFileInfo(file).path()));
    QFile output(file);
    QVERIFY(output.open(QIODevice::WriteOnly));
    QCOMPARE(output.write(data), data.size());
}
QByteArray read(const QString &file) {
    QFile input(file);
    return input.open(QIODevice::ReadOnly) ? input.readAll() : QByteArray("<missing>");
}
QJsonObject json(const QString &file) { return QJsonDocument::fromJson(read(file)).object(); }
QByteArray model() {
    return QByteArray(R"({"parent":"block\\cube","textures":{"all":"nova:block/plain"},"elements":[{"from":[0,0,0],"to":[16,16,16],"faces":{"north":{"uv":[-2,0,16,20],"texture":"@all"}}}]})")
        .replace('@', '#'); // moc cannot read a # inside a raw string
}
} // namespace

class PackToolsGuiTest : public QObject {
    Q_OBJECT
    QTemporaryDir dir;
    QString root;
    ResourceContext packContext() const {
        ResourceContext context;
        context.root = root;
        context.index = Index::scan(root);
        context.library = std::make_shared<mc::Library>("1.21.11");
        context.library->update(root, context.index);
        return context;
    }
    // Answers the next message box (the confirmations of the tools) with `button`.
    void answerNextBox(QMessageBox::StandardButton button = QMessageBox::Yes) {
        auto timer = new QTimer(this);
        timer->setInterval(10);
        connect(timer, &QTimer::timeout, this, [timer, button] {
            if (auto box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()); box && box->button(button)) {
                timer->stop();
                timer->deleteLater();
                box->button(button)->click();
            }
        });
        timer->start();
    }
    static bool itemWith(QTreeWidget *tree, int column, const QString &text) {
        for (int i = 0; i < tree->topLevelItemCount(); ++i)
            if (tree->topLevelItem(i)->text(column).contains(text))
                return true;
        return false;
    }

  private slots:
    void initTestCase() { QVERIFY(dir.isValid()); }
    void init() {
        root = dir.path() + '/' + QTest::currentTestFunction();
        QImage plain(16, 16, QImage::Format_RGBA8888);
        plain.fill(Qt::gray);
        QVERIFY(QDir().mkpath(root + "/assets/nova/textures/block"));
        QVERIFY(plain.save(root + "/assets/nova/textures/block/plain.png"));
        write(root + "/pack.mcmeta", R"({"pack":{"description":"Tools","pack_format":75,"min_format":[75,0],"max_format":[75,0]}})");
    }

    void filtersLiveWarningsAndClearsHiddenSelection() {
        ResourceTools tools;
        tools.show();
        auto list = tools.findChild<QTreeWidget *>("problemsList");
        auto filter = tools.findChild<QLineEdit *>("problemFilter");
        auto type = tools.findChild<QComboBox *>("problemType");
        auto count = tools.findChild<QLabel *>("problemCount");
        auto open = tools.findChild<QPushButton *>("openProblemAsset");
        QVERIFY(list && filter && type && count && open);
        QVERIFY(!list->isColumnHidden(3));
        tools.setMinecraftWarnings({{"ERROR: Cannot load model", {"a.json", "b.json"}},
                                    {"Missing texture", {"block/red.png"}}});
        filter->setText("B.json LOAD");
        QCOMPARE(count->text(), "1 of 2");
        QVERIFY(!list->topLevelItem(0)->isHidden());
        QVERIFY(list->topLevelItem(1)->isHidden());
        QTest::keyClick(filter, Qt::Key_Return);
        QCOMPARE(list->currentItem(), list->topLevelItem(0));
        QVERIFY(open->isEnabled());
        type->setCurrentText("Warnings");
        QCOMPARE(count->text(), "0 of 2");
        QVERIFY(!list->currentItem() && !open->isEnabled());
        QVERIFY(tools.findChild<QLabel *>("problemDetail")->isHidden());
        auto clear = tools.findChild<QPushButton *>("clearProblemFilters");
        QVERIFY(clear && !clear->isHidden());
        clear->click();
        QVERIFY(filter->text().isEmpty() && type->currentIndex() == 0);
        QVERIFY(clear->isHidden() && count->isHidden());
        type->setCurrentText("Warnings");
        QCOMPARE(count->text(), "1 of 2");
        tools.setMinecraftWarnings({{"ERROR: Bad model", {"c.json"}}});
        QCOMPARE(count->text(), "0 of 1");
        type->setCurrentText("Minecraft");
        QCOMPARE(count->text(), "1 of 1");
        tools.setMinecraftWarnings({});
        QCOMPARE(count->text(), "0 of 0");
    }
    void filteredSafeFixesOnlyTouchMatchingFiles() {
        const QString first = root + "/assets/nova/models/block/first.json";
        const QString second = root + "/assets/nova/models/block/second.json";
        write(first, model());
        write(second, model());
        const auto evidence = qEnvironmentVariable("NOVA_PACK_TOOLS_EVIDENCE");
        if (!evidence.isEmpty())
            ui::apply(ui::tokens(true, "violet"));
        ResourceTools tools;
        tools.context = [this] { return packContext(); };
        tools.resize(1100, 340);
        tools.show();
        auto list = tools.findChild<QTreeWidget *>("problemsList");
        auto filter = tools.findChild<QLineEdit *>("problemFilter");
        auto type = tools.findChild<QComboBox *>("problemType");
        auto fix = tools.findChild<QPushButton *>("fixAllSafe");
        auto undo = tools.findChild<QPushButton *>("undoLastFix");
        auto run = tools.findChild<QPushButton *>("runValidation");
        type->setCurrentText("Safe fixes");
        filter->setText("FIRST.json uv");
        tools.validate();
        QTRY_VERIFY(run->isEnabled());
        QVERIFY(fix->isEnabled());
        auto exportButton = tools.findChild<QPushButton *>("exportValidationReport");
        QVERIFY(exportButton && exportButton->isEnabled());
        QCOMPARE(exportButton->menu()->actions().size(), 2);
        QVERIFY(tools.findChild<QLabel *>("validationStatus")->text().contains("files checked"));
        if (!evidence.isEmpty()) {
            QApplication::processEvents();
            QVERIFY(tools.grab().save(evidence + "/problems.png"));
            filter->setText("nonexistent");
            tools.resize(780, 270);
            ui::apply(ui::tokens(false, "blue"));
            QApplication::processEvents();
            QVERIFY(tools.grab().save(evidence + "/problems-empty.png"));
            filter->setText("FIRST.json uv");
        }
        // Revalidation while the confirmation is open invalidates its row numbers.
        QTimer::singleShot(0, &tools, [&] { tools.validate(); });
        answerNextBox();
        fix->click();
        QTRY_VERIFY(run->isEnabled());
        QCOMPARE(read(first), model());
        QCOMPARE(read(second), model());
        QVERIFY(fix->isEnabled());
        answerNextBox();
        fix->click();
        QVERIFY(undo->isEnabled());
        QVERIFY(read(first) != model());
        QCOMPARE(json(first)["parent"].toString(), QString("block\\cube"));
        QCOMPARE(read(second), model());
        tools.projectChanged();
        QVERIFY(!fix->isEnabled() && !undo->isEnabled());
        QVERIFY(!exportButton->isEnabled());
        QCOMPARE(list->topLevelItemCount(), 0);
        QVERIFY(filter->text().isEmpty());
        QCOMPARE(type->currentIndex(), 0);
        tools.validate();
        tools.projectChanged();
        QTRY_VERIFY(run->isEnabled());
        QCOMPARE(list->topLevelItemCount(), 0);
        QVERIFY(!undo->isEnabled());
        QVERIFY(tools.findChild<QLabel *>("problemsEmpty")->text().contains("F8"));
    }
    void problemsPanelFixesAndUndoes() {
        write(root + "/assets/nova/models/block/cube.json", model());
        const auto original = read(root + "/assets/nova/models/block/cube.json");
        ResourceTools tools;
        QStringList changed;
        tools.changed = [&](const QStringList &files) { changed += files; };
        tools.context = [this] { return packContext(); };
        tools.show();
        auto run = tools.findChild<QPushButton *>("runValidation");
        auto fixOne = tools.findChild<QPushButton *>("fixProblem");
        auto fixAll = tools.findChild<QPushButton *>("fixAllSafe");
        auto undo = tools.findChild<QPushButton *>("undoLastFix");
        auto list = tools.findChild<QTreeWidget *>("problemsList");
        QVERIFY(run && fixOne && fixAll && undo && list);
        QVERIFY(!fixAll->isEnabled() && !undo->isEnabled());
        tools.validate();
        QTRY_VERIFY(run->isEnabled());
        QTRY_VERIFY(list->topLevelItemCount() > 0);
        QVERIFY(fixAll->isEnabled()); // two safe fixes: the UVs and the backslash reference
        QVERIFY(!fixOne->isEnabled()); // nothing is selected yet
        // One finding at a time.
        QTreeWidgetItem *uv = nullptr;
        for (int i = 0; i < list->topLevelItemCount(); ++i)
            if (list->topLevelItem(i)->text(3).contains("UV value"))
                uv = list->topLevelItem(i);
        QVERIFY(uv);
        list->setCurrentItem(uv);
        QVERIFY(fixOne->isEnabled());
        fixOne->click();
        QTRY_VERIFY(undo->isEnabled());
        QCOMPARE(json(root + "/assets/nova/models/block/cube.json")["elements"].toArray()[0].toObject()["faces"].toObject()
                     ["north"].toObject()["uv"].toArray(), (QJsonArray{0, 0, 16, 16}));
        QVERIFY(changed.contains("assets/nova/models/block/cube.json"));
        // The panel validates again by itself and offers what is left.
        QTRY_VERIFY_WITH_TIMEOUT(run->isEnabled() && !itemWith(list, 3, "UV value") && fixAll->isEnabled(), 10000);
        answerNextBox(QMessageBox::Yes);
        fixAll->click();
        QTRY_VERIFY_WITH_TIMEOUT(json(root + "/assets/nova/models/block/cube.json")["parent"].toString() == "block/cube", 10000);
        QTRY_VERIFY_WITH_TIMEOUT(run->isEnabled() && !fixAll->isEnabled(), 10000);
        // Undo restores the newest batch only; the older one needs its own undo.
        answerNextBox(QMessageBox::Yes);
        undo->click();
        QTRY_COMPARE(json(root + "/assets/nova/models/block/cube.json")["parent"].toString(), QString("block\\cube"));
        QTRY_VERIFY(undo->isEnabled());
        answerNextBox(QMessageBox::Yes);
        undo->click();
        QTRY_COMPARE(read(root + "/assets/nova/models/block/cube.json"), original);
        QTRY_VERIFY(!undo->isEnabled());
    }

    void migrateDialogPlansMigratesAndRollsBack() {
        write(root + "/assets/minecraft/models/block/thing.json", R"({"elements":[{"shade":false,"from":[0,0,0],"to":[1,1,1]}]})");
        const auto before = read(root + "/pack.mcmeta");
        QStringList changed;
        QString switched;
        MigrateDialog::Context context;
        context.root = root;
        context.blocked = [] { return QStringList(); };
        context.currentTarget = [] { return QString("1.21.11"); };
        context.setTarget = [&](const QString &version) { switched = version; };
        context.changed = [&](const QStringList &files) { changed += files; };
        MigrateDialog dialog(context);
        dialog.show();
        auto target = dialog.findChild<QComboBox *>("migrateTarget");
        auto preview = dialog.findChild<QPushButton *>("migratePreview");
        auto run = dialog.findChild<QPushButton *>("migrateRun");
        auto rollback = dialog.findChild<QPushButton *>("migrateRollback");
        auto plan = dialog.findChild<QTreeWidget *>("migratePlan");
        QVERIFY(target && preview && run && rollback && plan);
        QVERIFY(!run->isEnabled() && !rollback->isEnabled()); // nothing planned, nothing to undo
        QVERIFY(dialog.findChild<QLabel *>("migrateDetected")->text().contains("1.21.11"));
        target->setCurrentIndex(target->findData("26.3"));
        QSignalSpy planned(&dialog, &MigrateDialog::planReady);
        preview->click();
        QTRY_COMPARE(planned.count(), 1);
        // pack.mcmeta bumps and the model's removed shade field is replaced; the dry run changed nothing.
        QVERIFY(itemWith(plan, 1, "pack.mcmeta"));
        QVERIFY(itemWith(plan, 1, "thing.json"));
        QCOMPARE(dialog.plan().automaticActions(), 2);
        QCOMPARE(read(root + "/pack.mcmeta"), before);
        QVERIFY(run->isEnabled());
        QSignalSpy applied(&dialog, &MigrateDialog::applied);
        answerNextBox(QMessageBox::Yes);
        run->click();
        QTRY_COMPARE(applied.count(), 1);
        QCOMPARE(json(root + "/pack.mcmeta")["pack"].toObject()["pack_format"].toInt(), 97);
        QCOMPARE(json(root + "/assets/minecraft/models/block/thing.json")["elements"].toArray()[0].toObject()["shade_direction_override"].toString(),
                 QString("up"));
        QCOMPARE(switched, QString("26.3"));
        QVERIFY(changed.contains("pack.mcmeta"));
        QTRY_VERIFY(rollback->isEnabled());
        answerNextBox(QMessageBox::Yes);
        rollback->click();
        QTRY_COMPARE(read(root + "/pack.mcmeta"), before);
        QVERIFY(json(root + "/assets/minecraft/models/block/thing.json")["elements"].toArray()[0].toObject().contains("shade"));
        QTRY_VERIFY(!rollback->isEnabled());
    }
    void migrateDialogRefusesUnsavedFilesAndShowsReviewItems() {
        write(root + "/assets/minecraft/models/block/thing.json", R"({"elements":[{"shade":true}],"overrides":[{"predicate":{},"model":"x"}]})");
        MigrateDialog::Context context;
        context.root = root;
        context.blocked = [] { return QStringList{"assets/minecraft/models/block/thing.json"}; };
        MigrateDialog dialog(context);
        dialog.show();
        auto target = dialog.findChild<QComboBox *>("migrateTarget");
        target->setCurrentIndex(target->findData("26.3"));
        QSignalSpy planned(&dialog, &MigrateDialog::planReady);
        dialog.preview();
        QTRY_COMPARE(planned.count(), 1);
        auto plan = dialog.findChild<QTreeWidget *>("migratePlan");
        QVERIFY(itemWith(plan, 0, "Review by hand"));
        QVERIFY(itemWith(plan, 3, "unsaved edits"));
        QCOMPARE(dialog.plan().automaticActions(), 1); // pack.mcmeta only
    }

    void harmonizerExtractsPreviewsAndAppliesWithBackups() {
        const auto folder = root + "/assets/nova/textures/block/";
        auto paint = [&](const QString &name, QRgb a, QRgb b) {
            QImage image(16, 16, QImage::Format_RGBA8888);
            for (int y = 0; y < 16; ++y)
                for (int x = 0; x < 16; ++x)
                    image.setPixelColor(x, y, QColor::fromRgb(x < 8 ? a : b));
            image.setPixelColor(0, 0, QColor(1, 2, 3, 0)); // a transparent pixel
            QVERIFY(image.save(folder + name));
        };
        paint("hero.png", qRgb(30, 90, 140), qRgb(200, 180, 60));
        paint("grass.png", qRgb(90, 160, 60), qRgb(60, 120, 40));
        paint("dirt.png", qRgb(120, 80, 50), qRgb(90, 60, 40));
        const QStringList files{"assets/nova/textures/block/plain.png", "assets/nova/textures/block/hero.png",
                                "assets/nova/textures/block/grass.png", "assets/nova/textures/block/dirt.png"};
        const auto backups = dir.path() + "/harmonizer-backups-" + QTest::currentTestFunction();
        QStringList changed;
        HarmonizerDialog::Context context;
        context.root = root;
        context.files = files;
        context.selected = files[1];
        context.changed = [&](const QStringList &written) { changed += written; };
        const auto grassBefore = read(root + '/' + files[2]);
        HarmonizerDialog dialog(context);
        dialog.show();
        // The selected texture starts as the hero and its palette is shown at once.
        QCOMPARE(dialog.masterPalette().size(), size_t(2));
        auto directory = dialog.findChild<QLineEdit *>("harmonizerDirectory");
        directory->setText(backups);
        dialog.setTargets({files[2], files[3], files[1]}); // a hero is never a target
        auto strength = dialog.findChild<QSlider *>("harmonizerStrength");
        strength->setValue(100);
        dialog.findChild<QSlider *>("harmonizerLightness")->setValue(0);
        auto before = dialog.findChild<QLabel *>("harmonizerBefore");
        auto after = dialog.findChild<QLabel *>("harmonizerAfter");
        QVERIFY(before && after);
        auto apply = dialog.findChild<QPushButton *>("harmonizerApply");
        QVERIFY(!apply->isEnabled()); // a dry run comes first
        QVERIFY(dialog.dryRun());
        QCOMPARE(dialog.plan().ready, 2);
        QVERIFY(apply->isEnabled());
        QCOMPARE(read(root + '/' + files[2]), grassBefore); // the dry run wrote nothing
        QVERIFY(!QFileInfo::exists(backups));
        QSignalSpy finished(&dialog, &HarmonizerDialog::harmonized);
        dialog.apply(true);
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 20000);
        for (const auto &file : {files[2], files[3]}) {
            const QImage out(root + '/' + file);
            QCOMPARE(qAlpha(out.pixel(0, 0)), 0);                       // transparency is untouched
            const auto colors = dialog.masterPalette();
            QVERIFY(std::find(colors.begin(), colors.end(), (out.pixel(12, 8) | 0xFF000000u)) != colors.end());
            QVERIFY(QFileInfo::exists(backups + '/' + file));           // every original is backed up
        }
        QCOMPARE(changed.size(), 2);
        // The hero itself was not a target.
        QVERIFY(!QFileInfo::exists(backups + '/' + files[1]));
        QCOMPARE(QImage(backups + '/' + files[2]), QImage(QImage::fromData(grassBefore, "PNG")));
    }
    void harmonizerKeepsTexturesWithUnsavedEditsOut() {
        const QString hero = "assets/nova/textures/block/plain.png", edited = "assets/nova/textures/block/edited.png";
        QImage image(16, 16, QImage::Format_RGBA8888);
        image.fill(QColor(200, 40, 40));
        QVERIFY(image.save(root + '/' + edited));
        const auto before = read(root + '/' + edited);
        HarmonizerDialog::Context context;
        context.root = root;
        context.files = {hero, edited};
        // The texture is open with unsaved edits: overwriting it from its older file would lose them.
        context.openDocuments = [&] { return QStringList{QDir::cleanPath(root + '/' + edited)}; };
        HarmonizerDialog dialog(context);
        dialog.setHeroes({hero});
        dialog.extract();
        dialog.setTargets({edited});
        QVERIFY(!dialog.dryRun());
        QCOMPARE(dialog.plan().items.size(), size_t(0));
        QVERIFY(dialog.findChild<QLabel *>("harmonizerSummary")->text().contains("unsaved edits"));
        QCOMPARE(read(root + '/' + edited), before);
    }
};
QTEST_MAIN(PackToolsGuiTest)
#include "pack_tools_gui_test.moc"
