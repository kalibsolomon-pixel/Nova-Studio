// SPDX-License-Identifier: GPL-3.0-or-later
// MCP reliability: asset creation distinguishes invalid, occupied, missing-folder and unsafe
// destinations, and a stale index entry is reconciled by re-indexing instead of blocking creation.
// Parallel calls queue in order; long edits report progress; agent editing (selection, active layer,
// registry operations, multi-step history, open and close) behaves as documented.
// Synthetic packs only; nothing outside the temporary project is written.
#include "window.h"
#include "pack_fix.h"
#include "version_migrator.h"
#include "service.h"
#include <QApplication>
#include <QCryptographicHash>
#include <QDirIterator>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMessageBox>
#include <QProcess>
#include <QSemaphore>
#include <QTemporaryDir>
#include <QThreadPool>
#include <QtConcurrent>
#include <QtTest>
#include <qt_windows.h>

using namespace nova::mcp;

namespace nova {
class EditorTestAccess {
  public:
    static bool indexReady(Window &window) {
        return !window.indexBusy && !window.indexDebounce->isActive() && window.pendingChanges.isEmpty();
    }
    // Simulates a missed folder-monitor event: the index keeps a record of a deleted file.
    static void stopMonitor(Window &window) { window.monitor.stop(); }
    static bool indexed(Window &window, const QString &relative) { return window.collection.records.contains(relative); }
};
} // namespace nova

namespace {
QString bridge() { return QString::fromUtf8(NOVA_MCP_TEST_BRIDGE); }
void write(const QString &file, const QByteArray &data) {
    QVERIFY(QDir().mkpath(QFileInfo(file).path()));
    QFile output(file);
    QVERIFY(output.open(QIODevice::WriteOnly));
    QCOMPARE(output.write(data), data.size());
}
QMap<QString, QByteArray> fingerprint(const QString &root) {
    QMap<QString, QByteArray> hashes;
    QDirIterator files(root, QDir::Files | QDir::Hidden | QDir::NoSymLinks, QDirIterator::Subdirectories);
    while (files.hasNext()) {
        const auto file = files.next();
        if (QDir(root).relativeFilePath(file).startsWith(".nova/"))
            continue;
        QFile input(file);
        hashes.insert(QDir(root).relativeFilePath(file), input.open(QIODevice::ReadOnly)
            ? QCryptographicHash::hash(input.readAll(), QCryptographicHash::Sha256) : QByteArray("unreadable"));
    }
    return hashes;
}
QByteArray request(int id, const QString &method, const QJsonObject &params = {}) {
    QJsonObject data{{"jsonrpc", "2.0"}, {"method", method}, {"params", params}};
    if (id >= 0)
        data["id"] = id;
    return QJsonDocument(data).toJson(QJsonDocument::Compact) + '\n';
}
QJsonObject receive(QProcess &process, int timeout = 10000) {
    if (!QTest::qWaitFor([&] { return process.canReadLine() || process.state() == QProcess::NotRunning; }, timeout))
        return {};
    return QJsonDocument::fromJson(process.readLine()).object();
}
QJsonObject payload(const QJsonObject &response) {
    const auto result = response["result"].toObject();
    if (!result["isError"].toBool())
        return result["structuredContent"].toObject();
    if (result.contains("structuredContent"))
        return {{"unexpected", "structured content on an error"}};
    return QJsonDocument::fromJson(result["content"].toArray().first().toObject()["text"].toString().toUtf8()).object();
}
QString authorize(QWidget &window, bool editing) {
    auto dialog = window.findChild<QDialog *>("mcpAccessDialog");
    if (!dialog) {
        window.findChild<QAction *>("mcpAccess")->trigger();
        dialog = window.findChild<QDialog *>("mcpAccessDialog");
    }
    if (editing)
        QTimer::singleShot(0, &window, [] {
            auto box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (box && box->button(QMessageBox::Yes))
                box->button(QMessageBox::Yes)->click();
        });
    dialog->findChild<QPushButton *>(editing ? "mcpAuthorizeEditing" : "mcpAuthorize")->click();
    return window.findChild<Service *>()->connectionCode();
}
std::wstring native(const QString &path) { return QDir::toNativeSeparators(path).toStdWString(); }
// Holds the only worker thread, so a read stays running until the gate is released.
class WorkerGate {
    QThreadPool *pool = QThreadPool::globalInstance();
    int previous = pool->maxThreadCount();
    std::shared_ptr<QSemaphore> release = std::make_shared<QSemaphore>();
  public:
    WorkerGate() {
        pool->setMaxThreadCount(1);
        auto semaphore = release;
        [[maybe_unused]] auto blocked = QtConcurrent::run([semaphore] { semaphore->acquire(); });
    }
    ~WorkerGate() {
        release->release();
        pool->setMaxThreadCount(previous);
    }
};
QByteArray toolCall(int id, const QString &tool, const QJsonObject &args, const QJsonValue &progress = {}) {
    QJsonObject params{{"name", tool}, {"arguments", args}};
    if (!progress.isNull())
        params["_meta"] = QJsonObject{{"progressToken", progress}};
    return request(id, "tools/call", params);
}
} // namespace

class McpReliabilityTest : public QObject {
    Q_OBJECT
    QTemporaryDir dir;
    QString root, outside;
    int next = 10;

