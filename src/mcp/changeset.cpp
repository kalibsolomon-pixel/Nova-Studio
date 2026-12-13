// SPDX-License-Identifier: GPL-3.0-or-later
#include "changeset.h"
#include "core.h"
#include "edit.h"
#include "revision.h"
#include "scope.h"
#include "session.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>

namespace nova::mcp {
namespace {
constexpr qsizetype GroupLimit = 16;

bool isModel(const QString &path) {
    return path.endsWith(".json") && path.contains("/models/");
}

// A pack path named by an agent: project-relative, inside the project, and a logical asset.
QString packPath(QString path, const QString &root) {
    path = QDir::fromNativeSeparators(path.trimmed());
    if (path.isEmpty())
        return {};
    if (QDir::isAbsolutePath(path)) {
        if (root.isEmpty())
            return {};
        path = QDir(root).relativeFilePath(path);
    }
    path = QDir::cleanPath(path);
    return logicalAsset(path) ? path : QString();
}
} // namespace

bool AssetState::same(const AssetState &other) const {
    return exists == other.exists && digest == other.digest && draft == other.draft && serial == other.serial;
}

QImage stateThumbnail(const AssetState &state, int edge) {
    QImage image = state.pixels;
    if (image.isNull() && state.exists && state.readable)
        image = QImage::fromData(state.bytes);
    if (image.isNull())
        return {};
    if (image.width() > edge || image.height() > edge)
        image = image.scaled(edge, edge, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    return image;
}

ProjectChangesetStore::ProjectChangesetStore(QString projectRoot, DocumentSession *documents)
    : root(std::move(projectRoot)), session(documents) {}

std::shared_ptr<Document> ProjectChangesetStore::raster(const QString &path) const {
    if (session)
        for (const auto &doc : session->all())
            if (doc->path == root + '/' + path)
                return doc;
    return {};
}

AssetState ProjectChangesetStore::capture(const QString &path) {
    AssetState state;
    Scope scope(root);
    if (auto file = scope.open(path)) {
        state.exists = true;
        state.readable = file->size() <= ByteLimit;
        QCryptographicHash hash(QCryptographicHash::Sha256);
        while (!file->atEnd()) {
            const auto chunk = file->read(1 << 20);
            if (chunk.isEmpty())
                break;
            hash.addData(chunk);
            if (state.readable)
                state.bytes += chunk;
        }
        state.digest = hash.result();
    }
    if (const auto doc = raster(path)) {
        state.draft = doc->instanceId();
        state.serial = doc->changeSerial();
        state.cursor = doc->historyCursor();
        state.pixels = doc->image;
    } else if (const auto model = modelDraft ? modelDraft(path) : nullptr) {
        state.draft = model->instanceId();
        state.serial = model->changeSerial();
        state.cursor = model->historyCursor();
        state.model = model->authoritative();
    }
    return state;
}

bool ProjectChangesetStore::moveDraft(const QString &path, const AssetState &from, const AssetState &to,
                                      QString *error) {
    const auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return false;
    };
    if (from.draft != to.draft) {
        if (to.draft.isNull())
            return fail("Nova keeps the agent's draft of " + path +
                        " open. Close it without saving to discard it.");
        return fail("The draft of " + path + " was closed or reopened since the agent's edit.");
    }
    if (from.draft.isNull())
        return true;
    if (const auto doc = raster(path); doc && doc->instanceId() == from.draft) {
        if (doc->strokeOpen())
            return fail("Finish the current stroke on " + path + " first.");
        session->jump(doc, to.cursor);
        if (doc->historyCursor() == to.cursor && doc->image == to.pixels)
            return true;
        session->jump(doc, from.cursor);
        return fail("The history of " + path + " no longer reaches the agent's edit.");
    }
    if (const auto model = modelDraft ? modelDraft(path) : nullptr; model && model->instanceId() == from.draft) {
        if (model->previewing())
            return fail("Finish the current preview of " + path + " first.");
        const auto step = [this, &model](bool redo) { return modelStep ? modelStep(model, redo) : redo ? model->redo() : model->undo(); };
        const auto seek = [&](int cursor) {
            while (model->historyCursor() > cursor && step(false)) {
            }
            while (model->historyCursor() < cursor && step(true)) {
            }
        };
        seek(to.cursor);
        if (model->historyCursor() == to.cursor && model->authoritative() == to.model)
            return true;
        seek(from.cursor);
        return fail("The history of " + path + " no longer reaches the agent's edit.");
    }
    return fail("The draft of " + path + " is no longer open.");
}

bool ProjectChangesetStore::writeFile(const QString &path, const AssetState &to, QString *error) {
    const auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return false;
    };
    Scope scope(root);
    const auto absolute = root + '/' + path;
    bool present = false;
    {
        auto handle = scope.open(path); // closed again before the file is replaced or removed
        present = bool(handle);
    }
    if (!present && !scope.vacant(path))
        return fail(path + " failed project containment.");
    if (!to.exists) {
        if (present && !QFile::remove(absolute))
            return fail("Nova could not remove " + path + ".");
        return true;
    }
    if (!to.readable)
        return fail(path + " is too large to restore.");
    QString writeError;
    if (!atomicWrite(absolute, to.bytes, Revision::read(absolute), &writeError))
        return fail("Nova could not restore " + path + (writeError.isEmpty() ? QString() : ": " + writeError));
    return true;
}

