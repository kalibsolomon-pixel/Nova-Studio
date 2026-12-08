// SPDX-License-Identifier: GPL-3.0-or-later
// Journaled pack version migration: the dry-run plan (pack.mcmeta bump, shade rule, baseline-detected
// moves with their references, review flags), execution with a rollback journal, restoration after a
// failed step or a user rollback, and refusal when a file changed. Synthetic packs and baselines only.
#include "version_migrator.h"
#include <QCryptographicHash>
#include <QDirIterator>
#include <QImage>
#include <QJsonDocument>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

using namespace nova;
using namespace nova::migrate;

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
// Every file outside .nova with its content hash, to prove that nothing changed or that everything came back.
QMap<QString, QByteArray> fingerprint(const QString &root) {
    QMap<QString, QByteArray> hashes;
    QDirIterator files(root, QDir::Files | QDir::Hidden | QDir::NoSymLinks, QDirIterator::Subdirectories);
    while (files.hasNext()) {
        const auto file = files.next();
        const auto relative = QDir(root).relativeFilePath(file);
        if (!relative.startsWith(".nova/"))
            hashes.insert(relative, QCryptographicHash::hash(read(file), QCryptographicHash::Sha256));
    }
    return hashes;
}
const QString OldTexture = "assets/minecraft/textures/block/old_name.png";
const QString NewTexture = "assets/minecraft/textures/block/new_name.png";
const QString Model = "assets/minecraft/models/block/thing.json";
const QString Pack = R"({"pack":{"description":"Migration fixture","pack_format":75,"min_format":[75,0],"max_format":[75,0],"custom":1}})";
} // namespace

class VersionMigratorTest : public QObject {
    Q_OBJECT
    QTemporaryDir dir;
    QString root;
    static QByteArray hash(const QByteArray &bytes) {
        return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
    }
    // Baselines in which vanilla renamed block/old_name to block/new_name (same content).
    static Options moveOptions(const QString &from, const QString &to) {
        Options options;
        options.from = from;
        options.to = to;
        options.fromTree.version = from;
        options.toTree.version = to;
        options.fromTree.files = {{OldTexture, "aa11"}, {"assets/minecraft/textures/block/stone.png", "bb22"}};
        options.toTree.files = {{NewTexture, "aa11"}, {"assets/minecraft/textures/block/stone.png", "bb22"}};
        return options;
    }
    void movePack() {
        QImage image(16, 32, QImage::Format_RGBA8888);
        image.fill(Qt::green);
        QVERIFY(QDir().mkpath(root + "/assets/minecraft/textures/block"));
        QVERIFY(image.save(root + '/' + OldTexture));
        write(root + '/' + OldTexture + ".mcmeta", R"({"animation":{"frametime":2}})");
        write(root + '/' + Model, R"({"textures":{"all":"minecraft:block/old_name","particle":"block/old_name"},"elements":[]})");
    }
    static const Action *find(const Plan &plan, Action::Kind kind, const QString &file = {}, const QString &rule = {}) {
        for (const auto &action : plan.actions)
            if (action.kind == kind && (file.isEmpty() || action.file == file) && (rule.isEmpty() || action.rule == rule))
                return &action;
        return nullptr;
    }

  private slots:
    void initTestCase() { QVERIFY(dir.isValid()); }
    void init() {
        root = dir.path() + '/' + QTest::currentTestFunction();
        write(root + "/pack.mcmeta", Pack.toUtf8());
    }

