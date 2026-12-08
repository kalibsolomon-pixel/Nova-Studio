// SPDX-License-Identifier: GPL-3.0-or-later
// Actionable pack lint: validation findings carry structured autofixes (UV clamping, animation frame
// indices, pack.mcmeta repair, backslash references, unused texture variables) that preview, apply
// atomically with a journal, compose per file and undo. Synthetic packs only.
#include "index.h"
#include "pack_fix.h"
#include "project.h"
#include "validation.h"
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QtTest>

using namespace nova;
using namespace nova::mc;

namespace {
// moc cannot preprocess a # inside a raw string, so fixtures spell it @.
QByteArray J(const char *text) { return QByteArray(text).replace('@', '#'); }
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
QByteArray compact(const QJsonObject &object) { return QJsonDocument(object).toJson(QJsonDocument::Compact); }
const QByteArray Cube = J(R"({"textures":{"all":"nova:block/plain"},"elements":[{"from":[0,0,0],"to":[16,16,16],"faces":{"north":{"uv":[-2,4,20,16],"texture":"@all"},"south":{"uv":[0,0,16,16],"texture":"@all"}}}]})");
} // namespace

class PackFixTest : public QObject {
    Q_OBJECT
    QTemporaryDir dir;
    QString root;
    QString model(const QString &name) const { return root + "/assets/nova/models/block/" + name + ".json"; }
    static QString relative(const QString &name) { return "assets/nova/models/block/" + name + ".json"; }
    ValidationReport validate(const QString &version = "1.21.11", const QMap<QString, QJsonObject> &documents = {}) {
        const auto index = Index::scan(root);
        Library library(version);
        library.update(root, index);
        return ValidationEngine().run(root, index, library, {}, {}, {}, {}, documents);
    }
    static const Diagnostic *find(const ValidationReport &report, const QString &code, const QString &file = {}) {
        for (const auto &d : report.diagnostics)
            if (d.code == code && (file.isEmpty() || d.file == file))
                return &d;
        return nullptr;
    }
    static QVector<Diagnostic> fixable(const ValidationReport &report) {
        QVector<Diagnostic> rows;
        for (const auto &d : report.diagnostics)
            if (d.fix.valid() && !d.replacement.isEmpty())
                rows.append(d);
        return rows;
    }

  private slots:
    void initTestCase() { QVERIFY(dir.isValid()); }
    void init() {
        root = dir.path() + '/' + QTest::currentTestFunction();
        QImage plain(16, 16, QImage::Format_RGBA8888);
        plain.fill(Qt::gray);
        QVERIFY(QDir().mkpath(root + "/assets/nova/textures/block"));
        QVERIFY(plain.save(root + "/assets/nova/textures/block/plain.png"));
        write(root + "/pack.mcmeta",
              J(R"({"pack":{"description":"Fixtures","pack_format":75,"min_format":[75,0],"max_format":[75,0]}})"));
    }