bool ProjectChangesetStore::restore(const QString &path, const AssetState &from, const AssetState &to,
                                    QString *error) {
    if (!moveDraft(path, from, to, error))
        return false;
    if ((from.exists != to.exists || from.digest != to.digest) && !writeFile(path, to, error)) {
        moveDraft(path, capture(path), from, nullptr); // the draft follows the file: put it back
        return false;
    }
    if (restored)
        restored(path);
    return true;
}

QImage ProjectChangesetStore::modelPreview(const QString &path) {
    return renderModel && isModel(path) ? renderModel(path) : QImage();
}

QString statusText(ChangeEntry::Status status) {
    switch (status) {
    case ChangeEntry::Status::Pending: return "Pending";
    case ChangeEntry::Status::Accepted: return "Accepted";
    case ChangeEntry::Status::Rejected: return "Rejected";
    }
    return {};
}

int Changeset::count(ChangeEntry::Status status) const {
    return int(std::count_if(entries.begin(), entries.end(), [status](const auto &e) { return e.status == status; }));
}

PermissionProposal proposalFromPermission(const QJsonObject &params, const QString &projectRoot) {
    PermissionProposal proposal;
    const auto tool = params["toolCall"].toObject();
    proposal.kind = tool["kind"].toString();
    proposal.title = tool["title"].toString("Tool call").simplified().left(160);
    proposal.edits = proposal.kind == "edit" || proposal.kind == "delete" || proposal.kind == "move";
    QStringList named;
    for (const auto &location : tool["locations"].toArray())
        named << location.toObject()["path"].toString();
    const auto input = tool["rawInput"].toObject();
    for (const auto key : {"path", "file", "filePath", "file_path", "destination", "newPath"})
        named << input[key].toString();
    for (const auto &value : named)
        if (const auto path = packPath(value.left(2048), projectRoot); !path.isEmpty() && !proposal.paths.contains(path))
            proposal.paths << path;
    QString allowAlways, rejectAlways;
    for (const auto &entry : params["options"].toArray()) {
        const auto option = entry.toObject();
        const auto id = option["optionId"].toString(), kind = option["kind"].toString();
        if (kind.startsWith("allow_") && !id.isEmpty())
            proposal.allowing << id;
        if (kind == "allow_once" && proposal.allowOption.isEmpty())
            proposal.allowOption = id;
        else if (kind == "allow_always" && allowAlways.isEmpty())
            allowAlways = id;
        else if (kind == "reject_once" && proposal.rejectOption.isEmpty())
            proposal.rejectOption = id;
        else if (kind == "reject_always" && rejectAlways.isEmpty())
            rejectAlways = id;
    }
    // "Always" answers only when the agent offers nothing narrower: the queue decides one request.
    if (proposal.allowOption.isEmpty())
        proposal.allowOption = allowAlways;
    if (proposal.rejectOption.isEmpty())
        proposal.rejectOption = rejectAlways;
    return proposal;
}