    void dryRunListsTheMetadataBumpAndWritesNothing() {
        const auto before = fingerprint(root);
        Options options;
        options.to = "26.1";
        const auto plan = planMigration(root, options);
        QVERIFY2(plan.error.isEmpty(), qPrintable(plan.error));
        QCOMPARE(plan.from, QString("1.21.11")); // detected from the declared range
        QCOMPARE(plan.to, QString("26.1"));
        QCOMPARE(plan.actions.size(), 1);
        const auto &action = plan.actions[0];
        QCOMPARE(action.kind, Action::Kind::UpdateMetadata);
        QCOMPARE(action.file, QString("pack.mcmeta"));
        QCOMPARE(action.rule, QString("pack_format"));
        const auto pack = QJsonDocument::fromJson(action.result).object()["pack"].toObject();
        QCOMPARE(pack["pack_format"].toInt(), 84);
        QCOMPARE(pack["min_format"].toArray(), (QJsonArray{84, 0}));
        QCOMPARE(pack["max_format"].toArray(), (QJsonArray{84, 0}));
        QCOMPARE(pack["description"].toString(), QString("Migration fixture"));
        QCOMPARE(pack["custom"].toInt(), 1); // unknown fields survive
        QVERIFY(Project::validateMetadata(action.result).isEmpty());
        QCOMPARE(plan.automaticActions(), 1);
        QVERIFY(!plan.notes.isEmpty()); // no baselines: renamed paths cannot be detected
        QCOMPARE(fingerprint(root), before);
        QVERIFY(!QFileInfo::exists(root + "/.nova"));
        const auto summary = plan.json();
        QCOMPARE(summary["counts"].toObject()["update_metadata"].toInt(), 1);
        QCOMPARE(summary["planId"].toString(), plan.id());
        // The same plan twice names itself the same.
        QCOMPARE(planMigration(root, options).id(), plan.id());
    }
    void extendingTheRangeKeepsTheLowestFormat() {
        Options options;
        options.to = "26.1";
        options.extendRange = true;
        const auto plan = planMigration(root, options);
        const auto pack = QJsonDocument::fromJson(plan.actions[0].result).object()["pack"].toObject();
        QCOMPARE(pack["min_format"].toArray(), (QJsonArray{75, 0}));
        QCOMPARE(pack["max_format"].toArray(), (QJsonArray{84, 0}));
        QVERIFY(Project::validateMetadata(plan.actions[0].result).isEmpty());
    }
    void aPackThatAlreadyTargetsHasNothingToDo() {
        Options options;
        options.to = "1.21.11";
        const auto plan = planMigration(root, options);
        QVERIFY(plan.actions.isEmpty());
        QVERIFY(!plan.notes.isEmpty());
        QVERIFY(executeMigration(plan).complete); // an empty plan is a no-op, not a failure
    }
    void legacyTargetsDeclareOnlyPackFormat() {
        Options options;
        options.to = "1.21.4";
        const auto plan = planMigration(root, options);
        const auto pack = QJsonDocument::fromJson(plan.actions[0].result).object()["pack"].toObject();
        QCOMPARE(pack["pack_format"].toInt(), 46);
        QVERIFY(!pack.contains("min_format") && !pack.contains("max_format"));
    }
    void unknownTargetsAndBrokenMetadataAreRefused() {
        Options options;
        options.to = "9.9";
        QVERIFY(!planMigration(root, options).error.isEmpty());
        write(root + "/pack.mcmeta", "{ nope");
        options.to = "26.1";
        const auto plan = planMigration(root, options);
        QVERIFY(plan.error.contains("not valid JSON"));
        QVERIFY(!executeMigration(plan).complete);
    }
    void missingMetadataIsCreatedAndRolledBack() {
        QVERIFY(QFile::remove(root + "/pack.mcmeta"));
        write(root + "/assets/minecraft/models/block/a.json", "{}");
        Options options;
        options.to = "26.3";
        const auto plan = planMigration(root, options);
        QVERIFY(find(plan, Action::Kind::UpdateMetadata, "pack.mcmeta"));
        const auto report = executeMigration(plan);
        QVERIFY2(report.complete, qPrintable(report.error));
        QCOMPARE(json(root + "/pack.mcmeta")["pack"].toObject()["pack_format"].toInt(), 97);
        QString error;
        QVERIFY2(rollbackMigration(root, report.journal, &error), qPrintable(error));
        QVERIFY(!QFileInfo::exists(root + "/pack.mcmeta"));
    }