    QProcess client;
    QJsonObject scope;
    void connectClient(nova::Window &window, bool editing) {
        auto env = QProcessEnvironment::systemEnvironment();
        env.insert("NOVA_MCP_CODE", authorize(window, editing));
        client.setProcessEnvironment(env);
        client.start(bridge());
        QVERIFY(client.waitForStarted());
        client.write(request(1, "initialize", {{"protocolVersion", "2025-11-25"}, {"capabilities", QJsonObject{}},
            {"clientInfo", QJsonObject{{"name", "Nova reliability tests"}, {"version", "1"}}}}));
        QVERIFY(receive(client)["result"].toObject().contains("serverInfo"));
        client.write(request(-1, "notifications/initialized"));
    }
    QJsonObject call(const QString &tool, const QJsonObject &args = {}) {
        client.write(request(++next, "tools/call", {{"name", tool}, {"arguments", args}}));
        const auto reply = receive(client);
        if (reply.isEmpty())
            return {{"error", QJsonObject{{"code", "no_reply"}}}};
        return payload(reply);
    }
    QJsonObject info() {
        QJsonObject result;
        for (int attempt = 0; attempt < 100; ++attempt) {
            result = call("nova.project.info");
            if (!result.contains("error"))
                break;
            QTest::qWait(50);
        }
        scope = {{"generation", result["generation"]}, {"projectId", result["projectId"]}};
        return result;
    }
    QJsonObject preview(const QString &path, bool model = false, const QString &tool = "nova.asset.create_preview") {
        QJsonObject result;
        // A late index update (the fixture's links are reported after indexReady) may move the
        // revision between nova.project.info and the call, or still be running when the call
        // arrives. Only that plain mismatch and the documented retryable validation_unavailable
        // (docs/release/MCP_ASSET_TOOLS.md) are retried; info() waits for the index again first.
        for (int attempt = 0; attempt < 5; ++attempt) {
            const QJsonValue revision = info()["indexRevision"];
            auto args = scope;
            args["indexRevision"] = revision;
            args["namespace"] = "nova";
            args["path"] = path;
            args["conflictPolicy"] = "reject";
            args["parameters"] = model ? QJsonObject{{"command", "model"}, {"cubeTexture", "nova:block/plain"}}
                                       : QJsonObject{{"command", "texture"}, {"width", 16}, {"height", 16},
                                                     {"layerName", "Base"}, {"fill", "transparent"}, {"pixelFormat", "rgba8888"}};
            result = call(tool, args);
            const bool updating = code(result) == "validation_unavailable";
            if (!updating && (code(result) != "stale_index" || result["error"].toObject().contains("details")))
                break;
            qInfo("%s %s: retrying after %s", qPrintable(tool), qPrintable(path), qPrintable(code(result)));
            QTest::qWait(200);
        }
        return result;
    }
    static QString code(const QJsonObject &result) { return result["error"].toObject()["code"].toString(); }
    static QString text(const QJsonObject &result) { return QString::fromUtf8(QJsonDocument(result).toJson()); }
    // Reads messages up to the reply to `id`; notifications on the way are kept in `seen`.
    QJsonObject replyTo(int id, QList<QJsonObject> *seen = nullptr) {
        for (int i = 0; i < 64; ++i) {
            const auto message = receive(client);
            if (message.isEmpty() || message["id"] == id)
                return message;
            if (seen)
                seen->append(message);
        }
        return {};
    }
    QMap<QString, QString> assetIds() {
        QMap<QString, QString> ids;
        const auto rows = call("nova.assets.list", {{"generation", scope["generation"]}, {"limit", 100}})["assets"].toArray();
        for (const QJsonValue &row : rows)
            ids.insert(row["path"].toString(), row["assetId"].toString());
        return ids;
    }
    static std::shared_ptr<nova::Document> openDocument(nova::Window &window, const QString &name) {
        for (const auto &doc : window.documents().all())
            if (doc->path.endsWith('/' + name))
                return doc;
        return {};
    }
    QJsonObject target(const QString &asset, const QJsonValue &revision) {
        auto args = scope;
        args["assetId"] = asset;
        args["expectedRevision"] = revision;
        return args;
    }

  private slots:
    void initTestCase() { QVERIFY(dir.isValid()); }
    void init() {
        const auto base = dir.path() + '/' + QTest::currentTestFunction();
        root = base + "/pack";
        outside = base + "/outside";
        QVERIFY(QDir().mkpath(outside));
        write(root + "/pack.mcmeta", R"({"pack":{"min_format":[75,0],"max_format":[75,0],"description":"Reliability"}})");
        QImage image(16, 16, QImage::Format_RGBA8888);
        image.fill(Qt::gray);
        QVERIFY(QDir().mkpath(root + "/assets/nova/textures/block"));
        QVERIFY(QDir().mkpath(root + "/assets/nova/models/block"));
        QVERIFY(image.save(root + "/assets/nova/textures/block/plain.png"));
        qApp->setProperty("settingsFile", base + "/settings/studio.ini");
    }
    void cleanup() {
        if (client.state() != QProcess::NotRunning) {
            client.closeWriteChannel();
            if (!client.waitForFinished(3000))
                client.kill();
            client.waitForFinished(3000);
        }
    }