ChangesetQueue::ChangesetQueue(ChangesetStore *changes, QObject *parent) : QObject(parent), store(changes) {}

int ChangesetQueue::find(const QString &path) const {
    for (qsizetype i = 0; i < set.entries.size(); ++i)
        if (set.entries[i].path == path)
            return int(i);
    return -1;
}

void ChangesetQueue::begin(const QString &source, const QString &agent) {
    if (set.entries.isEmpty() && !set.running) {
        set = {};
        set.id = QString::number(++serial);
        set.source = source;
    } else if (source == "ACP") {
        set.source = source; // an ACP agent edits through Nova's MCP bridge
    }
    if (!agent.isEmpty())
        set.agent = agent;
    set.running = true;
    emit changed();
}

void ChangesetQueue::end() {
    if (!std::exchange(set.running, false))
        return;
    emit changed();
}

void ChangesetQueue::beforeEdit(const QString &path) {
    if (path.isEmpty())
        return;
    if (!set.running)
        begin("MCP", {});
    const auto state = store->capture(path);
    const int index = find(path);
    if (index < 0) {
        ChangeEntry entry; // listed once afterEdit reports a change
        entry.path = path;
        entry.before = entry.current = state;
        entry.beforeImage = stateThumbnail(state);
        entry.modelBefore = store->modelPreview(path);
        staged.insert(path, std::move(entry));
        return;
    }
    auto &entry = set.entries[index];
    if (!state.same(entry.current))
        entry.contiguous = false; // the user or another tool changed it between the agent's edits
}

void ChangesetQueue::afterEdit(const QString &path, const QString &tool, const QString &summary, bool created) {
    if (path.isEmpty())
        return;
    if (!set.running)
        begin("MCP", {});
    int index = find(path);
    const auto state = store->capture(path);
    if (index < 0) {
        auto entry = staged.take(path);
        if (entry.path.isEmpty() && !created)
            return; // beforeEdit never saw it: nothing to compare with
        entry.path = path; // a created asset without beforeEdit: before is "absent"
        if (state.same(entry.current))
            return; // the call changed nothing
        set.entries.append(std::move(entry));
        index = int(set.entries.size() - 1);
    }
    auto &entry = set.entries[index];
    if (state.same(entry.current))
        return;
    entry.after = entry.current = state;
    entry.afterImage = stateThumbnail(state);
    entry.modelAfter = store->modelPreview(path);
    ++entry.edits;
    if (!tool.isEmpty() && !entry.tools.contains(tool))
        entry.tools << tool;
    if (!summary.isEmpty())
        entry.summary = summary.left(300);
    entry.status = ChangeEntry::Status::Pending; // new edits need a new decision
    entry.error.clear();
    emit changed();
}

void ChangesetQueue::discardedDraft(const QString &path, const QUuid &instance) {
    const auto index = find(path);
    if (index < 0)
        return;
    const auto &entry = set.entries.at(index);
    if (entry.newDocument() && !entry.proposal() && !entry.after.exists && entry.after.draft == instance) {
        set.entries.removeAt(index);
        emit changed();
    }
}

void ChangesetQueue::savedDraft(const QUuid &instance) {
    for (auto &entry : set.entries)
        if (entry.newDocument() && !entry.after.exists && entry.after.draft == instance && !entry.savedSinceCreation) {
            entry.savedSinceCreation = true;
            emit changed();
            return;
        }
}

