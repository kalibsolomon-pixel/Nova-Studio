// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Agent changesets: what one agent run (an MCP client's edits, or an ACP prompt turn) changed in the
// pack, one entry per asset, for the user to accept or reject asset by asset. MCP commits edits as
// before; the queue records each asset's state before the agent first touched it and after its
// latest edit. Rejecting moves only that asset back, and only while nothing else changed it since,
// so other drafts and the user's own edits are never overwritten. Applying the decisions makes the
// accepted assets one undo group that rolls back, and forward, all at once or not at all.
//
// ACP tool permission requests that name pack files join the same changeset as proposals: deciding
// one in the queue answers the agent.
#include <QImage>
#include <QJsonObject>
#include <QJsonValue>
#include <QMap>
#include <QObject>
#include <QStringList>
#include <QUuid>
#include <functional>
#include <memory>

namespace nova {
class Document;
class DocumentSession;
namespace mc {
class ModelEdit;
}
} // namespace nova

namespace nova::mcp {

// One asset at one moment: its saved file and, when open, its draft.
struct AssetState {
    bool exists = false;      // the saved file
    bool readable = true;     // bytes were read (false: larger than the restore budget)
    QByteArray bytes, digest; // saved content and its SHA-256
    QUuid draft;              // the open draft's instance; null when none is open
    quint64 serial = 0;       // the draft's change serial
    int cursor = -1;          // the draft's history position
    QImage pixels;            // a raster draft's composite
    QJsonObject model;        // a model draft's JSON
    // The same file content and the same unchanged draft.
    bool same(const AssetState &other) const;
};
// A small picture of the state: the draft's pixels, or the saved PNG.
QImage stateThumbnail(const AssetState &state, int edge = 64);

class ChangesetStore {
  public:
    virtual ~ChangesetStore() = default;
    virtual AssetState capture(const QString &path) = 0;
    // Moves the asset from `from`, its current state, to `to`, an earlier or later state of the run.
    virtual bool restore(const QString &path, const AssetState &from, const AssetState &to, QString *error) = 0;
    // A rendered 3D view for models; null when not applicable.
    virtual QImage modelPreview(const QString &path) {
        Q_UNUSED(path);
        return {};
    }
};

// Saved files under Scope containment (atomic, revision-checked writes), raster drafts in a
// DocumentSession (moved through their own history) and, through hooks, model drafts.
class ProjectChangesetStore : public ChangesetStore {
  public:
    ProjectChangesetStore(QString root, DocumentSession *session);
    void setRoot(const QString &projectRoot) { root = projectRoot; }
    std::function<std::shared_ptr<mc::ModelEdit>(const QString &path)> modelDraft;
    // One history step of a model draft (default: ModelEdit::undo or redo); the editor republishes it.
    std::function<bool(const std::shared_ptr<mc::ModelEdit> &, bool redo)> modelStep;
    std::function<QImage(const QString &path)> renderModel;
    std::function<void(const QString &path)> restored; // refresh views and the index
    AssetState capture(const QString &path) override;
    bool restore(const QString &path, const AssetState &from, const AssetState &to, QString *error) override;
    QImage modelPreview(const QString &path) override;
    static constexpr qint64 ByteLimit = 32LL * 1024 * 1024;

  private:
    std::shared_ptr<Document> raster(const QString &path) const;
    bool moveDraft(const QString &path, const AssetState &from, const AssetState &to, QString *error);
    bool writeFile(const QString &path, const AssetState &to, QString *error);
    QString root;
    DocumentSession *session;
};

struct ChangeEntry {
    enum class Status { Pending, Accepted, Rejected };
    QString path, summary, error;
    QStringList tools;
    AssetState before, after, current; // current: the state the queue last left the asset in
    QImage beforeImage, afterImage, modelBefore, modelAfter;
    Status status = Status::Pending;
    int edits = 0;
    bool contiguous = true; // no other change came between the agent's edits
    bool savedSinceCreation = false;
    // ACP proposals: the permission request this entry answers.
    QJsonValue permission;
    QString allowOption, rejectOption;
    QStringList allowing; // every option id that allows (answers given in the agent window)
    bool proposal() const { return permission.isString() || permission.isDouble(); }
    bool newDocument() const {
        return edits && !before.exists && before.draft.isNull() && !after.draft.isNull();
    }
};
QString statusText(ChangeEntry::Status status);

struct Changeset {
    QString id, source, agent; // source: "MCP" or "ACP"
    QList<ChangeEntry> entries;
    bool running = false; // the agent run is still adding edits
    int count(ChangeEntry::Status status) const;
};

// What an ACP session/request_permission asks for, in changeset terms.
struct PermissionProposal {
    QStringList paths; // pack paths (project-relative) the tool call names
    QString title, kind, allowOption, rejectOption;
    QStringList allowing; // every allow_once and allow_always option id
    bool edits = false;   // an edit, deletion or move of files
};
PermissionProposal proposalFromPermission(const QJsonObject &params, const QString &projectRoot);

class ChangesetQueue : public QObject {
    Q_OBJECT
  public:
    explicit ChangesetQueue(ChangesetStore *store, QObject *parent = nullptr);
    // Starts grouping an agent run; continues the current changeset while it has entries to review.
    void begin(const QString &source, const QString &agent);
    void end(); // the run finished; its entries stay for review
    // Around each committed agent edit of one asset.
    void beforeEdit(const QString &path);
    void discardedDraft(const QString &path, const QUuid &instance);
    void savedDraft(const QUuid &instance);
    void afterEdit(const QString &path, const QString &tool, const QString &summary = {}, bool created = false);
    // ACP: a permission request that edits pack files becomes pending proposals. False when it names
    // none (the caller keeps asking in its own way).
    bool addPermission(const QJsonValue &requestId, const QJsonObject &params, const QString &projectRoot);
    // Answered elsewhere (the agent window's own card); an empty option dismissed it.
    void permissionSettled(const QJsonValue &requestId, const QString &optionId);
    void permissionWithdrawn(const QJsonValue &requestId);
    void withdrawPermissions(); // the turn or session ended: unanswered requests are void

    bool accept(int index, QString *error = nullptr);
    bool reject(int index, QString *error = nullptr);
    int acceptAll(QStringList *errors = nullptr, bool pendingOnly = false);
    int rejectAll(QStringList *errors = nullptr, bool pendingOnly = false);
    // Closes the changeset once every entry is decided: the accepted ones become one undo group.
    bool apply(QString *error = nullptr);
    bool canUndo() const;
    bool canRedo() const;
    bool undo(QString *error = nullptr); // the last applied group, atomically
    bool redo(QString *error = nullptr);
    void clear(); // a project change: nothing carries over
    const Changeset &current() const { return set; }
    int undoGroups() const;

  signals:
    void changed();
    void closeDraft(QString path, QUuid instance);
    void permissionDecided(const QJsonValue &requestId, const QString &optionId);

  private:
    struct Group {
        QString id, title;
        QList<ChangeEntry> entries;
        bool undone = false;
    };
    int find(const QString &path) const;
    void decidePermission(QJsonValue id, bool allow); // by value: entries holding the id are cleared
    bool moveAll(QList<ChangeEntry> &entries, bool back, QString *error);
    ChangesetStore *store;
    Changeset set;
    QList<Group> groups;                // oldest first, bounded
    QMap<QString, ChangeEntry> staged;  // captured before an edit that has not reported back yet
    int serial = 0;
};

} // namespace nova::mcp