    // The metadata is part of the finding: id, description, target file and whether it is safe.
    void uvFindingCarriesStructuredFix() {
        write(model("cube"), Cube);
        const auto report = validate();
        const auto d = find(report, "uv_bounds", relative("cube"));
        QVERIFY(d);
        QCOMPARE(d->fix.id, QString(FixId::ClampUv));
        QCOMPARE(d->fix.file, relative("cube"));
        QVERIFY(d->fix.safe);
        QVERIFY(!d->fix.description.isEmpty());
        QCOMPARE(d->field, QString("/elements/0/faces/north/uv/0"));
        QVERIFY(d->message.startsWith("2 UV value(s)"));
        QVERIFY(!d->replacement.isEmpty()); // the preview a dialog shows
        const auto row = d->json();
        QCOMPARE(row["autofix"].toObject()["id"].toString(), QString(FixId::ClampUv));
        QVERIFY(row["repair_available"].toBool());
        // The original is untouched until the fix is applied.
        QCOMPARE(json(model("cube"))["elements"].toArray()[0].toObject()["faces"].toObject()["north"]
                     .toObject()["uv"].toArray()[0].toDouble(), -2.0);
    }
    void uvClampApplyAndUndo() {
        write(model("cube"), Cube);
        const auto before = read(model("cube"));
        const auto rows = fixable(validate());
        const auto batch = applyFixes(root, rows);
        QVERIFY2(batch.complete, qPrintable(batch.error));
        QCOMPARE(batch.count("applied"), 1);
        QCOMPARE(batch.files, QStringList{relative("cube")});
        const auto uv = json(model("cube"))["elements"].toArray()[0].toObject()["faces"].toObject()["north"]
                            .toObject()["uv"].toArray();
        QCOMPARE(uv, (QJsonArray{0, 4, 16, 16}));
        QVERIFY(!find(validate(), "uv_bounds"));
        // The journal records the original; undo restores it byte for byte.
        QVERIFY(batch.journal.startsWith(".nova/repairs/"));
        QCOMPARE(latestFixJournal(root), batch.journal);
        QString error;
        QStringList restored;
        QVERIFY2(undoFixes(root, batch.journal, &error, &restored), qPrintable(error));
        QCOMPARE(restored, QStringList{relative("cube")});
        QCOMPARE(read(model("cube")), before);
        QVERIFY(latestFixJournal(root).isEmpty());
        QVERIFY(!undoFixes(root, batch.journal, &error)); // already undone
    }
    void inBoundsUvIsNotReported() {
        write(model("ok"), J(R"({"textures":{"all":"nova:block/plain"},"elements":[{"from":[0,0,0],"to":[16,16,16],"faces":{"north":{"uv":[0,0,16,16],"texture":"@all"},"up":{"uv":[0,16,16,0],"texture":"@all"}}}]})"));
        QVERIFY(!find(validate(), "uv_bounds"));
        QCOMPARE(uvOutOfBounds(json(model("ok"))), 0);
    }

    void animationFrameIndicesAreTrimmed() {
        QImage sheet(16, 48, QImage::Format_RGBA8888); // three frames
        sheet.fill(Qt::red);
        QVERIFY(sheet.save(root + "/assets/nova/textures/block/anim.png"));
        const auto meta = root + "/assets/nova/textures/block/anim.png.mcmeta";
        write(meta, J(R"({"animation":{"frametime":2,"frames":[0,1,5,{"index":2,"time":4},-1,{"index":9}]}})"));
        const auto file = QString("assets/nova/textures/block/anim.png.mcmeta");
        const auto report = validate();
        const auto d = find(report, "animation", file); // the finding keeps its code and gains a fix
        QVERIFY(d);
        QCOMPARE(d->fix.id, QString(FixId::TrimAnimationFrames));
        QCOMPARE(d->fix.params["frameCount"].toInt(), 3);
        QVERIFY(d->message.startsWith("Playback index exceeds available source frames: 3 entries are outside"));
        QCOMPARE(report.diagnostics.size(), 1);
        const auto batch = applyFixes(root, fixable(report));
        QVERIFY2(batch.complete, qPrintable(batch.error));
        const auto frames = json(meta)["animation"].toObject()["frames"].toArray();
        QCOMPARE(frames.size(), 3);
        QCOMPARE(frames[0].toInt(), 0);
        QCOMPARE(frames[1].toInt(), 1);
        QCOMPARE(frames[2].toObject()["index"].toInt(), 2);
        QCOMPARE(json(meta)["animation"].toObject()["frametime"].toInt(), 2); // unknown fields survive
        QVERIFY(!find(validate(), "animation", file));
    }
    void animationWithNoValidFramesPlaysAllFrames() {
        QImage sheet(16, 32, QImage::Format_RGBA8888);
        sheet.fill(Qt::blue);
        QVERIFY(sheet.save(root + "/assets/nova/textures/block/anim.png"));
        const auto meta = root + "/assets/nova/textures/block/anim.png.mcmeta";
        write(meta, J(R"({"animation":{"frames":[7,8]}})"));
        QVERIFY(applyFixes(root, fixable(validate())).complete);
        QVERIFY(!json(meta)["animation"].toObject().contains("frames"));
        QVERIFY(!find(validate(), "animation"));
    }

