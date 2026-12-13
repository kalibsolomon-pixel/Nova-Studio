// SPDX-License-Identifier: GPL-3.0-or-later
// Agent changeset review queue: multi-asset agent edits group into one changeset; accepting keeps an
// asset, rejecting restores its original draft or saved bytes without touching other assets or the
// user's own edits; applied decisions undo and redo as one atomic group; ACP file-edit permission
// requests map into the same queue; the review panel drives it all.
#include "changeset.h"
#include "changeset_review.h"
#include "core.h"
#include "revision.h"
#include "session.h"
#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

using namespace nova;
using namespace nova::mcp;
using Status = ChangeEntry::Status;

namespace {
const QString A = "assets/minecraft/textures/block/a.png", B = "assets/minecraft/textures/block/b.png",
              C = "assets/minecraft/textures/block/c.png", D = "assets/minecraft/textures/block/d.png";

QImage solid(QColor color) {
    QImage image(16, 16, QImage::Format_ARGB32);
    image.fill(color);
    return image;
}
QByteArray read(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}
QByteArray png(QColor color) {
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    solid(color).save(&buffer, "PNG");
    return bytes;
}
int indexOf(const ChangesetQueue &queue, const QString &path) {
    const auto &entries = queue.current().entries;
    for (int i = 0; i < entries.size(); ++i)
        if (entries[i].path == path)
            return i;
    return -1;
}
} // namespace

class ChangesetTest : public QObject {
    Q_OBJECT
    QTemporaryDir temp;
    QString root;
    DocumentSession session;
    std::shared_ptr<Document> a, b;
    std::unique_ptr<ProjectChangesetStore> store;
    std::unique_ptr<ChangesetQueue> queue;

    // An agent's committed edit, as the MCP commit wrapper records it.
    void agentPaints(const std::shared_ptr<Document> &doc, const QString &path, QColor color) {
        queue->beforeEdit(path);
        QVERIFY(session.replacePixels(doc, doc->activeLayer(), solid(color), "Agent edit"));
        queue->afterEdit(path, "nova.texture.edit", "Filled");
    }
    void agentWrites(const QString &path, const QByteArray &bytes, bool created = false) {
        if (!created)
            queue->beforeEdit(path);
        QVERIFY(atomicWrite(root + '/' + path, bytes, Revision::read(root + '/' + path)));
        queue->afterEdit(path, created ? "nova.asset.create" : "nova.pack.bootstrap", {}, created);
    }

  private slots:
    void init() {
        root = QDir(temp.path()).filePath(QString("pack-%1").arg(QDateTime::currentMSecsSinceEpoch()));
        QVERIFY(QDir().mkpath(root + "/assets/minecraft/textures/block"));
        QFile meta(root + "/pack.mcmeta");
        QVERIFY(meta.open(QIODevice::WriteOnly));
        meta.write(R"({"pack":{"pack_format":75,"description":"t"}})");
        meta.close();
        for (const auto &[path, color] : {std::pair{A, QColor(Qt::red)}, {B, QColor(Qt::green)}, {C, QColor(Qt::blue)}})
            QVERIFY(solid(color).save(root + '/' + path));
        for (const auto &doc : std::vector(session.all()))
            session.close(doc);
        session.setProject(root);
        a = session.open(root + '/' + A);
        b = session.open(root + '/' + B);
        QVERIFY(a && b);
        store = std::make_unique<ProjectChangesetStore>(root, &session);
        queue = std::make_unique<ChangesetQueue>(store.get());
    }
    void cleanup() {
        queue.reset();
        store.reset();
    }

