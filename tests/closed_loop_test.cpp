// SPDX-License-Identifier: GPL-3.0-or-later
// Live Sync & Compare: pixel drift metrics, saved paths to items, and the closed-loop state machine
// (save -> sync -> reload -> ReloadFinished in the game log -> icon capture -> drift) against the real
// companion channel and log monitor with the game simulated, plus coalescing, cancel, timeout and the
// fallbacks for a game without Remove Reloading Screen or an older companion.
#include "closed_loop.h"
#include "closed_loop_panel.h"
#include "companion.h"
#include "fabric_testing.h"
#include "settings.h"
#include <QCheckBox>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QPushButton>
#include <QSignalSpy>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QtTest>

using namespace nova;
using namespace nova::testing;

namespace {
void write(const QString &path, const QByteArray &bytes, bool append = false) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    QVERIFY(file.open(append ? QIODevice::Append : QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(bytes);
}
QImage solid(QColor color, int side = 16) {
    QImage image(side, side, QImage::Format_ARGB32);
    image.fill(color);
    return image;
}
const QColor Slot("#8b8b8b");
const QString Entry = "file/Nova Test - Loop";
} // namespace

class ClosedLoopTest : public QObject {
    Q_OBJECT
    QTemporaryDir temp;

    // The simulated game: answers the companion's pending request the way the mod does.
    struct Game {
        QString directory, launch = newLaunchId();
        QString folder() const { return directory + "/nova-companion"; }
        bool waiting() const { return !QDir(folder()).entryList({"request-*.json"}).isEmpty(); }
        QString request(QString *type = nullptr) const {
            const auto requests = QDir(folder()).entryList({"request-*.json"});
            if (requests.isEmpty())
                return {};
            QFile file(folder() + '/' + requests.first());
            if (!file.open(QIODevice::ReadOnly))
                return {};
            const auto object = QJsonDocument::fromJson(file.readAll()).object();
            file.close();
            QFile::remove(folder() + '/' + requests.first()); // taken
            if (type)
                *type = object.value("type").toString();
            return object.value("id").toString();
        }
        void respond(const QString &id, QJsonObject response) const {
            response.insert("launch", launch);
            response.insert("id", id);
            write(folder() + "/response-" + id + ".json", QJsonDocument(response).toJson());
        }
        void log(const QByteArray &lines) const { write(directory + "/logs/latest.log", lines, true); }
    };

  private slots:
    void driftMetricsMeasureExactAndDriftedPixels() {
        // Exact: Nova's drawing composited on the slot equals the game's icon.
        QImage nova(16, 16, QImage::Format_ARGB32);
        nova.fill(Qt::transparent);
        for (int y = 4; y < 12; ++y)
            for (int x = 4; x < 12; ++x)
                nova.setPixelColor(x, y, QColor(200, 40, 40));
        auto game = computeDrift(nova, solid(Slot), Slot).expected;
        auto exact = computeDrift(nova, game, Slot);
        QVERIFY(exact.comparable());
        QVERIFY(exact.matches());
        QCOMPARE(exact.changed, 0);
        QCOMPARE(exact.total, 256);
        QCOMPARE(exact.maxDelta, 0);
        QCOMPARE(exact.meanDelta, 0.0);
        QCOMPARE(exact.changedRatio(), 0.0);
        QVERIFY(qRed(exact.heatmap.pixel(0, 0)) == qGreen(exact.heatmap.pixel(0, 0))); // grey

        // Drift: three pixels differ by 100 in red, one by 2 (within tolerance).
        for (const auto &p : {QPoint(1, 1), QPoint(2, 2), QPoint(3, 3)})
            game.setPixelColor(p, QColor(Slot.red() + 100, Slot.green(), Slot.blue()));
        game.setPixelColor(5, 5, QColor(202, 40, 40));
        const auto drift = computeDrift(nova, game, Slot);
        QCOMPARE(drift.changed, 3);
        QCOMPARE(drift.maxDelta, 100);
        QCOMPARE(drift.meanDelta, (3 * 100 + 2) / 256.0);
        QCOMPARE(drift.changedRatio(), 3 / 256.0);
        QVERIFY(!drift.matches());
        QCOMPARE(drift.heatmap.pixel(1, 1), qRgb(220, 24, 24));
        QCOMPARE(qRed(drift.heatmap.pixel(5, 5)), qGreen(drift.heatmap.pixel(5, 5)));

        // Different sizes or a missing image are not comparable.
        QVERIFY(!computeDrift(nova, solid(Slot, 32), Slot).comparable());
        QVERIFY(!computeDrift({}, game, Slot).comparable());
        QVERIFY(computeDrift({}, game, Slot).expected.isNull());
    }