    void missingPackMetadataIsCreated() {
        QVERIFY(QFile::remove(root + "/pack.mcmeta"));
        const auto report = validate("26.1");
        const auto d = find(report, "missing_pack_metadata");
        QVERIFY(d);
        QCOMPARE(d->fix.id, QString(FixId::CreatePackMetadata));
        QVERIFY(d->fix.safe);
        const auto batch = applyFixes(root, {*d});
        QVERIFY2(batch.complete, qPrintable(batch.error));
        QVERIFY(Project::validateMetadata(read(root + "/pack.mcmeta")).isEmpty());
        const auto pack = json(root + "/pack.mcmeta")["pack"].toObject();
        QCOMPARE(pack["pack_format"].toInt(), 84);
        QCOMPARE(pack["min_format"], (QJsonValue(QJsonArray{84, 0})));
        QVERIFY(!find(validate("26.1"), "missing_pack_metadata"));
        // Undo removes the file that the fix created.
        QString error;
        QVERIFY2(undoFixes(root, batch.journal, &error), qPrintable(error));
        QVERIFY(!QFileInfo::exists(root + "/pack.mcmeta"));
    }
    void malformedPackFormatIsRepairedKeepingDescription() {
        write(root + "/pack.mcmeta",
              J(R"({"pack":{"description":"Keep me","pack_format":"75","custom":true},"extra":1})"));
        const auto report = validate("1.21.11");
        const auto d = find(report, "pack_format");
        QVERIFY(d);
        QCOMPARE(d->fix.id, QString(FixId::RepairPackMetadata));
        QVERIFY(applyFixes(root, {*d}).complete);
        QVERIFY(Project::validateMetadata(read(root + "/pack.mcmeta")).isEmpty());
        const auto repaired = json(root + "/pack.mcmeta");
        QCOMPARE(repaired["pack"].toObject()["description"].toString(), QString("Keep me"));
        QCOMPARE(repaired["pack"].toObject()["pack_format"].toInt(), 75);
        QVERIFY(repaired["pack"].toObject()["custom"].toBool());
        QCOMPARE(repaired["extra"].toInt(), 1);
        QVERIFY(!find(validate("1.21.11"), "pack_format"));
    }
    void legacyTargetUsesPackFormatOnly() {
        const auto fixed = packMetadataFor({{"pack", QJsonObject{{"min_format", 3}, {"supported_formats", 4}}}}, "1.21.4");
        const auto pack = fixed["pack"].toObject();
        QCOMPARE(pack["pack_format"].toInt(), 46);
        QVERIFY(!pack.contains("min_format"));
        QVERIFY(Project::validateMetadata(compact(fixed)).isEmpty());
    }
    void emptyPackMetadataIsRecreatedButGarbageIsNot() {
        write(root + "/pack.mcmeta", "  \n");
        auto report = validate();
        auto d = find(report, "malformed_json", "pack.mcmeta");
        QVERIFY(d);
        QCOMPARE(d->fix.id, QString(FixId::CreatePackMetadata));
        QVERIFY2(applyFixes(root, {*d}).complete, "empty file");
        QVERIFY(Project::validateMetadata(read(root + "/pack.mcmeta")).isEmpty());
        write(root + "/pack.mcmeta", "{ not json");
        d = find((report = validate()), "malformed_json", "pack.mcmeta");
        QVERIFY(d);
        QVERIFY(!d->fix.valid()); // nothing safe to preserve
    }
    void retargetingIsNotSafe() {
        write(root + "/pack.mcmeta",
              J(R"({"pack":{"description":"Old","pack_format":84,"min_format":[84,0],"max_format":[84,0]}})"));
        const auto d = find(validate("1.21.11"), "pack_target");
        QVERIFY(d);
        QCOMPARE(d->fix.id, QString(FixId::RepairPackMetadata));
        QVERIFY(!d->fix.safe);
    }