    void groupsAgentEditsAndRejectsPerAsset() {
        const auto originalC = read(root + '/' + C);
        queue->begin("MCP", "Test Agent");
        agentPaints(a, A, Qt::yellow);
        agentPaints(b, B, Qt::magenta);
        agentPaints(b, B, Qt::cyan); // a second edit of the same asset keeps one entry
        agentWrites(C, png(Qt::black));
        agentWrites(D, png(Qt::white), true);
        queue->beforeEdit("assets/minecraft/textures/block/e.png"); // a call that failed: never listed
        queue->end();
        const auto &set = queue->current();
        QCOMPARE(set.entries.size(), 4);
        QCOMPARE(set.source, QString("MCP"));
        QCOMPARE(set.agent, QString("Test Agent"));
        QVERIFY(!set.running);
        QCOMPARE(set.count(Status::Pending), 4);
        const auto &bEntry = set.entries[indexOf(*queue, B)];
        QCOMPARE(bEntry.edits, 2);
        QCOMPARE(bEntry.beforeImage.pixel(0, 0), QColor(Qt::green).rgba());
        QCOMPARE(bEntry.afterImage.pixel(0, 0), QColor(Qt::cyan).rgba());
        QVERIFY(!set.entries[indexOf(*queue, D)].before.exists);

        // Rejecting B moves only B's draft back to its original, clean state.
        const int aCursor = a->historyCursor();
        QVERIFY(queue->reject(indexOf(*queue, B)));
        QCOMPARE(b->image.pixel(0, 0), QColor(Qt::green).rgba());
        QVERIFY(!b->modified());
        QCOMPARE(a->image.pixel(0, 0), QColor(Qt::yellow).rgba());
        QCOMPARE(a->historyCursor(), aCursor);
        // Rejecting a saved file restores its exact bytes; a created file is removed.
        QVERIFY(queue->reject(indexOf(*queue, C)));
        QCOMPARE(read(root + '/' + C), originalC);
        QVERIFY(queue->reject(indexOf(*queue, D)));
        QVERIFY(!QFileInfo::exists(root + '/' + D));
        QString error;
        QVERIFY(!queue->apply(&error));
        QVERIFY(error.contains("every asset"));
        QVERIFY(queue->accept(indexOf(*queue, A)));
        // Changing one's mind: accepting B again puts the agent's version back.
        QVERIFY(queue->accept(indexOf(*queue, B)));
        QCOMPARE(b->image.pixel(0, 0), QColor(Qt::cyan).rgba());
        QVERIFY(queue->reject(indexOf(*queue, B)));
        QCOMPARE(b->image.pixel(0, 0), QColor(Qt::green).rgba());
        QCOMPARE(queue->current().count(Status::Accepted), 1);
        QCOMPARE(queue->current().count(Status::Rejected), 3);
        QVERIFY(queue->apply(&error));
        QVERIFY(queue->current().entries.isEmpty());
        QVERIFY(queue->canUndo());
        QCOMPARE(queue->undoGroups(), 1);
    }

    void newDraftDoesNotBlockUndoOfExistingTextures() {
        QString error;
        queue->begin("ACP", {});
        auto draft = DocumentSession::newRaster(root + '/' + D, solid(Qt::blue), "Pixel art", 1, 1, false, &error);
        QVERIFY2(draft && session.adopt(draft), qPrintable(error));
        queue->afterEdit(D, "nova.texture.create_png", {}, true);
        agentPaints(a, A, Qt::yellow);
        QCOMPARE(queue->acceptAll(), 2);
        QVERIFY(queue->apply());
        QVERIFY2(queue->undo(&error), qPrintable(error));
        QCOMPARE(a->image.pixel(0, 0), QColor(Qt::red).rgba());
        QCOMPARE(draft->image.pixel(0, 0), QColor(Qt::blue).rgba());
        QVERIFY(draft->modified());
        QVERIFY(!QFileInfo::exists(root + '/' + D));
        QVERIFY(queue->redo());
        QCOMPARE(a->image.pixel(0, 0), QColor(Qt::yellow).rgba());
    }