    // Only listed tools run without editing permission: every defined tool is classified, and a
    // tool nobody classified counts as a mutation.
    void readOnlyAllowlist() {
        int mutating = 0;
        for (const auto &value : toolDefinitions()) {
            const auto name = value.toObject()["name"].toString();
            const bool hinted = value.toObject()["annotations"].toObject()["readOnlyHint"].toBool();
            // Adopting reconnects to an open document: read-only by hint, but gated like an edit.
            QCOMPARE(readOnlyTool(name), hinted && name != "nova.drafts.adopt");
            mutating += !readOnlyTool(name);
        }
        QVERIFY(mutating > 10);
        for (const auto name : {"nova.texture.edit", "nova.layer.edit", "nova.animation.edit", "nova.model.edit",
                                "nova.uv.edit", "nova.edit.batch", "nova.edit.undo", "nova.edit.redo",
                                "nova.workflow.execute", "nova.texture.adjust_bulk", "nova.asset.create",
                                "nova.asset.open", "nova.asset.close", "nova.pack.bootstrap", "nova.drafts.adopt",
                                "nova.drafts.save", "nova.drafts.save_all", "nova.pack.fix", "nova.texture.put_pixels",
                                "nova.texture.palette_remap", "nova.texture.gradient_map", "nova.texture.erase",
                                "nova.pack.migrate", "nova.texture.harmonize_palette"})
            QVERIFY2(!readOnlyTool(name), name);
        for (const auto name : {"nova.project.info", "nova.edit.preview", "nova.workflow.plan",
                                "nova.edit.capabilities", "nova.drafts.list", "nova.texture.read", "nova.pack.migrate_plan"})
            QVERIFY2(readOnlyTool(name), name);
        for (const auto name : {"", "nova.future.tool", "nova.edit.future", "NOVA.PROJECT.INFO"})
            QVERIFY2(!readOnlyTool(name), name);
    }
    // Each kind of unusable destination gets its own code and a message naming the actual problem.
    void creationDestinations() {
        QElapsedTimer timer;
        timer.start();
        nova::Window window(root, {}, timer);
        window.show();
        QTRY_VERIFY(nova::EditorTestAccess::indexReady(window));
        // An occupied path that is not indexed: a hard link Nova will not open.
        write(outside + "/secret.png", "outside");
        QVERIFY(CreateHardLinkW(native(root + "/assets/nova/textures/block/hard.png").c_str(),
                                native(outside + "/secret.png").c_str(), nullptr));
        QProcess cmd;
        cmd.setProgram("cmd.exe");
        cmd.setNativeArguments("/d /c mklink /J \"" + QDir::toNativeSeparators(root + "/assets/nova/textures/linked") +
                               "\" \"" + QDir::toNativeSeparators(outside) + "\"");
        cmd.start();
        QVERIFY(cmd.waitForFinished());
        QCOMPARE(cmd.exitCode(), 0);
        QTRY_VERIFY(nova::EditorTestAccess::indexReady(window));
        const auto before = fingerprint(root);
        const auto outsideBefore = fingerprint(outside);
        connectClient(window, false);

        QCOMPARE(code(preview("block/new")), QString()); // the control: an ordinary vacant path works
        QCOMPARE(code(preview("../escape")), "invalid_asset_path");
        QCOMPARE(code(preview("block/plain")), "asset_conflict");

        const auto missing = preview("block/sub/deeper/new");
        QCOMPARE(code(missing), "missing_directory");
        QCOMPARE(missing["error"].toObject()["details"].toObject()["folder"].toString(), "assets/nova/textures/block/sub");
        QVERIFY2(!text(missing).contains("must already exist"), qPrintable(text(missing)));
        const auto missingModel = preview("block/sub/new", true);
        QCOMPARE(code(missingModel), "missing_directory"); // models and textures agree
        QCOMPARE(missingModel["error"].toObject()["details"].toObject()["folder"].toString(), "assets/nova/models/block/sub");

        const auto occupied = preview("block/hard");
        QCOMPARE(code(occupied), "asset_conflict");
        QVERIFY2(!text(occupied).contains("directory must"), qPrintable(text(occupied)));

        const auto linked = preview("linked/new");
        QCOMPARE(code(linked), "unsafe_asset");
        QCOMPARE(linked["error"].toObject()["details"].toObject()["path"].toString(), "assets/nova/textures/linked");
        QVERIFY2(text(linked).contains("link"), qPrintable(text(linked)));

        // Errors stay protocol-shaped (text-only tool errors) and never reveal absolute paths.
        for (const auto &result : {missing, missingModel, occupied, linked}) {
            QVERIFY(!result.contains("unexpected"));
            QVERIFY2(!text(result).contains(QDir::toNativeSeparators(dir.path())) && !text(result).contains(dir.path()),
                     qPrintable(text(result)));
        }
        QCOMPARE(fingerprint(outside), outsideBefore);
        QCOMPARE(fingerprint(root), before);
        QVERIFY(RemoveDirectoryW(native(root + "/assets/nova/textures/linked").c_str()));
    }