    void shadeRuleFollowsTheTargetProfile() {
        write(root + '/' + Model, R"({"elements":[{"shade":false,"from":[0,0,0],"to":[1,1,1]},{"shade":true},{"from":[0,0,0]}]})");
        Options options;
        options.to = "26.3";
        options.from = "26.1";
        const auto plan = planMigration(root, options);
        const auto *update = find(plan, Action::Kind::UpdateJson, Model, "shade_migration");
        QVERIFY(update);
        const auto elements = QJsonDocument::fromJson(update->result).object()["elements"].toArray();
        QCOMPARE(elements[0].toObject()["shade_direction_override"].toString(), QString("up"));
        QVERIFY(!elements[0].toObject().contains("shade"));
        QVERIFY(!elements[1].toObject().contains("shade"));
        QVERIFY(!elements[1].toObject().contains("shade_direction_override"));
        // No shade rule for a target that still has the field.
        options.to = "26.1";
        options.from = "1.21.11";
        QVERIFY(!find(planMigration(root, options), Action::Kind::UpdateJson, Model));
        // Going back reverses "up" and flags what the older format cannot say.
        write(root + '/' + Model, R"({"elements":[{"shade_direction_override":"up"},{"shade_direction_override":"north"}]})");
        options.from = "26.3";
        options.to = "26.1";
        const auto back = planMigration(root, options);
        const auto *reverted = find(back, Action::Kind::UpdateJson, Model);
        QVERIFY(reverted);
        QCOMPARE(QJsonDocument::fromJson(reverted->result).object()["elements"].toArray()[0].toObject()["shade"].toBool(true), false);
        const auto *flagged = find(back, Action::Kind::Review, Model, "shade_direction_override");
        QVERIFY(flagged);
        QVERIFY(!flagged->automatic());
    }
    void deprecatedOverridesAreFlaggedForReview() {
        write(root + '/' + Model, R"({"overrides":[{"predicate":{"custom_model_data":1},"model":"item/x"}]})");
        Options options;
        options.to = "26.1";
        const auto plan = planMigration(root, options);
        QVERIFY(find(plan, Action::Kind::Review, Model, "model_overrides"));
        QCOMPARE(plan.automaticActions(), 1); // only pack.mcmeta; the review is never applied
    }
    void overlayFormatsNeedReview() {
        write(root + "/pack.mcmeta", R"({"pack":{"description":"x","pack_format":75,"min_format":[75,0],"max_format":[75,0]},"overlays":{"entries":[{"formats":[34,46],"directory":"o"}]}})");
        Options options;
        options.to = "26.1";
        QVERIFY(find(planMigration(root, options), Action::Kind::Review, "pack.mcmeta", "overlay_formats"));
    }

    void baselineDiffPlansMovesSidecarsAndReferences() {
        movePack();
        const auto before = fingerprint(root);
        const auto plan = planMigration(root, moveOptions("1.21.11", "26.1"));
        QVERIFY2(plan.error.isEmpty(), qPrintable(plan.error));
        QVERIFY(plan.baselineUsed);
        const auto *texture = find(plan, Action::Kind::Move, OldTexture);
        QVERIFY(texture);
        QCOMPARE(texture->target, NewTexture);
        QCOMPARE(texture->rule, QString("path_moved"));
        const auto *sidecar = find(plan, Action::Kind::Move, OldTexture + ".mcmeta");
        QVERIFY(sidecar);
        QCOMPARE(sidecar->target, NewTexture + ".mcmeta");
        QCOMPARE(sidecar->rule, QString("path_moved_sidecar"));
        const auto *model = find(plan, Action::Kind::UpdateJson, Model, "reference_updated");
        QVERIFY(model);
        const auto textures = QJsonDocument::fromJson(model->result).object()["textures"].toObject();
        QCOMPARE(textures["all"].toString(), QString("minecraft:block/new_name"));
        QCOMPARE(textures["particle"].toString(), QString("block/new_name")); // written without a namespace
        QVERIFY(find(plan, Action::Kind::UpdateMetadata));
        // Updates come before moves, and a dry run reads only.
        qsizetype lastUpdate = -1, firstMove = plan.actions.size();
        for (qsizetype i = 0; i < plan.actions.size(); ++i) {
            if (plan.actions[i].kind == Action::Kind::Move)
                firstMove = std::min(firstMove, i);
            else if (plan.actions[i].automatic())
                lastUpdate = i;
        }
        QVERIFY(lastUpdate < firstMove);
        QCOMPARE(fingerprint(root), before);
    }
    void basenameFallbackPairsOnlyUnambiguousRenames() {
        movePack();
        auto options = moveOptions("1.21.11", "26.1");
        options.fromTree.files[OldTexture] = "";  // no content hash: fall back to the file name
        options.toTree.files[NewTexture] = "";
        QVERIFY(!find(planMigration(root, options), Action::Kind::Move)); // names differ: nothing to pair
        options.toTree.files.remove(NewTexture);
        options.toTree.files["assets/minecraft/textures/block/moved/old_name.png"] = "";
        const auto plan = planMigration(root, options);
        QVERIFY(find(plan, Action::Kind::Move, OldTexture));
        // A second candidate makes the pairing ambiguous, so it is left to the user.
        options.toTree.files["assets/minecraft/textures/block/other/old_name.png"] = "";
        const auto ambiguous = planMigration(root, options);
        QVERIFY(!find(ambiguous, Action::Kind::Move));
        QVERIFY(find(ambiguous, Action::Kind::Review, OldTexture, "path_removed"));
    }
    void aTakenDestinationBlocksTheMove() {
        movePack();
        write(root + '/' + NewTexture, "occupied");
        const auto plan = planMigration(root, moveOptions("1.21.11", "26.1"));
        QVERIFY(!find(plan, Action::Kind::Move, OldTexture));
        QVERIFY(find(plan, Action::Kind::Review, OldTexture, "move_blocked"));
    }
    void baselinesForTheWrongVersionsAreIgnored() {
        movePack();
        auto options = moveOptions("1.21.11", "26.1");
        options.toTree.version = "26.3"; // not the requested target
        const auto plan = planMigration(root, options);
        QVERIFY(!plan.baselineUsed);
        QVERIFY(!find(plan, Action::Kind::Move));
    }
    void unsavedFilesAreNeverChanged() {
        movePack();
        auto options = moveOptions("1.21.11", "26.1");
        options.blocked = {Model, OldTexture};
        const auto plan = planMigration(root, options);
        QVERIFY(!find(plan, Action::Kind::UpdateJson, Model));
        QVERIFY(find(plan, Action::Kind::Review, Model, "open_unsaved_document"));
        QVERIFY(find(plan, Action::Kind::Review, OldTexture, "open_unsaved_document"));
        QVERIFY(find(plan, Action::Kind::UpdateMetadata)); // unrelated files still migrate
    }