    void savedPathsMapToItems() {
        QCOMPARE(affectedItems({"assets/minecraft/textures/block/stone.png", "assets/minecraft/models/item/apple.json",
                                "assets/demo/items/wand.json", "assets/demo/textures/item/wand.png.mcmeta",
                                "pack.mcmeta", "assets/minecraft/textures/entity/pig.png",
                                "Pack/assets/minecraft/blockstates/stone.json"}),
                 (QStringList{"demo:wand", "minecraft:apple", "minecraft:stone"}));
        QStringList many;
        for (int i = 0; i < 40; ++i)
            many << QString("assets/minecraft/textures/item/i%1.png").arg(i, 2, 10, QChar('0'));
        QCOMPARE(affectedItems(many).size(), 16);
    }

    // The whole loop against the real companion channel and log monitor.
    void saveSyncReloadCaptureAndDrift() {
        Game game{temp.filePath("loop-game")};
        QVERIFY(QDir().mkpath(game.folder()));
        write(game.folder() + "/companion.json",
              QString(R"({"protocol":1,"launch":"%1"})").arg(game.launch).toUtf8());
        game.log("[1] [Render thread/INFO]: Setting user: Player\n"
                 "[2] [Render thread/INFO]: Reloading ResourceManager: vanilla, " + Entry.toUtf8() + "\n"
                 "[3] [Render thread/INFO] (rrls) Overlay is removed!\n");
        GameLogMonitor monitor;
        monitor.watch(game.directory, Entry);
        QCOMPARE(monitor.state().reloads, 1);
        CompanionLink link;
        link.attach(game.directory, game.launch);
        QVERIFY(link.available());

        int syncs = 0;
        QStringList rendered;
        ClosedLoop::Hooks hooks;
        hooks.sync = [&](QString *) { return ++syncs, true; };
        hooks.reload = [&](QString *error) { return link.requestReload(error); };
        hooks.capture = [&](const QStringList &items, QString *error) { return link.requestIcons(items, error, 0, false); };
        hooks.render = [&](const QString &item, int scale) {
            rendered << item;
            return solid(item == "minecraft:apple" ? QColor(10, 200, 10) : QColor(200, 40, 40), 16 * scale);
        };
        ClosedLoop loop(hooks);
        loop.setMonitor(&monitor);
        loop.setDebounce(0);
        loop.setTimeout(10000);
        connect(&link, &CompanionLink::reloadFinished, &loop, &ClosedLoop::reloadObserved);
        connect(&link, &CompanionLink::iconsFinished, &loop, &ClosedLoop::iconsCaptured);
        QSignalSpy finished(&loop, &ClosedLoop::finished);
        QList<ClosedLoop::Stage> stages;
        connect(&loop, &ClosedLoop::stageChanged, this, [&](ClosedLoop::Stage s) { stages << s; });

        loop.request({"assets/minecraft/textures/block/stone.png", "assets/minecraft/models/item/apple.json"});
        QCOMPARE(loop.stage(), ClosedLoop::Stage::Waiting);
        QTRY_COMPARE(loop.stage(), ClosedLoop::Stage::Reloading);
        QCOMPARE(syncs, 1);

        // The game takes the reload; the log reports Remove Reloading Screen's end before the companion answers.
        QString type, id;
        QTRY_VERIFY(game.waiting()); // QTRY evaluates twice: wait, then take the request
        id = game.request(&type);
        QCOMPARE(type, QString("reload"));
        game.log("[4] [Render thread/INFO]: Reloading ResourceManager: vanilla, " + Entry.toUtf8() + "\n"
                 "[5] [Render thread/INFO] (rrls) Overlay is removed!\n");
        QCOMPARE(loop.stage(), ClosedLoop::Stage::Reloading); // the companion has not answered yet
        game.respond(id, {{"status", "finished"}, {"durationMs", 420}});
        QTRY_COMPARE(loop.stage(), ClosedLoop::Stage::Capturing);
        QCOMPARE(monitor.state().reloads, 2);

        // The game draws both items: stone matches Nova, apple drifts.
        QTRY_VERIFY(game.waiting()); // QTRY evaluates twice: wait, then take the request
        id = game.request(&type);
        QCOMPARE(type, QString("icons"));
        const auto icons = game.folder() + "/icons-" + id;
        QVERIFY(QDir().mkpath(icons));
        QVERIFY(solid(QColor(10, 120, 10), 32).save(icons + "/0.png")); // minecraft:apple
        QVERIFY(solid(QColor(200, 40, 40), 32).save(icons + "/1.png")); // minecraft:stone
        game.respond(id, {{"status", "finished"}, {"guiScale", 2}, {"background", "#8b8b8b"}, {"folder", "icons-" + id}});
        QTRY_COMPARE(finished.size(), 1);
        const auto report = finished.first().first().value<ClosedLoopReport>();
        QCOMPARE(report.outcome, ClosedLoopReport::Outcome::Drifted);
        QCOMPARE(report.confirmedBy, QString("game log"));
        QCOMPARE(report.items, (QStringList{"minecraft:apple", "minecraft:stone"}));
        QCOMPARE(report.guiScale, 2);
        QCOMPARE(report.results.size(), 2);
        QCOMPARE(report.results[0].drift.changed, 32 * 32);
        QCOMPARE(report.results[0].drift.maxDelta, 80);
        QVERIFY(report.results[1].drift.matches());
        QCOMPARE(rendered, (QStringList{"minecraft:apple", "minecraft:stone"}));
        QCOMPARE(stages, (QList<ClosedLoop::Stage>{ClosedLoop::Stage::Waiting, ClosedLoop::Stage::Syncing,
                                                   ClosedLoop::Stage::Reloading, ClosedLoop::Stage::Capturing,
                                                   ClosedLoop::Stage::Idle}));

        // The side-by-side panel shows Nova | Minecraft | heatmap and the drift badge.
        ClosedLoopPanel panel(&loop);
        panel.showReport(report);
        QCOMPARE(panel.badgeText(), QString("Drift"));
        auto table = panel.findChild<QTableWidget *>("closedLoopResults");
        QCOMPARE(table->rowCount(), 2);
        QVERIFY(table->item(0, 4)->text().startsWith("Drift · 100.0% of pixels changed · max Δ 80"));
        QCOMPARE(table->item(1, 4)->text(), QString("Pass"));
        QVERIFY(!qobject_cast<QLabel *>(table->cellWidget(0, 3))->pixmap().isNull());
        QVERIFY(panel.findChild<QLabel *>("closedLoopStatus")->text().contains("reload confirmed by the game log"));
        QVERIFY(!panel.findChild<QPushButton *>("closedLoopCancel")->isEnabled());

        // Without Remove Reloading Screen's line the companion's answer counts after a short grace,
        // and an older companion that cannot capture icons still yields a verified reload.
        loop.setTimeout(1500);
        loop.request({"assets/minecraft/textures/block/stone.png"});
        QTRY_VERIFY(game.waiting()); // QTRY evaluates twice: wait, then take the request
        id = game.request(&type);
        game.respond(id, {{"status", "finished"}, {"durationMs", 300}});
        QTRY_COMPARE_WITH_TIMEOUT(loop.stage(), ClosedLoop::Stage::Capturing, 4000);
        QTRY_VERIFY(game.waiting()); // QTRY evaluates twice: wait, then take the request
        id = game.request(&type);
        QCOMPARE(type, QString("icons"));
        game.respond(id, {{"status", "failed"}, {"error", "Unknown request type: icons"}});
        QTRY_COMPARE(finished.size(), 2);
        const auto fallback = finished.last().first().value<ClosedLoopReport>();
        QCOMPARE(fallback.outcome, ClosedLoopReport::Outcome::ReloadOnly);
        QCOMPARE(fallback.confirmedBy, QString("companion"));
        QVERIFY(fallback.message.contains("Unknown request type"));
        panel.showReport(fallback);
        QCOMPARE(panel.badgeText(), QString("Reloaded"));
    }