    void backslashReferencesAreCanonicalized() {
        write(model("slashes"), J(R"({"parent":"block\\cube_all","textures":{"all":"nova:block\\plain"},"elements":[{"from":[0,0,0],"to":[16,16,16],"faces":{"north":{"uv":[0,0,16,16],"texture":"@all"}}}]})"));
        const auto report = validate();
        const auto d = find(report, "backslash_path", relative("slashes"));
        QVERIFY(d);
        QCOMPARE(d->fix.id, QString(FixId::NormalizePaths));
        QVERIFY(d->fix.safe);
        QVERIFY(applyFixes(root, {*d}).complete);
        const auto fixed = json(model("slashes"));
        QCOMPARE(fixed["parent"].toString(), QString("block/cube_all"));
        QCOMPARE(fixed["textures"].toObject()["all"].toString(), QString("nova:block/plain"));
        QCOMPARE(backslashReferences(fixed), 0);
        QVERIFY(!find(validate(), "backslash_path"));
    }
    void descriptionsKeepTheirBackslashes() {
        // Only resource references are rewritten, never free text.
        QJsonObject doc{{"name", "C:\\keep"}, {"textures", QJsonObject{{"all", "a\\b"}}}, {"display", QJsonObject{{"x", "y\\z"}}}};
        QCOMPARE(backslashReferences(doc), 1);
        const auto effect = applyAutoFix({FixId::NormalizePaths, {}, {}, true, {}}, doc);
        QVERIFY(effect);
        QCOMPARE(effect->document["name"].toString(), QString("C:\\keep"));
        QCOMPARE(effect->document["display"].toObject()["x"].toString(), QString("y\\z"));
        QCOMPARE(effect->document["textures"].toObject()["all"].toString(), QString("a/b"));
    }

    void unusedTextureVariablesNeedReview() {
        write(model("leaf"), J(R"({"textures":{"all":"nova:block/plain","spare":"nova:block/plain","particle":"@all"},"elements":[{"from":[0,0,0],"to":[16,16,16],"faces":{"north":{"uv":[0,0,16,16],"texture":"@all"}}}]})"));
        const auto report = validate();
        const auto d = find(report, "unused_texture_variable", relative("leaf"));
        QVERIFY(d);
        QVERIFY(!d->fix.safe);
        QCOMPARE(d->fix.params["variables"].toArray(), (QJsonArray{"spare"}));
        QVERIFY(applyFixes(root, {*d}).complete);
        const auto textures = json(model("leaf"))["textures"].toObject();
        QVERIFY(!textures.contains("spare"));
        QVERIFY(textures.contains("all"));
        QVERIFY(textures.contains("particle"));
    }
    void variablesUsedByChildrenOrParentsAreKept() {
        write(model("template"), J(R"({"textures":{"top":"nova:block/plain","side":"nova:block/plain","spare":"nova:block/plain"},"elements":[{"from":[0,0,0],"to":[16,16,16],"faces":{"up":{"uv":[0,0,16,16],"texture":"@top"},"north":{"uv":[0,0,16,16],"texture":"@side"}}}]})"));
        write(model("child"), J(R"({"parent":"nova:block/template","textures":{"top":"nova:block/plain","side":"nova:block/plain"}})"));
        const auto report = validate();
        QVERIFY(!find(report, "unused_texture_variable", relative("template"))); // inherited by a child
        QVERIFY(!find(report, "unused_texture_variable", relative("child")));    // used by its parent faces
    }