bool ChangesetQueue::addPermission(const QJsonValue &requestId, const QJsonObject &params, const QString &projectRoot) {
    const auto proposal = proposalFromPermission(params, projectRoot);
    if (!proposal.edits || proposal.paths.isEmpty() || proposal.allowOption.isEmpty() ||
        proposal.rejectOption.isEmpty())
        return false;
    begin("ACP", {});
    for (const auto &path : proposal.paths) {
        int index = find(path);
        if (index < 0) {
            ChangeEntry entry;
            entry.path = path;
            entry.before = entry.current = store->capture(path);
            entry.beforeImage = stateThumbnail(entry.before);
            entry.modelBefore = store->modelPreview(path);
            set.entries.append(std::move(entry));
            index = int(set.entries.size() - 1);
        }
        auto &entry = set.entries[index];
        entry.permission = requestId;
        entry.allowOption = proposal.allowOption;
        entry.rejectOption = proposal.rejectOption;
        entry.allowing = proposal.allowing;
        entry.status = ChangeEntry::Status::Pending;
        entry.summary = "Requested: " + proposal.title;
        if (!entry.tools.contains(proposal.kind))
            entry.tools << proposal.kind;
    }
    emit changed();
    return true;
}

void ChangesetQueue::decidePermission(QJsonValue id, bool allow) {
    QString option;
    for (auto &entry : set.entries)
        if (entry.permission == id) {
            option = allow ? entry.allowOption : entry.rejectOption;
            entry.permission = QJsonValue();
            if (!entry.edits)
                entry.status = allow ? ChangeEntry::Status::Accepted : ChangeEntry::Status::Rejected;
        }
    if (!option.isEmpty())
        emit permissionDecided(id, option);
}

void ChangesetQueue::permissionSettled(const QJsonValue &requestId, const QString &optionId) {
    if (optionId.isEmpty())
        return permissionWithdrawn(requestId);
    bool found = false;
    for (auto &entry : set.entries)
        if (entry.permission == requestId) {
            found = true;
            const bool allowed = entry.allowing.contains(optionId);
            entry.permission = QJsonValue();
            if (!entry.edits)
                entry.status = allowed ? ChangeEntry::Status::Accepted : ChangeEntry::Status::Rejected;
        }
    if (found)
        emit changed();
}

void ChangesetQueue::permissionWithdrawn(const QJsonValue &requestId) {
    set.entries.removeIf([&](const auto &e) { return e.permission == requestId && !e.edits; });
    for (auto &entry : set.entries)
        if (entry.permission == requestId)
            entry.permission = QJsonValue();
    emit changed();
}

void ChangesetQueue::withdrawPermissions() {
    QList<QJsonValue> ids;
    for (const auto &entry : set.entries)
        if (entry.proposal() && !ids.contains(entry.permission))
            ids << entry.permission;
    for (const auto &id : ids)
        permissionWithdrawn(id);
}

bool ChangesetQueue::accept(int index, QString *error) {
    if (index < 0 || index >= set.entries.size())
        return false;
    auto &entry = set.entries[index];
    if (entry.proposal()) {
        decidePermission(entry.permission, true);
        entry.status = ChangeEntry::Status::Accepted;
        emit changed();
        return true;
    }
    if (entry.status == ChangeEntry::Status::Rejected && entry.edits) {
        // Rejected earlier: put the agent's version back, if nothing changed it since.
        QString problem;
        if (!store->capture(entry.path).same(entry.current))
            problem = entry.path + " changed since it was rejected.";
        else if (store->restore(entry.path, entry.current, entry.after, &problem))
            entry.current = entry.after = store->capture(entry.path);
        if (!problem.isEmpty()) {
            entry.error = problem;
            if (error)
                *error = problem;
            emit changed();
            return false;
        }
    }
    entry.status = ChangeEntry::Status::Accepted;
    entry.error.clear();
    emit changed();
    return true;
}

bool ChangesetQueue::reject(int index, QString *error) {
    if (index < 0 || index >= set.entries.size())
        return false;
    auto &entry = set.entries[index];
    if (entry.proposal()) {
        decidePermission(entry.permission, false);
        entry.status = ChangeEntry::Status::Rejected;
        emit changed();
        return true;
    }
    if (entry.status != ChangeEntry::Status::Rejected && entry.edits) {
        QString problem;
        if (!entry.contiguous)
            problem = entry.path + " was also changed outside the agent's edits. Review it in the editor.";
        else if (!store->capture(entry.path).same(entry.current))
            problem = entry.path + " changed since the agent's edit. Review it in the editor.";
        else if (store->restore(entry.path, entry.current, entry.before, &problem))
            entry.current = store->capture(entry.path);
        if (!problem.isEmpty()) {
            entry.error = problem;
            if (error)
                *error = problem;
            emit changed();
            return false;
        }
    }
    entry.status = ChangeEntry::Status::Rejected;
    entry.error.clear();
    emit changed();
    return true;
}