    // A deleted file that the index still lists no longer blocks creation forever: Nova reports the
    // stale entry, re-indexes, and the next attempt succeeds. No user file is touched.
    void staleIndexEntry() {
        QElapsedTimer timer;
        timer.start();
        nova::Window window(root, {}, timer);
        window.show();
        const QString gone = "assets/nova/textures/block/gone.png";
        QImage image(16, 16, QImage::Format_RGBA8888);
        image.fill(Qt::red);
        QVERIFY(image.save(root + '/' + gone));
        QTRY_VERIFY(nova::EditorTestAccess::indexReady(window) && nova::EditorTestAccess::indexed(window, gone));
        nova::EditorTestAccess::stopMonitor(window);
        QVERIFY(QFile::remove(root + '/' + gone));
        QTest::qWait(200);
        QVERIFY(nova::EditorTestAccess::indexed(window, gone)); // the deletion was missed
        const auto before = fingerprint(root);
        connectClient(window, true);
        const auto stale = preview("block/gone");
        QCOMPARE(code(stale), "stale_index");
        QCOMPARE(stale["error"].toObject()["details"].toObject()["reason"].toString(), "stale_index_entry");
        QCOMPARE(stale["error"].toObject()["details"].toObject()["path"].toString(), gone);
        QTRY_VERIFY_WITH_TIMEOUT(!nova::EditorTestAccess::indexed(window, gone) && nova::EditorTestAccess::indexReady(window), 10000);
        const auto created = preview("block/gone", false, "nova.asset.create");
        QVERIFY2(created["provisional"].toBool(), qPrintable(text(created)));
        QCOMPARE(fingerprint(root), before); // creation is an unsaved draft; nothing written to the pack
    }