    void severalFixesToOneFileComposeIntoOneWrite() {
        write(model("both"), J(R"({"parent":"block\\cube","textures":{"all":"nova:block/plain"},"elements":[{"from":[0,0,0],"to":[16,16,16],"faces":{"north":{"uv":[-1,0,17,16],"texture":"@all"}}}]})"));
        const auto rows = fixable(validate());
        int forFile = 0;
        for (const auto &d : rows)
            forFile += d.file == relative("both");
        QVERIFY2(forFile >= 2, "uv and backslash findings");
        const auto batch = applyFixes(root, rows);
        QVERIFY2(batch.complete, qPrintable(batch.error));
        QCOMPARE(batch.files.count(relative("both")), 1);
        const auto fixed = json(model("both"));
        QCOMPARE(fixed["parent"].toString(), QString("block/cube"));
        QCOMPARE(fixed["elements"].toArray()[0].toObject()["faces"].toObject()["north"].toObject()["uv"].toArray(),
                 (QJsonArray{0, 0, 16, 16}));
        const auto manifest = json(root + '/' + batch.journal + "/manifest.json");
        QCOMPARE(manifest["files"].toArray().size(), 1);
        QCOMPARE(manifest["state"].toString(), QString("complete"));
    }

    void dryRunWritesNothing() {
        write(model("cube"), Cube);
        const auto before = read(model("cube"));
        const auto batch = applyFixes(root, fixable(validate()), true);
        QVERIFY(batch.dryRun && batch.complete);
        QCOMPARE(batch.count("planned"), 1);
        QVERIFY(batch.outcomes[0].message.contains("Clamped 2 UV"));
        QVERIFY(batch.journal.isEmpty());
        QCOMPARE(read(model("cube")), before);
        QVERIFY(!QFileInfo::exists(root + "/.nova/repairs"));
    }
    void staleRevisionIsRejectedAndNothingChanges() {
        write(model("cube"), Cube);
        const auto rows = fixable(validate());
        const auto edited = Cube + QByteArray("\n");
        write(model("cube"), edited); // changed after validation
        const auto batch = applyFixes(root, rows);
        QCOMPARE(batch.count("applied"), 0);
        QCOMPARE(batch.count("failed"), 1);
        QVERIFY(batch.outcomes[0].message.contains("changed after validation"));
        QCOMPARE(read(model("cube")), edited);
    }
    void undoNeverOverwritesLaterEdits() {
        write(model("cube"), Cube);
        const auto batch = applyFixes(root, fixable(validate()));
        QVERIFY(batch.complete);
        const auto later = read(model("cube")) + "\n";
        write(model("cube"), later);
        QString error;
        QVERIFY(!undoFixes(root, batch.journal, &error));
        QVERIFY(error.contains("Recovery conflict"));
        QCOMPARE(read(model("cube")), later);
        QVERIFY(!undoFixes(root, "../outside", &error));
        QVERIFY(!undoFixes(root, ".nova/repairs/does-not-exist", &error));
    }
    void unsavedDocumentsGetNoReplacement() {
        write(model("cube"), Cube);
        // An open, edited model is validated from memory: findings stay visible but are not repairable on disk.
        const auto live = QJsonDocument::fromJson(Cube).object();
        const auto report = validate("1.21.11", {{relative("cube"), live}});
        const auto d = find(report, "uv_bounds", relative("cube"));
        QVERIFY(d);
        QVERIFY(d->replacement.isEmpty());
        QVERIFY(fixable(report).isEmpty());
        QVERIFY(applyFixes(root, {*d}).count("applied") == 0);
    }
    void outcomesNameUnfixableFiles() {
        write(model("cube"), Cube);
        auto d = *find(validate(), "uv_bounds");
        d.file = "../escape.json";
        const auto batch = applyFixes(root, {d});
        QCOMPARE(batch.count("failed"), 1);
        QCOMPARE(batch.count("applied"), 0);
    }
};
QTEST_MAIN(PackFixTest)
#include "pack_fix_test.moc"