    void appliedChangesetUndoesAndRedoesAsOneGroup() {
        const auto originalC = read(root + '/' + C);
        const auto agentC = png(Qt::black);
        queue->begin("MCP", {});
        agentPaints(a, A, Qt::yellow);
        agentWrites(C, agentC);
        QCOMPARE(queue->acceptAll(), 2);
        QVERIFY(queue->apply());
        QVERIFY(queue->undo());
        QCOMPARE(a->image.pixel(0, 0), QColor(Qt::red).rgba());
        QVERIFY(!a->modified());
        QCOMPARE(read(root + '/' + C), originalC);
        QVERIFY(!queue->canUndo());
        QVERIFY(queue->canRedo());
        QVERIFY(queue->redo());
        QCOMPARE(a->image.pixel(0, 0), QColor(Qt::yellow).rgba());
        QCOMPARE(read(root + '/' + C), agentC);

        // All or nothing: a file changed since the group was applied stops the whole undo.
        const auto user = png(Qt::gray);
        QVERIFY(atomicWrite(root + '/' + C, user, Revision::read(root + '/' + C)));
        QString error;
        QVERIFY(!queue->undo(&error));
        QVERIFY(error.contains(C));
        QCOMPARE(a->image.pixel(0, 0), QColor(Qt::yellow).rgba());
        QCOMPARE(read(root + '/' + C), user);
    }

    void neverOverwritesTheUsersOwnEdits() {
        queue->begin("MCP", {});
        agentPaints(a, A, Qt::yellow);
        QVERIFY(session.replacePixels(a, a->activeLayer(), solid(Qt::white), "User edit"));
        QString error;
        QVERIFY(!queue->reject(0, &error));
        QVERIFY(error.contains("changed since"));
        QCOMPARE(a->image.pixel(0, 0), QColor(Qt::white).rgba());
        QCOMPARE(queue->current().entries[0].status, Status::Pending);
        // A user edit between two agent edits: the asset is no longer the agent's alone to revert.
        agentPaints(a, A, Qt::cyan);
        QVERIFY(!queue->current().entries[0].contiguous);
        QVERIFY(!queue->reject(0, &error));
        QVERIFY(error.contains("outside the agent"));
        QCOMPARE(a->image.pixel(0, 0), QColor(Qt::cyan).rgba());
        // Rejecting the other asset still works.
        agentPaints(b, B, Qt::magenta);
        QVERIFY(queue->reject(indexOf(*queue, B)));
        QCOMPARE(b->image.pixel(0, 0), QColor(Qt::green).rgba());
        QCOMPARE(a->image.pixel(0, 0), QColor(Qt::cyan).rgba());
    }