int ChangesetQueue::acceptAll(QStringList *errors, bool pendingOnly) {
    int done = 0;
    for (int i = 0; i < set.entries.size(); ++i) {
        if (set.entries[i].status == ChangeEntry::Status::Accepted ||
            (pendingOnly && set.entries[i].status != ChangeEntry::Status::Pending))
            continue;
        QString error;
        if (accept(i, &error))
            ++done;
        else if (errors)
            *errors << error;
    }
    return done;
}

int ChangesetQueue::rejectAll(QStringList *errors, bool pendingOnly) {
    int done = 0;
    for (int i = 0; i < set.entries.size(); ++i) {
        if (set.entries[i].status == ChangeEntry::Status::Rejected ||
            (pendingOnly && set.entries[i].status != ChangeEntry::Status::Pending))
            continue;
        QString error;
        if (reject(i, &error))
            ++done;
        else if (errors)
            *errors << error;
    }
    return done;
}

bool ChangesetQueue::apply(QString *error) {
    if (set.count(ChangeEntry::Status::Pending)) {
        if (error)
            *error = "Accept or reject every asset first.";
        return false;
    }
    Group group;
    group.id = set.id;
    group.title = (set.agent.isEmpty() ? set.source : set.agent) + " changeset " + set.id;
    for (const auto &entry : set.entries)
        // New tabs cannot be restored to an absent document through their history.
        // They stay under the editor's explicit close/save prompt.
        if (entry.status == ChangeEntry::Status::Accepted && entry.edits && !entry.newDocument())
            group.entries.append(entry);
    if (!group.entries.isEmpty()) {
        groups.erase(groups.begin() + undoGroups(), groups.end()); // a new group ends the redo branch
        groups.append(std::move(group));
        if (groups.size() > GroupLimit)
            groups.removeFirst();
    }
    set = {};
    staged.clear();
    emit changed();
    return true;
}

int ChangesetQueue::undoGroups() const {
    return int(std::count_if(groups.begin(), groups.end(), [](const auto &g) { return !g.undone; }));
}

bool ChangesetQueue::canUndo() const { return undoGroups() > 0; }
bool ChangesetQueue::canRedo() const { return undoGroups() < groups.size(); }

bool ChangesetQueue::moveAll(QList<ChangeEntry> &entries, bool back, QString *error) {
    // All or nothing: every asset must still be as the group left it before any moves.
    for (const auto &entry : entries)
        if (!store->capture(entry.path).same(entry.current)) {
            if (error)
                *error = entry.path + " changed since the changeset was applied.";
            return false;
        }
    for (qsizetype i = 0; i < entries.size(); ++i) {
        auto &entry = entries[i];
        QString problem;
        if (store->restore(entry.path, entry.current, back ? entry.before : entry.after, &problem)) {
            entry.current = store->capture(entry.path);
            continue;
        }
        for (qsizetype k = i - 1; k >= 0; --k) { // put the moved ones back
            auto &done = entries[k];
            if (store->restore(done.path, done.current, back ? done.after : done.before, nullptr))
                done.current = store->capture(done.path);
        }
        if (error)
            *error = problem;
        return false;
    }
    return true;
}

bool ChangesetQueue::undo(QString *error) {
    const int index = undoGroups() - 1;
    if (index < 0)
        return false;
    if (!moveAll(groups[index].entries, true, error))
        return false;
    groups[index].undone = true;
    emit changed();
    return true;
}

bool ChangesetQueue::redo(QString *error) {
    const int index = undoGroups();
    if (index >= groups.size())
        return false;
    if (!moveAll(groups[index].entries, false, error))
        return false;
    groups[index].undone = false;
    emit changed();
    return true;
}

void ChangesetQueue::clear() {
    set = {};
    staged.clear();
    groups.clear();
    emit changed();
}

} // namespace nova::mcp