    // Rapid saves coalesce into one run; a save during a run supersedes it; cancel and timeouts end cleanly.
    void coalescesSupersedesCancelsAndTimesOut() {
        int syncs = 0, reloads = 0, captures = 0;
        bool syncOk = true, captureOk = true;
        QStringList captured;
        ClosedLoop::Hooks hooks;
        hooks.sync = [&](QString *error) {
            ++syncs;
            if (!syncOk && error)
                *error = "Save or update assets/minecraft/models/item/apple.json";
            return syncOk;
        };
        hooks.reload = [&](QString *) { return ++reloads, true; };
        hooks.capture = [&](const QStringList &items, QString *error) {
            ++captures;
            captured = items;
            if (!captureOk && error)
                *error = "Minecraft is busy with Nova's last request";
            return captureOk;
        };
        hooks.render = [](const QString &, int) { return solid(Qt::red); };
        ClosedLoop loop(hooks);
        loop.setDebounce(60);
        loop.setTimeout(5000);
        QSignalSpy finished(&loop, &ClosedLoop::finished);
        const auto outcome = [&](int i) { return finished.at(i).first().value<ClosedLoopReport>().outcome; };

        loop.request({"assets/minecraft/textures/block/stone.png"});
        QTest::qWait(20);
        loop.request({"assets/minecraft/textures/block/stone.png"});
        QTest::qWait(20);
        loop.request({"assets/minecraft/textures/item/apple.png"});
        QTRY_COMPARE(loop.stage(), ClosedLoop::Stage::Reloading);
        QCOMPARE(syncs, 1);
        QCOMPARE(loop.lastReport().items, (QStringList{"minecraft:apple", "minecraft:stone"}));

        // Saves during the reload: the run stops at its next step and one follow-up run merges them.
        loop.request({"assets/minecraft/textures/block/dirt.png"});
        loop.request({"assets/minecraft/textures/block/sand.png"});
        QCOMPARE(syncs, 1);
        loop.reloadObserved(true, 100, {});
        QCOMPARE(finished.size(), 1);
        QCOMPARE(outcome(0), ClosedLoopReport::Outcome::Superseded);
        QCOMPARE(captures, 0);
        QTRY_COMPARE(loop.stage(), ClosedLoop::Stage::Reloading);
        QCOMPARE(syncs, 2);
        QCOMPARE(loop.lastReport().items, (QStringList{"minecraft:dirt", "minecraft:sand"}));
        QCOMPARE(loop.lastReport().run, 2);

        // Late answers after a cancel are ignored.
        loop.cancel();
        QCOMPARE(loop.stage(), ClosedLoop::Stage::Idle);
        QCOMPARE(outcome(1), ClosedLoopReport::Outcome::Canceled);
        loop.reloadObserved(true, 100, {});
        loop.iconsCaptured(true, {}, {});
        QCOMPARE(finished.size(), 2);
        QCOMPARE(captures, 0);
        loop.request({"assets/minecraft/textures/block/stone.png"});
        loop.cancel(); // while waiting: nothing ran, nothing to report
        QTest::qWait(120);
        QCOMPARE(syncs, 2);
        QCOMPARE(finished.size(), 2);

        // A reload Minecraft never finishes times out.
        loop.setDebounce(0);
        loop.setTimeout(150);
        loop.request({"assets/minecraft/textures/block/stone.png"});
        QTRY_COMPARE(finished.size(), 3);
        QCOMPARE(outcome(2), ClosedLoopReport::Outcome::TimedOut);
        QCOMPARE(loop.stage(), ClosedLoop::Stage::Idle);

        // So does a capture that never answers.
        loop.request({"assets/minecraft/textures/block/stone.png"});
        QTRY_COMPARE(loop.stage(), ClosedLoop::Stage::Reloading);
        loop.reloadObserved(true, 10, {}); // no monitor: the companion's word confirms at once
        QCOMPARE(loop.stage(), ClosedLoop::Stage::Capturing);
        QCOMPARE(captured, QStringList{"minecraft:stone"});
        QTRY_COMPARE(finished.size(), 4);
        QCOMPARE(outcome(3), ClosedLoopReport::Outcome::TimedOut);
        QVERIFY(loop.lastReport().message.contains("capture"));

        // A failed reload, a failed sync, a refused capture and files that map to no item.
        loop.setTimeout(5000);
        loop.request({"assets/minecraft/textures/block/stone.png"});
        QTRY_COMPARE(loop.stage(), ClosedLoop::Stage::Reloading);
        loop.reloadObserved(false, 0, "Minecraft could not reload resources");
        QCOMPARE(outcome(4), ClosedLoopReport::Outcome::Failed);
        syncOk = false;
        loop.request({"assets/minecraft/textures/block/stone.png"});
        QTRY_COMPARE(finished.size(), 6);
        QCOMPARE(outcome(5), ClosedLoopReport::Outcome::Failed);
        QVERIFY(loop.lastReport().message.contains("Save or update"));
        syncOk = true;
        captureOk = false;
        loop.request({"assets/minecraft/textures/block/stone.png"});
        QTRY_COMPARE(loop.stage(), ClosedLoop::Stage::Reloading);
        loop.reloadObserved(true, 10, {});
        QCOMPARE(outcome(6), ClosedLoopReport::Outcome::ReloadOnly);
        QVERIFY(loop.lastReport().message.contains("busy"));
        loop.request({"pack.mcmeta"});
        QTRY_COMPARE(loop.stage(), ClosedLoop::Stage::Reloading);
        loop.reloadObserved(true, 10, {});
        QCOMPARE(outcome(7), ClosedLoopReport::Outcome::ReloadOnly);
        QVERIFY(loop.lastReport().items.isEmpty());

        // Pinned items are compared on every run, even when no saved file maps to one.
        captureOk = true;
        loop.setPinnedItems({"minecraft:diamond_sword"});
        loop.request({"pack.mcmeta"});
        QTRY_COMPARE(loop.stage(), ClosedLoop::Stage::Reloading);
        loop.reloadObserved(true, 10, {});
        QCOMPARE(captured, QStringList{"minecraft:diamond_sword"});
        loop.cancel();
        QCOMPARE(outcome(8), ClosedLoopReport::Outcome::Canceled);
        QCOMPARE(reloads, 8);
    }