    // nova.pack.fix is a mutation: it needs editing permission, previews with dry_run, applies the
    // autofixes that pack.validate marks through journaled atomic writes, leaves findings that need
    // review unless asked, and every batch can be undone from its journal.
    void packFixTool() {
        // moc cannot read a # inside a raw string, so the fixture spells it @.
        write(root + "/assets/nova/models/block/bad.json",
              QByteArray(R"({"textures":{"all":"nova:block/plain","spare":"nova:block/plain"},"elements":[{"from":[0,0,0],"to":[16,16,16],"faces":{"north":{"uv":[-2,0,16,20],"texture":"@all"}}}]})")
                  .replace('@', '#'));
        QElapsedTimer timer;
        timer.start();
        nova::Window window(root, {}, timer);
        window.show();
        QTRY_VERIFY(nova::EditorTestAccess::indexReady(window));
        connectClient(window, true);
        info();
        // Read-only callers can already see which findings are repairable (and never a file path).
        bool marked = false;
        for (const QJsonValue &row : call("nova.pack.validate", {{"generation", scope["generation"]}})["diagnostics"].toArray())
            if (row["code"] == "uv_bounds") {
                marked = row["autofix"].toObject()["id"] == "clamp_uv" && row["autofix"].toObject()["safe"].toBool() &&
                         !row["autofix"].toObject().contains("file");
            }
        QVERIFY(marked);
        const auto before = fingerprint(root);
        const auto badPath = root + "/assets/nova/models/block/bad.json";
        auto uv = [&] {
            QFile input(badPath);
            return input.open(QIODevice::ReadOnly)
                ? QJsonDocument::fromJson(input.readAll()).object()["elements"].toArray()[0].toObject()["faces"]
                      .toObject()["north"].toObject()["uv"].toArray()
                : QJsonArray{};
        };

        auto args = scope;
        args["dry_run"] = true;
        const auto dry = call("nova.pack.fix", args);
        QVERIFY2(!dry.contains("error"), qPrintable(text(dry)));
        QVERIFY(dry["dryRun"].toBool() && !dry["applied"].toBool());
        QCOMPARE(dry["counts"].toObject()["planned"].toInt(), 1);
        QCOMPARE(dry["fixes"].toArray()[0].toObject()["fix"].toString(), "clamp_uv");
        QCOMPARE(dry["fixes"].toArray()[0].toObject()["status"].toString(), "planned");
        // The unused texture variable needs review, so it is reported as skipped, not applied.
        QCOMPARE(dry["skipped"].toArray().size(), 1);
        QVERIFY(dry["skipped"].toArray()[0].toObject()["reason"].toString().startsWith("needs_review"));
        QCOMPARE(fingerprint(root), before);
        QVERIFY(!QFileInfo::exists(root + "/.nova/repairs"));

        const auto applied = call("nova.pack.fix", scope);
        QVERIFY2(!applied.contains("error"), qPrintable(text(applied)));
        QVERIFY(applied["applied"].toBool());
        QCOMPARE(applied["counts"].toObject()["applied"].toInt(), 1);
        QVERIFY(applied["journal"].toString().startsWith(".nova/repairs/"));
        QCOMPARE(uv(), (QJsonArray{0, 0, 16, 16}));
        const auto first = applied["journal"].toString();
        QTRY_VERIFY(nova::EditorTestAccess::indexReady(window));

        // Nothing is left to fix safely: a repeat changes nothing.
        const auto again = call("nova.pack.fix", scope);
        QVERIFY2(!again.contains("error"), qPrintable(text(again)));
        QVERIFY(!again["applied"].toBool());
        QCOMPARE(again["counts"].toObject()["applied"].toInt(), 0);

        // A path filter that names nothing repairable finds no fix; an unknown path is refused.
        auto filtered = scope;
        filtered["paths"] = QJsonArray{"pack.mcmeta"};
        QCOMPARE(call("nova.pack.fix", filtered)["fixes"].toArray().size(), 0);
        filtered["paths"] = QJsonArray{"assets/nova/models/block/none.json"};
        QCOMPARE(code(call("nova.pack.fix", filtered)), "asset_not_found");

        // Fixes that need review are applied only on request.
        auto all = scope;
        all["safe_only"] = false;
        const auto review = call("nova.pack.fix", all);
        QVERIFY2(!review.contains("error"), qPrintable(text(review)));
        QCOMPARE(review["fixes"].toArray()[0].toObject()["fix"].toString(), "remove_unused_textures");
        QVERIFY(!review["fixes"].toArray()[0].toObject()["safe"].toBool());
        QFile input(badPath);
        QVERIFY(input.open(QIODevice::ReadOnly));
        QVERIFY(!QJsonDocument::fromJson(input.readAll()).object()["textures"].toObject().contains("spare"));
        input.close();

        // Journals undo newest first; the newest is also what the Problems panel offers.
        QCOMPARE(nova::mc::latestFixJournal(root), review["journal"].toString());
        QString error;
        QVERIFY2(!nova::mc::undoFixes(root, first, &error), "the older batch is blocked by the newer edit");
        QVERIFY2(nova::mc::undoFixes(root, review["journal"].toString(), &error), qPrintable(error));
        QVERIFY2(nova::mc::undoFixes(root, first, &error), qPrintable(error));
        QCOMPARE(fingerprint(root), before);
    }
    // The pack version migrator over MCP: a read-only connection can plan, and applying needs editing.
    void packMigrationPlanIsReadOnly() {
        QElapsedTimer timer;
        timer.start();
        nova::Window window(root, {}, timer);
        window.show();
        QTRY_VERIFY(nova::EditorTestAccess::indexReady(window));
        connectClient(window, false); // a read-only connection can plan
        info();
        const auto before = fingerprint(root);
        auto args = scope;
        args["target_version"] = "26.1";
        const auto plan = call("nova.pack.migrate_plan", args);
        QVERIFY2(!plan.contains("error"), qPrintable(text(plan)));
        QCOMPARE(plan["from"].toString(), "1.21.11"); // detected from pack.mcmeta
        QCOMPARE(plan["to"].toString(), "26.1");
        QCOMPARE(plan["counts"].toObject()["update_metadata"].toInt(), 1);
        QCOMPARE(plan["automatic"].toInt(), 1);
        QCOMPARE(plan["planId"].toString().size(), 64);
        QCOMPARE(plan["actions"].toArray()[0].toObject()["file"].toString(), "pack.mcmeta");
        QCOMPARE(fingerprint(root), before);
        QVERIFY(!QFileInfo::exists(root + "/.nova/migrations"));
        // Applying needs editing permission, whatever the plan says.
        auto apply = args;
        apply["plan_id"] = plan["planId"];
        QCOMPARE(code(call("nova.pack.migrate", apply)), "permission_denied");
        QCOMPARE(code(call("nova.pack.migrate_plan", {{"generation", scope["generation"]}, {"projectId", scope["projectId"]},
                                                        {"target_version", "9.9"}})), "unsupported_version");
    }
    // Applying runs exactly the plan that was reviewed, journals it, and can be rolled back.
    void packMigrationTools() {
        QElapsedTimer timer;
        timer.start();
        nova::Window window(root, {}, timer);
        window.show();
        QTRY_VERIFY(nova::EditorTestAccess::indexReady(window));
        connectClient(window, true);
        info();
        const auto before = fingerprint(root);
        auto args = scope;
        args["target_version"] = "26.1";
        const auto plan = call("nova.pack.migrate_plan", args);
        QVERIFY2(!plan.contains("error"), qPrintable(text(plan)));
        auto apply = args;
        apply["plan_id"] = plan["planId"];
        auto stale = apply;
        stale["plan_id"] = QString(64, 'a');
        QCOMPARE(code(call("nova.pack.migrate", stale)), "stale_plan"); // not the plan that was reviewed
        QCOMPARE(fingerprint(root), before);
        const auto done = call("nova.pack.migrate", apply);
        QVERIFY2(!done.contains("error"), qPrintable(text(done)));
        QVERIFY(done["applied"].toBool());
        QVERIFY(done["journal"].toString().startsWith(".nova/migrations/"));
        QCOMPARE(done["to"].toString(), "26.1");
        QFile metadata(root + "/pack.mcmeta");
        QVERIFY(metadata.open(QIODevice::ReadOnly));
        QCOMPARE(QJsonDocument::fromJson(metadata.readAll()).object()["pack"].toObject()["pack_format"].toInt(), 84);
        metadata.close();
        QTRY_VERIFY(nova::EditorTestAccess::indexReady(window));
        // The pack changed, so the reviewed plan no longer matches: a repeat is refused, not re-run.
        QCOMPARE(code(call("nova.pack.migrate", apply)), "stale_plan");
        // The user (or a test) rolls the run back from its journal.
        QString error;
        QVERIFY2(nova::migrate::rollbackMigration(root, done["journal"].toString(), &error), qPrintable(error));
        QCOMPARE(fingerprint(root), before);
    }
    // nova.texture.harmonize_palette is a compact edit: one native history step on an open texture.
    void harmonizeTool() {
        QElapsedTimer timer;
        timer.start();
        nova::Window window(root, {}, timer);
        window.show();
        QTRY_VERIFY(nova::EditorTestAccess::indexReady(window));
        connectClient(window, true);
        info();
        const auto plain = assetIds()["assets/nova/textures/block/plain.png"];
        QVERIFY(!plain.isEmpty());
        auto open = scope;
        open["assetId"] = plain;
        const auto opened = call("nova.asset.open", open);
        QVERIFY2(!opened.contains("error"), qPrintable(text(opened)));
        const auto doc = openDocument(window, "plain.png");
        QVERIFY(doc);
        const auto before = doc->image.pixelColor(3, 3);
        auto args = target(plain, opened["revision"]);
        args["palette"] = QJsonArray{"#2080C0"};
        args["strength"] = 100;
        args["preserve_luminance"] = 0;
        const auto result = call("nova.texture.harmonize_palette", args);
        QVERIFY2(!result.contains("error"), qPrintable(text(result)));
        QCOMPARE(result["pixelsChanged"].toInt(), 256);
        QVERIFY(result["undoAvailable"].toBool());
        QCOMPARE(doc->image.pixelColor(3, 3), QColor(0x20, 0x80, 0xC0));
        // Bad arguments are named by their JSON pointer and change nothing.
        auto bad = target(plain, result["revision"]);
        bad["palette"] = QJsonArray{"blue"};
        const auto refused = call("nova.texture.harmonize_palette", bad);
        QCOMPARE(code(refused), "invalid_arguments");
        QCOMPARE(doc->image.pixelColor(3, 3), QColor(0x20, 0x80, 0xC0));
        const auto undone = call("nova.edit.undo", target(plain, result["revision"]));
        QVERIFY2(!undone.contains("error"), qPrintable(text(undone)));
        QCOMPARE(doc->image.pixelColor(3, 3), before);
    }
    void packFixNeedsEditingPermission() {
        write(root + "/assets/nova/models/block/bad.json",
              QByteArray(R"({"textures":{"all":"nova:block/plain"},"elements":[{"from":[0,0,0],"to":[16,16,16],"faces":{"north":{"uv":[-2,0,16,20],"texture":"@all"}}}]})")
                  .replace('@', '#'));
        QElapsedTimer timer;
        timer.start();
        nova::Window window(root, {}, timer);
        window.show();
        QTRY_VERIFY(nova::EditorTestAccess::indexReady(window));
        connectClient(window, false);
        info();
        const auto before = fingerprint(root);
        QCOMPARE(code(call("nova.pack.fix", scope)), "permission_denied");
        auto args = scope;
        args["dry_run"] = true;
        QCOMPARE(code(call("nova.pack.fix", args)), "permission_denied"); // a preview is part of the mutation tool
        QCOMPARE(fingerprint(root), before);
    }