    void acpPermissionsMapIntoTheQueue() {
        const QJsonObject params{
            {"sessionId", "s"},
            {"toolCall", QJsonObject{{"toolCallId", "t1"}, {"title", "Write a.png"}, {"kind", "edit"},
                                     {"locations", QJsonArray{QJsonObject{{"path", root + '/' + A}}}},
                                     {"rawInput", QJsonObject{{"path", "../outside.png"}, {"file_path", B}}}}},
            {"options", QJsonArray{QJsonObject{{"optionId", "yes"}, {"name", "Allow"}, {"kind", "allow_once"}},
                                   QJsonObject{{"optionId", "always"}, {"name", "Always"}, {"kind", "allow_always"}},
                                   QJsonObject{{"optionId", "no"}, {"name", "Reject"}, {"kind", "reject_once"}}}}};
        const auto proposal = proposalFromPermission(params, root);
        QVERIFY(proposal.edits);
        QCOMPARE(proposal.paths, (QStringList{A, B}));
        QCOMPARE(proposal.allowOption, QString("yes"));
        QCOMPARE(proposal.rejectOption, QString("no"));
        QCOMPARE(proposal.allowing, (QStringList{"yes", "always"}));
        auto reading = params;
        auto tool = reading["toolCall"].toObject();
        tool["kind"] = "read";
        reading["toolCall"] = tool;
        QVERIFY(!queue->addPermission(7, reading, root)); // not an edit: the agent window asks as before
        QVERIFY(queue->current().entries.isEmpty());

        QSignalSpy decided(queue.get(), &ChangesetQueue::permissionDecided);
        QVERIFY(queue->addPermission(8, params, root));
        QCOMPARE(queue->current().source, QString("ACP"));
        QCOMPARE(queue->current().entries.size(), 2);
        QVERIFY(queue->current().entries[0].proposal());
        // Allowing one path answers the agent once for the whole request.
        QVERIFY(queue->accept(indexOf(*queue, A)));
        QCOMPARE(decided.size(), 1);
        QCOMPARE(decided.first().at(0).toJsonValue(), QJsonValue(8));
        QCOMPARE(decided.first().at(1).toString(), QString("yes"));
        QCOMPARE(queue->current().count(Status::Accepted), 2);
        // The agent then edits through Nova's MCP tools: the same entry now needs review.
        agentPaints(a, A, Qt::yellow);
        const auto &entry = queue->current().entries[indexOf(*queue, A)];
        QCOMPARE(entry.status, Status::Pending);
        QCOMPARE(entry.edits, 1);
        QVERIFY(!entry.proposal());
        QVERIFY(queue->reject(indexOf(*queue, A)));
        QCOMPARE(a->image.pixel(0, 0), QColor(Qt::red).rgba());

        // Answered in the agent window instead: the queue follows.
        QVERIFY(queue->addPermission(9, params, root));
        queue->permissionSettled(9, "no");
        QCOMPARE(queue->current().entries[indexOf(*queue, B)].status, Status::Rejected);
        QCOMPARE(decided.size(), 1);
        QVERIFY(queue->addPermission(10, params, root));
        queue->permissionSettled(10, "always");
        QCOMPARE(queue->current().entries[indexOf(*queue, B)].status, Status::Accepted);
        // Rejecting from the queue sends the reject option; a withdrawn request leaves no proposal.
        QVERIFY(queue->addPermission(11, params, root));
        QVERIFY(queue->reject(indexOf(*queue, B)));
        QCOMPARE(decided.last().at(1).toString(), QString("no"));
        QVERIFY(queue->addPermission(12, params, root));
        queue->withdrawPermissions();
        QCOMPARE(indexOf(*queue, B), -1); // never edited: gone
        QVERIFY(indexOf(*queue, A) >= 0);  // edited: stays for review
        QVERIFY(!queue->current().entries[indexOf(*queue, A)].proposal());
    }

    void reviewPanelDrivesTheQueue() {
        ChangesetReviewPanel panel(queue.get());
        auto list = panel.findChild<QListWidget *>("changesetEntries");
        auto apply = panel.findChild<QPushButton *>("changesetApply");
        auto undo = panel.findChild<QPushButton *>("changesetUndo");
        QCOMPARE(list->count(), 0);
        QVERIFY(!apply->isEnabled());
        queue->begin("ACP", "opencode");
        agentPaints(a, A, Qt::yellow);
        agentPaints(b, B, Qt::magenta);
        QCOMPARE(list->count(), 2);
        QVERIFY(panel.findChild<QLabel *>("changesetSummary")->text().contains("2 pending"));
        QVERIFY(!panel.findChild<QLabel *>("changesetBefore")->pixmap().isNull());
        QVERIFY(!panel.findChild<QLabel *>("changesetAfter")->pixmap().isNull());
        list->setCurrentRow(indexOf(*queue, B));
        panel.findChild<QPushButton *>("changesetReject")->click();
        QCOMPARE(b->image.pixel(0, 0), QColor(Qt::green).rgba());
        QVERIFY(!apply->isEnabled());
        panel.findChild<QPushButton *>("changesetAcceptAll")->click();
        QCOMPARE(b->image.pixel(0, 0), QColor(Qt::magenta).rgba()); // accepted again
        QVERIFY(apply->isEnabled());
        apply->click();
        QCOMPARE(list->count(), 0);
        QVERIFY(undo->isEnabled());
        undo->click();
        QCOMPARE(a->image.pixel(0, 0), QColor(Qt::red).rgba());
        QCOMPARE(b->image.pixel(0, 0), QColor(Qt::green).rgba());
        QVERIFY(panel.findChild<QPushButton *>("changesetRedo")->isEnabled());
    }
};

QTEST_MAIN(ChangesetTest)
#include "changeset_test.moc"