    void executionAppliesTheJournaledPlanAndRollbackRestoresEverything() {
        movePack();
        const auto before = fingerprint(root);
        const auto plan = planMigration(root, moveOptions("1.21.11", "26.1"));
        const auto report = executeMigration(plan);
        QVERIFY2(report.complete, qPrintable(report.error));
        QCOMPARE(report.applied, plan.automaticActions());
        QVERIFY(report.journal.startsWith(".nova/migrations/"));
        QVERIFY(!QFileInfo::exists(root + '/' + OldTexture));
        QVERIFY(!QFileInfo::exists(root + '/' + OldTexture + ".mcmeta"));
        QVERIFY(QFileInfo::exists(root + '/' + NewTexture));
        QCOMPARE(json(root + '/' + NewTexture + ".mcmeta")["animation"].toObject()["frametime"].toInt(), 2);
        QCOMPARE(json(root + '/' + Model)["textures"].toObject()["all"].toString(), QString("minecraft:block/new_name"));
        QCOMPARE(json(root + "/pack.mcmeta")["pack"].toObject()["pack_format"].toInt(), 84);
        QCOMPARE(json(root + "/pack.mcmeta")["pack"].toObject()["custom"].toInt(), 1);
        QVERIFY(QImage(root + '/' + NewTexture).size() == QSize(16, 32));
        QCOMPARE(latestMigrationJournal(root), report.journal);

        QString error;
        QStringList restored;
        QVERIFY2(rollbackMigration(root, report.journal, &error, &restored), qPrintable(error));
        QVERIFY(restored.contains(OldTexture));
        QCOMPARE(fingerprint(root), before); // byte for byte, including the moved files
        QVERIFY(latestMigrationJournal(root).isEmpty());
        QVERIFY(!rollbackMigration(root, report.journal, &error)); // already rolled back
    }
    void aFailedStepRestoresWhatAlreadyChanged() {
        movePack();
        const auto before = fingerprint(root);
        const auto plan = planMigration(root, moveOptions("1.21.11", "26.1"));
        ExecuteOptions options;
        QVector<Action::Kind> kinds; // the automatic actions, in the order they run
        for (const auto &action : plan.actions)
            if (action.automatic())
                kinds.append(action.kind);
        QVERIFY(kinds.contains(Action::Kind::Move));
        for (const QString stage : {"write", "remove"}) {
            for (int fail = 0; fail < kinds.size(); ++fail) {
                if (stage == "remove" && kinds[fail] != Action::Kind::Move)
                    continue; // only a move removes a source
                options.fault = [&](const QString &name, int index) { return name == stage && index == fail; };
                const auto report = executeMigration(plan, options);
                QVERIFY2(!report.complete, qPrintable(stage + QString::number(fail)));
                QVERIFY(report.journal.isEmpty()); // recovered completely: nothing left to roll back
                QCOMPARE(fingerprint(root), before);
                QVERIFY(latestMigrationJournal(root).isEmpty());
            }
        }
        // A failure while journaling stops before any file is touched.
        options.fault = [](const QString &name, int) { return name == "backup"; };
        QVERIFY(!executeMigration(plan, options).complete);
        QCOMPARE(fingerprint(root), before);
        // And the plan still applies when nothing fails.
        QVERIFY(executeMigration(plan).complete);
    }
    void aFileChangedAfterPlanningStopsTheRunBeforeAnyWrite() {
        movePack();
        const auto plan = planMigration(root, moveOptions("1.21.11", "26.1"));
        write(root + '/' + Model, R"({"textures":{"all":"minecraft:block/old_name"},"extra":true})");
        const auto before = fingerprint(root);
        const auto report = executeMigration(plan);
        QVERIFY(!report.complete);
        QVERIFY(report.error.contains("changed after the plan"));
        QCOMPARE(fingerprint(root), before);
        QVERIFY(!QFileInfo::exists(root + "/.nova/migrations"));
    }
    void aTakenDestinationAfterPlanningStopsTheRun() {
        movePack();
        const auto plan = planMigration(root, moveOptions("1.21.11", "26.1"));
        write(root + '/' + NewTexture, "appeared later");
        const auto before = fingerprint(root);
        QVERIFY(!executeMigration(plan).complete);
        QCOMPARE(fingerprint(root), before);
    }
    void rollbackNeverOverwritesLaterEdits() {
        movePack();
        const auto report = executeMigration(planMigration(root, moveOptions("1.21.11", "26.1")));
        QVERIFY(report.complete);
        const auto edited = read(root + "/pack.mcmeta") + "\n";
        write(root + "/pack.mcmeta", edited);
        const auto before = fingerprint(root);
        QString error;
        QVERIFY(!rollbackMigration(root, report.journal, &error));
        QVERIFY(error.contains("Recovery conflict"));
        QCOMPARE(fingerprint(root), before); // all or nothing: the moves were not undone either
        QVERIFY(!rollbackMigration(root, "../outside", &error));
        QVERIFY(!rollbackMigration(root, ".nova/migrations/missing", &error));
        QCOMPARE(latestMigrationJournal(root), report.journal); // still available once the edit is dealt with
    }
    void aUpdatedFileThatAlsoMovesRollsBackThroughBothSteps() {
        // The model is rewritten and then moved: the journal must restore it in two steps.
        const QString oldModel = "assets/minecraft/models/block/old_model.json", newModel = "assets/minecraft/models/block/new_model.json";
        write(root + '/' + oldModel, R"({"parent":"minecraft:block/old_name","textures":{"all":"minecraft:block/old_name"}})");
        write(root + '/' + OldTexture, "texture bytes");
        auto options = moveOptions("1.21.11", "26.1");
        options.fromTree.files[oldModel] = "cc33";
        options.toTree.files[newModel] = "cc33";
        options.fromTree.files["assets/minecraft/models/block/old_name.json"] = "dd44";
        options.toTree.files["assets/minecraft/models/block/new_name.json"] = "dd44";
        const auto before = fingerprint(root);
        const auto plan = planMigration(root, options);
        QVERIFY(find(plan, Action::Kind::UpdateJson, oldModel, "reference_updated"));
        QVERIFY(find(plan, Action::Kind::Move, oldModel));
        const auto report = executeMigration(plan);
        QVERIFY2(report.complete, qPrintable(report.error));
        QVERIFY(!QFileInfo::exists(root + '/' + oldModel));
        const auto moved = json(root + '/' + newModel);
        QCOMPARE(moved["parent"].toString(), QString("minecraft:block/new_name"));
        QCOMPARE(moved["textures"].toObject()["all"].toString(), QString("minecraft:block/new_name"));
        QString error;
        QVERIFY2(rollbackMigration(root, report.journal, &error), qPrintable(error));
        QCOMPARE(fingerprint(root), before);
    }
    void linkedPathsAreNeverFollowed() {
        movePack();
        // A pack path that is a junction to elsewhere must not be read or written through.
        const auto outside = dir.path() + "/outside_" + QTest::currentTestFunction();
        QVERIFY(QDir().mkpath(outside));
        write(outside + "/secret.json", R"({"textures":{"all":"minecraft:block/old_name"}})");
        QProcess cmd;
        cmd.setProgram("cmd.exe");
        cmd.setNativeArguments("/d /c mklink /J \"" + QDir::toNativeSeparators(root + "/assets/minecraft/models/linked") +
                               "\" \"" + QDir::toNativeSeparators(outside) + "\"");
        cmd.start();
        QVERIFY(cmd.waitForFinished());
        QCOMPARE(cmd.exitCode(), 0);
        const auto secret = read(outside + "/secret.json");
        const auto plan = planMigration(root, moveOptions("1.21.11", "26.1"));
        for (const auto &action : plan.actions)
            QVERIFY2(!action.file.contains("linked"), qPrintable(action.file));
        QVERIFY(executeMigration(plan).complete);
        QCOMPARE(read(outside + "/secret.json"), secret);
        QDir().rmdir(root + "/assets/minecraft/models/linked"); // removes only the junction
    }
};
QTEST_MAIN(VersionMigratorTest)
#include "version_migrator_test.moc"