    // Parallel calls wait in order instead of being refused. A canceled waiting call is dropped
    // without a reply, a fifth waiting call is refused as busy, and a duplicate waiting ID ends the
    // connection like a duplicate running one.
    void queuedCalls() {
        QElapsedTimer timer;
        timer.start();
        nova::Window window(root, {}, timer);
        window.show();
        QTRY_VERIFY(nova::EditorTestAccess::indexReady(window));
        connectClient(window, false);
        info();
        const QJsonObject list{{"generation", scope["generation"]}};
        {
            WorkerGate gate; // keeps call 1000 running
            auto burst = toolCall(1000, "nova.assets.list", list);
            for (int id = 1001; id <= 1005; ++id)
                burst += toolCall(id, "nova.project.info", {});
            burst += request(-1, "notifications/cancelled", {{"requestId", 1003}});
            burst += toolCall(1006, "nova.project.info", {});
            client.write(burst);
            const auto refused = receive(client);
            QCOMPARE(refused["id"].toInt(), 1005);
            QCOMPARE(code(payload(refused)), "busy");
            QTest::qWait(200);
            QVERIFY(!client.canReadLine());
        }
        QList<int> order;
        for (int i = 0; i < 5; ++i) {
            const auto reply = receive(client);
            order << reply["id"].toInt();
            QVERIFY2(!payload(reply).contains("error"), qPrintable(text(reply)));
        }
        QCOMPARE(order, (QList<int>{1000, 1001, 1002, 1004, 1006}));
        QTest::qWait(200);
        QVERIFY(!client.canReadLine()); // the canceled call never ran
        QCOMPARE(info()["generation"], scope["generation"]);
        {
            WorkerGate gate;
            client.write(toolCall(1010, "nova.assets.list", list) + toolCall(1011, "nova.project.info", {}) +
                         toolCall(1011, "nova.project.info", {}));
            QTRY_COMPARE_WITH_TIMEOUT(client.state(), QProcess::NotRunning, 10000);
        }
        QCOMPARE(window.findChild<Service *>()->status(), "Disabled");
    }