    void preferencePersistsAndIsOffByDefault() {
        Settings settings(temp.filePath("closed-loop.ini"));
        auto preferences = settings.load();
        QVERIFY(!preferences.fabricClosedLoop);
        preferences.fabricClosedLoop = true;
        QVERIFY(settings.save(preferences));
        QVERIFY(settings.load().fabricClosedLoop);
    }

    // The toggle sits beside Live Sync in the test dialog; without a running game a save starts nothing.
    void dialogToggleIsOffByDefaultAndNeedsTheRunningGame() {
        Preferences preferences;
        preferences.fabricLocation = temp.filePath("dialog-runtime");
        const auto pack = temp.filePath("Dialog Pack");
        write(pack + "/pack.mcmeta", R"({"pack":{"description":"t","pack_format":75}})");
        write(pack + "/assets/minecraft/textures/block/stone.png", "PNG");
        FabricTestDialog::Context context;
        context.projectRoot = [pack] { return pack; };
        context.packName = [] { return QString("Dialog Pack"); };
        context.unsavedDocuments = [] { return QStringList(); };
        context.preferences = &preferences;
        context.runtime.base = preferences.fabricLocation;
        context.runtime.environment = Environment{temp.filePath("local"), temp.filePath("roaming"),
                                                  temp.filePath("pf-empty"), temp.filePath("pf86-empty")};
        context.interactive = false;
        FabricTestDialog dialog(context);
        auto toggle = dialog.findChild<QCheckBox *>("fabricClosedLoop");
        QVERIFY(toggle);
        QVERIFY(!toggle->isChecked());
        QVERIFY(dialog.findChild<QCheckBox *>("fabricLiveReload"));
        toggle->setChecked(true);
        QVERIFY(preferences.fabricClosedLoop);
        dialog.packFilesChanged({"assets/minecraft/textures/block/stone.png"});
        QTest::qWait(50);
        QCOMPARE(dialog.closedLoop()->stage(), ClosedLoop::Stage::Idle); // no game, no companion
        QVERIFY(!dialog.closedLoopPanel());
        auto panel = dialog.closedLoopPanel(true);
        QVERIFY(panel && !panel->isVisible());
        toggle->setChecked(false);
        QVERIFY(!preferences.fabricClosedLoop);
    }
};

QTEST_MAIN(ClosedLoopTest)
#include "closed_loop_test.moc"