    void bulkAssetLookup() {
        Snapshot pack;
        pack.idKey = QByteArray(32, 'k');
        const int count = qEnvironmentVariableIsSet("NOVA_LARGE_FIXTURE") ? 50000 : 500;
        for (int i = 0; i < count; ++i)
            pack.index.files << QString("assets/nova/textures/block/t%1.png").arg(i);
        QMap<QString, QString> expected;
        for (const auto &path : pack.index.files.last(8))
            expected.insert(assetIdentifier(pack, path), path);
        expected.insert(QString(64, 'f'), QString{});
        QElapsedTimer elapsed;
        elapsed.start();
        TargetLookup lookup;
        for (auto it = expected.cbegin(); it != expected.cend(); ++it)
            lookup.remaining.insert(it.key());
        while (!lookup.advance(pack))
            QVERIFY(lookup.next > 0 && lookup.next <= count);
        QCOMPARE(lookup.next, count);
        QCOMPARE(pack.resolvedTargets.size(), expected.size());
        for (int pass = 0; pass < 2; ++pass)
            for (auto it = expected.cbegin(); it != expected.cend(); ++it)
                QCOMPARE(resolveAssetPath(pack, it.key()), it.value());
        qInfo() << count << "files, 8 targets and one unknown, open and record" << elapsed.elapsed() << "ms";
    }
    // What agents use to edit precisely: progress for bulk work, the selection that clips pixel
    // commands, choosing the active layer, registry operations, multi-step undo, opening models and
    // closing clean documents, and a bulk edit refused before it could run out of document tabs.
    void agentEditing() {
        QImage image(16, 16, QImage::Format_RGBA8888);
        image.fill(Qt::gray);
        for (const auto name : {"second", "third"})
            QVERIFY(image.save(root + "/assets/nova/textures/block/" + name + ".png"));
        QVERIFY(QDir().mkpath(root + "/assets/nova/textures/many"));
        for (int i = 0; i < 34; ++i)
            QVERIFY(image.save(root + QString("/assets/nova/textures/many/t%1.png").arg(i)));
        const QJsonObject face{{"texture", "#all"}};
        const QJsonObject element{{"from", QJsonArray{0, 0, 0}}, {"to", QJsonArray{16, 16, 16}},
                                  {"faces", QJsonObject{{"north", face}}}};
        write(root + "/assets/nova/models/block/cube.json", QJsonDocument(QJsonObject{
            {"textures", QJsonObject{{"all", "nova:block/plain"}}}, {"elements", QJsonArray{element}}}).toJson());
        QElapsedTimer timer;
        timer.start();
        nova::Window window(root, {}, timer);
        window.show();
        QTRY_VERIFY(nova::EditorTestAccess::indexReady(window));
        connectClient(window, true);
        info();
        const auto ids = assetIds();
        const auto plain = ids["assets/nova/textures/block/plain.png"];
        const auto second = ids["assets/nova/textures/block/second.png"];
        QVERIFY(!plain.isEmpty() && !second.isEmpty());

        // A bulk edit reports each committed target through notifications/progress.
        auto bulk = scope;
        bulk["targets"] = QJsonArray{QJsonObject{{"assetId", plain}, {"expectedRevision", "current"}},
                                     QJsonObject{{"assetId", second}, {"expectedRevision", "current"}}};
        bulk["operations"] = QJsonArray{QJsonObject{{"command", "invert"}}};
        bulk["returnPreview"] = true;
        client.write(toolCall(2000, "nova.texture.adjust_bulk", bulk, "bulk-progress"));
        QList<QJsonObject> notes;
        const auto raw = replyTo(2000, &notes);
        const auto adjusted = payload(raw);
        QVERIFY2(adjusted["committed"].toInt() == 2, qPrintable(text(adjusted)));
        const auto content = raw["result"].toObject()["content"].toArray();
        QVERIFY2(content.size() == 2, qPrintable(text(adjusted)));
        QCOMPARE(content.last()["mimeType"].toString(), "image/png");
        QVERIFY(!QImage::fromData(QByteArray::fromBase64(content.last()["data"].toString().toLatin1()), "PNG").isNull());
        const auto sheet = adjusted["preview"].toObject();
        QVERIFY(!sheet["truncated"].toBool(true));
        const auto tiles = sheet["assets"].toArray();
        QCOMPARE(tiles.size(), 2);
        QCOMPARE(tiles.first()["assetId"].toString(), plain);
        QCOMPARE(tiles.last()["assetId"].toString(), second);
        for (int i = 0; i < tiles.size(); ++i)
            QCOMPARE(tiles.at(i)["revision"], adjusted["results"].toArray().at(i)["revision"]);
        QCOMPARE(notes.size(), 2);
        for (int i = 0; i < notes.size(); ++i) {
            QCOMPARE(notes[i]["method"].toString(), "notifications/progress");
            const auto params = notes[i]["params"].toObject();
            QCOMPARE(params["progressToken"].toString(), "bulk-progress");
            QCOMPARE(params["progress"].toInt(), i + 1);
            QCOMPARE(params["total"].toInt(), 2);
        }
        const auto doc = openDocument(window, "plain.png");
        QVERIFY(doc);

        // The selection is part of the document state and clips the fill.
        const auto document = call("nova.edit.capabilities", {{"generation", scope["generation"]}, {"assetId", plain}})["document"].toObject();
        QCOMPARE(document["selection"].toObject()["present"].toBool(), false);
        const auto base = document["activeLayer"].toString();
        auto batch = target(plain, document["revision"]);
        batch["operations"] = QJsonArray{
            QJsonObject{{"command", "select_rect"}, {"x", 0}, {"y", 0}, {"width", 4}, {"height", 4}},
            QJsonObject{{"command", "fill_rect"}, {"layer", base}, {"x", 0}, {"y", 0}, {"width", 16}, {"height", 16},
                        {"color", "#ff0000"}, {"opacity", 255}}};
        const auto selected = call("nova.edit.batch", batch);
        QVERIFY2(!selected.contains("error"), qPrintable(text(selected)));
        QCOMPARE(selected["selection"].toObject()["present"].toBool(), true);
        QCOMPARE(selected["selection"].toObject()["bounds"].toObject(),
                 (QJsonObject{{"x", 0}, {"y", 0}, {"width", 4}, {"height", 4}}));
        QCOMPARE(doc->image.pixelColor(1, 1), QColor(Qt::red));
        QVERIFY(doc->image.pixelColor(8, 8) != QColor(Qt::red));
        auto single = [&](const QString &tool, const QJsonValue &revision, const QJsonObject &operation) {
            auto args = target(plain, revision);
            args["operation"] = operation;
            return call(tool, args);
        };
        const auto cleared = single("nova.texture.edit", selected["revision"], {{"command", "deselect"}});
        QCOMPARE(cleared["selection"].toObject()["present"].toBool(), false);

        // Drawing paints the active layer; layer_select chooses it, on its own or in a batch.
        const auto added = single("nova.layer.edit", cleared["revision"], {{"command", "layer_add"}, {"layer", base}, {"name", "Ink"}});
        QVERIFY2(!added.contains("error"), qPrintable(text(added)));
        QString other;
        for (const QJsonValue &layer : added["layers"].toArray())
            if (layer["id"].toString() != added["activeLayer"].toString())
                other = layer["id"].toString();
        QVERIFY(!other.isEmpty());
        const auto chosen = single("nova.layer.edit", added["revision"], {{"command", "layer_select"}, {"layer", other}});
        QVERIFY2(chosen["changed"].toBool(), qPrintable(text(chosen)));
        QCOMPARE(chosen["activeLayer"].toString(), other);
        QCOMPARE(doc->activeLayer(), QUuid(other));

        // Registry operations, including ones that change the canvas size.
        const auto flipped = single("nova.texture.edit", chosen["revision"],
                                    {{"command", "flip"}, {"params", QJsonObject{{"direction", "Horizontal"}}}});
        QVERIFY2(!flipped.contains("error"), qPrintable(text(flipped)));
        const auto turned = single("nova.texture.edit", flipped["revision"],
            {{"command", "image_rotate"}, {"params", QJsonObject{{"turns", QString("180") + QChar(0x00B0)}}}});
        QVERIFY2(!turned.contains("error"), qPrintable(text(turned)));
        const auto cropped = single("nova.texture.edit", turned["revision"],
            {{"command", "crop"}, {"params", QJsonObject{{"x", 0}, {"y", 0}, {"width", 8}, {"height", 8}}}});
        QVERIFY2(cropped["width"].toInt() == 8, qPrintable(text(cropped)));
        // Validation checks only the form named by the command, and still says what is wrong with it.
        const auto incomplete = single("nova.texture.edit", cropped["revision"], {{"command", "fill"}});
        QCOMPARE(code(incomplete), "invalid_arguments");
        QVERIFY2(incomplete["error"].toObject()["details"].toObject()["pointer"].toString().startsWith("/operation/"),
                 qPrintable(text(incomplete)));
        const auto unknown = single("nova.texture.edit", cropped["revision"], {{"command", "nope"}});
        QVERIFY2(unknown["error"].toObject()["message"].toString().contains("unknown command \"nope\""),
                 qPrintable(text(unknown)));

        // Several history steps in one call; redo stops at the end of what can be redone.
        auto history = target(plain, cropped["revision"]);
        history["steps"] = 3;
        const auto undone = call("nova.edit.undo", history);
        QCOMPARE(undone["stepsApplied"].toInt(), 3);
        QCOMPARE(undone["width"].toInt(), 16);
        history["expectedRevision"] = undone["revision"];
        history["steps"] = 32;
        const auto redone = call("nova.edit.redo", history);
        QCOMPARE(redone["stepsApplied"].toInt(), 3);
        QCOMPARE(redone["width"].toInt(), 8);

        // Closing frees a tab only for a document without unsaved changes.
        auto open = scope;
        open["assetId"] = plain;
        QCOMPARE(code(call("nova.asset.close", open)), "document_dirty");
        QVERIFY(openDocument(window, "plain.png"));
        open["assetId"] = ids["assets/nova/textures/block/third.png"];
        QVERIFY(call("nova.asset.open", open)["opened"].toBool());
        QVERIFY(openDocument(window, "third.png"));
        const auto closed = call("nova.asset.close", open);
        QVERIFY2(closed["closed"].toBool(), qPrintable(text(closed)));
        QVERIFY(!openDocument(window, "third.png"));
        QCOMPARE(code(call("nova.asset.close", open)), "document_not_open");

        // Models open in a model tab and close the same way.
        open["assetId"] = ids["assets/nova/models/block/cube.json"];
        const auto model = call("nova.asset.open", open);
        QVERIFY2(model["opened"].toBool(), qPrintable(text(model)));
        QCOMPARE(model["document"].toObject()["elementCount"].toInt(), 1);
        QVERIFY2(call("nova.asset.close", open)["closed"].toBool(), "model close");

        // A bulk edit that would need more tabs than are free is refused before any commit.
        const auto before = window.documents().all().size();
        QJsonArray many;
        for (int i = 0; i < 34; ++i)
            many.append(QJsonObject{{"assetId", ids[QString("assets/nova/textures/many/t%1.png").arg(i)]},
                                    {"expectedRevision", "current"}});
        bulk["targets"] = many;
        const auto refused = call("nova.texture.adjust_bulk", bulk);
        QCOMPARE(code(refused), "open_limit");
        QCOMPARE(refused["error"].toObject()["details"].toObject()["closedTargets"].toInt(), 34);
        QCOMPARE(window.documents().all().size(), before);
    }
};

QTEST_MAIN(McpReliabilityTest)
#include "mcp_reliability_test.moc"
