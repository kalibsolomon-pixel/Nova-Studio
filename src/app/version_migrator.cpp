// SPDX-License-Identifier: GPL-3.0-or-later
#include "version_migrator.h"
#include "index.h"
#include "project_config.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QUuid>
#include <algorithm>

namespace nova::migrate {
namespace {
constexpr qint64 JsonLimit = 2 * 1024 * 1024;
constexpr qint64 FileLimit = 64LL * 1024 * 1024;
constexpr qint64 TotalLimit = 512LL * 1024 * 1024;
constexpr int ScanLimit = 20000, ActionLimit = 5000;
const QString Journals = ".nova/migrations/";

QString hex(const QByteArray &bytes) { return QString::fromLatin1(bytes.toHex()); }
QByteArray sha(const QByteArray &bytes) { return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256); }
bool fail(QString *error, const QString &text) {
    if (error)
        *error = text;
    return false;
}
// A project-relative path inside the pack: valid components and no link anywhere on the way.
bool resolve(const QString &root, const QString &relative, QString *absolute, QString *error = nullptr) {
    // pack.mcmeta is the one file that lives at the top of the pack.
    if (relative != "pack.mcmeta" && !validProjectPath(relative))
        return fail(error, "Unsafe path " + relative.left(120));
    const auto base = QFileInfo(root).canonicalFilePath();
    if (base.isEmpty())
        return fail(error, "The project folder is unavailable");
    auto path = base;
    for (const auto &part : relative.split('/')) {
        path += '/' + part;
        if (QFileInfo::exists(path) && reparsePoint(path))
            return fail(error, "Linked paths are never changed: " + relative.left(120));
    }
    *absolute = path;
    return true;
}
std::unique_ptr<QIODevice> openProject(const QString &root, const QString &relative, qint64 limit) {
    QString path;
    if (!resolve(root, relative, &path))
        return nullptr;
    auto file = std::make_unique<QFile>(path);
    if (!QFileInfo(path).isFile() || QFileInfo(path).size() > limit || !file->open(QIODevice::ReadOnly))
        return nullptr;
    return file;
}
QByteArray readAll(const std::function<std::unique_ptr<QIODevice>(const QString &)> &reader, const QString &root,
                   const QString &relative, qint64 limit, bool *ok) {
    auto input = reader ? reader(relative) : openProject(root, relative, limit);
    *ok = input && input->size() <= limit;
    return *ok ? input->readAll() : QByteArray();
}
QByteArray toJson(const QJsonObject &object) { return QJsonDocument(object).toJson(); }

// ---- rules ---------------------------------------------------------------------------------------
struct IdMap {
    QHash<QString, QString> textures, models; // "ns:path" -> "ns:path"
    bool empty() const { return textures.isEmpty() && models.isEmpty(); }
};
bool referenceKey(const QString &key) { return key == "parent" || key == "model" || key == "sprite" || key == "texture"; }
QString full(const QString &id) { return id.contains(':') ? id : "minecraft:" + id; }
// Rewrites reference strings (parent, model, sprite, texture and the entries of a textures map) that
// name a moved vanilla path. `bindings` says that this object is a textures map.
int rewrite(QJsonValue &value, const IdMap &map, bool bindings, int depth) {
    if (depth > 64)
        return 0;
    int changed = 0;
    if (value.isArray()) {
        auto array = value.toArray();
        for (qsizetype i = 0; i < array.size(); ++i) {
            QJsonValue item = array[i];
            changed += rewrite(item, map, false, depth + 1);
            array[i] = item;
        }
        value = array;
    } else if (value.isObject()) {
        auto object = value.toObject();
        for (auto it = object.begin(); it != object.end(); ++it) {
            QJsonValue item = it.value();
            if (item.isString()) {
                const auto text = item.toString();
                if (!(bindings || referenceKey(it.key())) || text.startsWith('#'))
                    continue;
                const bool model = it.key() == "parent" || it.key() == "model";
                const auto &table = model ? map.models : map.textures;
                const auto found = table.constFind(full(text));
                if (found == table.cend())
                    continue;
                // A reference written without a namespace keeps that form when the target is vanilla too.
                item = text.contains(':') || !found->startsWith("minecraft:") ? *found : found->mid(10);
                it.value() = item;
                ++changed;
            } else {
                changed += rewrite(item, map, it.key() == "textures", depth + 1);
                it.value() = item;
            }
        }
        value = object;
    }
    return changed;
}
// 26.3 removed element "shade": shade:true disappears and shade:false becomes an upward direction
// override (the rule pack validation reports for that target). Going back reverses what it can.
int migrateShade(QJsonObject &model, bool forward, QStringList *review) {
    auto elements = model["elements"].toArray();
    int changed = 0;
    for (qsizetype i = 0; i < elements.size(); ++i) {
        auto element = elements[i].toObject();
        if (forward && element["shade"].isBool()) {
            const bool shade = element["shade"].toBool();
            element.remove("shade");
            if (!shade)
                element["shade_direction_override"] = "up";
            ++changed;
        } else if (!forward && element.contains("shade_direction_override")) {
            if (element["shade_direction_override"] == "up") {
                element.remove("shade_direction_override");
                element["shade"] = false;
                ++changed;
            } else if (review) {
                *review << QString("element %1 uses shade_direction_override %2, which the older format cannot express")
                               .arg(i).arg(element["shade_direction_override"].toString().left(32));
            }
        }
        elements[i] = element;
    }
    if (changed)
        model["elements"] = elements;
    return changed;
}
QString extensionless(const QString &path) { return path.left(path.lastIndexOf('.')); }
// assets/<ns>/<kind>/<rest> -> {ns, kind, rest}
bool splitAsset(const QString &path, QString *ns, QString *kind, QString *rest) {
    const auto parts = path.split('/');
    if (parts.size() < 4 || parts[0] != "assets")
        return false;
    *ns = parts[1];
    *kind = parts[2];
    *rest = parts.mid(3).join('/');
    return true;
}
bool vanillaPath(const QString &path) {
    QString ns, kind, rest;
    return splitAsset(path, &ns, &kind, &rest) && ns == "minecraft" &&
           (kind == "textures" || kind == "models" || kind == "items" || kind == "blockstates");
}
// One rename per path the vanilla baselines show as removed: the same file content under a new
// name, else the only same-named file added.
QMap<QString, QString> detectMoves(const BaselineTree &from, const BaselineTree &to) {
    QMap<QString, QString> moves;
    QStringList removed, added;
    for (auto it = from.files.begin(); it != from.files.end(); ++it)
        if (vanillaPath(it.key()) && !to.files.contains(it.key()))
            removed << it.key();
    for (auto it = to.files.begin(); it != to.files.end(); ++it)
        if (vanillaPath(it.key()) && !from.files.contains(it.key()))
            added << it.key();
    QMultiHash<QString, QString> addedByHash, addedByName, removedByName;
    for (const auto &path : added) {
        addedByHash.insert(to.files.value(path), path);
        addedByName.insert(QFileInfo(path).fileName(), path);
    }
    for (const auto &path : removed)
        removedByName.insert(QFileInfo(path).fileName(), path);
    QSet<QString> taken;
    for (const auto &path : removed) {
        QString target;
        const auto sameContent = addedByHash.values(from.files.value(path));
        if (sameContent.size() == 1 && !from.files.value(path).isEmpty())
            target = sameContent.first();
        else {
            const auto name = QFileInfo(path).fileName();
            const auto candidates = addedByName.values(name);
            // Only an unambiguous pairing, and only within the same kind of asset.
            QString kind, ignored, rest;
            splitAsset(path, &ignored, &kind, &rest);
            if (candidates.size() == 1 && removedByName.count(name) == 1 &&
                candidates.first().split('/').value(2) == kind)
                target = candidates.first();
        }
        if (!target.isEmpty() && !taken.contains(target)) {
            taken.insert(target);
            moves.insert(path, target);
        }
    }
    return moves;
}
void block(Action &action, const QSet<QString> &blocked) {
    if (!action.automatic() || !(blocked.contains(action.file) || (!action.target.isEmpty() && blocked.contains(action.target))))
        return;
    action.kind = Action::Kind::Review;
    action.rule = "open_unsaved_document";
    action.detail = "This file has unsaved edits in Nova. Save or close it, then plan again.";
    action.result.clear();
}
} // namespace

QString kindName(Action::Kind kind) {
    switch (kind) {
    case Action::Kind::UpdateMetadata: return "update_metadata";
    case Action::Kind::UpdateJson: return "update_json";
    case Action::Kind::Move: return "move";
    case Action::Kind::Review: return "review";
    }
    return {};
}
QJsonObject Action::json() const {
    QJsonObject row{{"kind", kindName(kind)}, {"file", file}, {"rule", rule}, {"detail", detail}, {"automatic", automatic()}};
    if (!target.isEmpty())
        row["target"] = target;
    return row;
}
int Plan::count(Action::Kind kind) const {
    return int(std::count_if(actions.begin(), actions.end(), [&](const Action &a) { return a.kind == kind; }));
}
int Plan::automaticActions() const {
    return int(std::count_if(actions.begin(), actions.end(), [](const Action &a) { return a.automatic(); }));
}
QString Plan::id() const {
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData((from + '>' + to).toUtf8());
    for (const auto &a : actions) {
        hash.addData((kindName(a.kind) + '|' + a.file + '|' + a.target + '|' + a.rule + '|' + a.sha256).toUtf8());
        hash.addData(a.result);
    }
    return hex(hash.result());
}
QJsonObject Plan::json(int limit) const {
    QJsonArray rows;
    for (const auto &action : actions)
        if (rows.size() < limit)
            rows.append(action.json());
    QJsonObject counts{{"update_metadata", count(Action::Kind::UpdateMetadata)}, {"update_json", count(Action::Kind::UpdateJson)},
                       {"move", count(Action::Kind::Move)}, {"review", count(Action::Kind::Review)}};
    return {{"from", from}, {"to", to}, {"planId", id()}, {"baselineUsed", baselineUsed}, {"counts", counts},
            {"automatic", automaticActions()}, {"actions", rows}, {"truncated", actions.size() > rows.size()},
            {"notes", QJsonArray::fromStringList(notes)}, {"filesInspected", filesInspected}};
}

QJsonObject metadataFor(const QJsonObject &existing, const GameVersion &version, const QString &description,
                        bool extendRange) {
    auto document = existing;
    auto pack = existing["pack"].toObject();
    const auto text = pack.value("description");
    if (!text.isString() && !text.isObject() && !text.isArray())
        pack["description"] = description.isEmpty() ? QString("Nova Studio resource pack") : description;
    const auto oldLow = PackFormat::parse(pack.contains("min_format") ? pack.value("min_format") : pack.value("pack_format"));
    pack["pack_format"] = version.format.major;
    if (version.format.major >= 65) {
        auto low = version.format;
        if (extendRange && oldLow && *oldLow < low)
            low = *oldLow;
        pack["min_format"] = low.json();
        pack["max_format"] = version.format.json();
        pack.remove("supported_formats"); // forbidden from format 65
    } else {
        pack.remove("min_format");
        pack.remove("max_format");
    }
    document["pack"] = pack;
    return document;
}
QString detectVersion(const QJsonObject &metadata) {
    const auto pack = metadata["pack"].toObject();
    const auto low = PackFormat::parse(pack.contains("min_format") ? pack.value("min_format") : pack.value("pack_format"));
    const auto high = PackFormat::parse(pack.contains("max_format") ? pack.value("max_format") : pack.value("pack_format"), true);
    if (!low || !high)
        return {};
    for (const auto &version : gameVersions()) // newest first
        if (*low <= version.format && version.format <= *high)
            return version.id;
    return {};
}

Plan planMigration(const QString &root, const Options &options) {
    Plan plan;
    plan.root = root;
    plan.to = options.to;
    auto canceled = [&] { return options.cancel && options.cancel->load(); };
    const GameVersion *target = nullptr;
    for (const auto &version : gameVersions())
        if (version.id == options.to)
            target = &version;
    if (!target) {
        plan.error = "Choose a Minecraft version Nova knows how to target.";
        return plan;
    }
    const QSet<QString> blocked(options.blocked.begin(), options.blocked.end());
    bool ok = false;
    const auto metadataBytes = readAll(options.reader, root, "pack.mcmeta", JsonLimit, &ok);
    QJsonObject metadata;
    bool metadataPresent = ok;
    if (ok) {
        QJsonParseError parse;
        const auto document = QJsonDocument::fromJson(metadataBytes, &parse);
        if (parse.error != QJsonParseError::NoError || !document.isObject()) {
            plan.error = "pack.mcmeta is not valid JSON. Fix it first (Problems > Fix) and plan again.";
            return plan;
        }
        metadata = document.object();
    }
    plan.from = options.from.isEmpty() ? detectVersion(metadata) : options.from;
    if (plan.from.isEmpty())
        plan.notes << "pack.mcmeta declares no format Nova recognizes, so the source version is unknown; "
                      "only the metadata and version-independent rules are planned.";
    if (plan.from == plan.to)
        plan.notes << "The pack already declares this version; only checks that do not depend on it are listed.";

    // pack.mcmeta
    {
        const auto updated = metadataFor(metadata, *target, {}, options.extendRange);
        if (!metadataPresent || updated != metadata) {
            Action action;
            action.kind = Action::Kind::UpdateMetadata;
            action.file = "pack.mcmeta";
            action.rule = "pack_format";
            action.sha256 = metadataPresent ? hex(sha(metadataBytes)) : QString();
            action.result = toJson(updated);
            const auto pack = updated["pack"].toObject();
            action.detail = QString(metadataPresent ? "Declare format %1" : "Create metadata declaring format %1")
                                .arg(target->format.major >= 65 ? target->format.text() : QString::number(target->format.major));
            if (options.extendRange && pack.contains("min_format"))
                action.detail += " (range keeps the lowest format the pack declares)";
            if (!Project::validateMetadata(action.result).isEmpty()) {
                plan.error = "Nova could not produce valid pack metadata for this version.";
                return plan;
            }
            plan.actions.append(action);
        }
        const auto overlays = metadata["overlays"].toObject()["entries"].toArray();
        bool legacyOverlay = false;
        for (const auto &entry : overlays)
            legacyOverlay |= entry.toObject().contains("formats");
        if (legacyOverlay && target->format.major >= 65)
            plan.actions.append({Action::Kind::Review, "pack.mcmeta", {}, "overlay_formats",
                "Overlay entries use \"formats\"; from format 65 they declare min_format and max_format. Update each entry by hand.",
                {}, {}});
    }

    // Move and reference rules over the pack's files.
    const bool useBaselines = options.fromTree.available() && options.toTree.available() &&
                              options.fromTree.version == plan.from && options.toTree.version == plan.to;
    QMap<QString, QString> moves;
    if (useBaselines) {
        plan.baselineUsed = true;
        moves = detectMoves(options.fromTree, options.toTree);
    } else if (!plan.from.isEmpty() && plan.from != plan.to) {
        plan.notes << "No verified vanilla baseline is cached for both versions, so renamed vanilla paths cannot be detected. "
                      "Download the baselines in Resources > Vanilla Baseline and plan again to include them.";
    }
    const auto index = Index::scan(root, options.cancel);
    QStringList files;
    for (const auto &file : index.files)
        if (!file.startsWith(".nova/"))
            files << file;
    if (files.size() > ScanLimit) {
        plan.notes << QString("Only the first %1 files were inspected.").arg(ScanLimit);
        files = files.mid(0, ScanLimit);
    }
    const QSet<QString> present(files.begin(), files.end());
    IdMap ids;
    QSet<QString> moved;
    QVector<Action> moveActions;
    // References to a renamed vanilla file are updated whether or not the pack carries a copy of it.
    for (auto it = moves.begin(); it != moves.end(); ++it) {
        QString ns, kind, rest, ns2, kind2, rest2;
        splitAsset(it.key(), &ns, &kind, &rest);
        splitAsset(it.value(), &ns2, &kind2, &rest2);
        if (kind == "textures" && kind2 == "textures" && it.key().endsWith(".png") && it.value().endsWith(".png"))
            ids.textures.insert("minecraft:" + extensionless(rest), "minecraft:" + extensionless(rest2));
        if (kind == "models" && kind2 == "models" && it.key().endsWith(".json") && it.value().endsWith(".json"))
            ids.models.insert("minecraft:" + extensionless(rest), "minecraft:" + extensionless(rest2));
    }
    for (auto it = moves.begin(); it != moves.end(); ++it) {
        if (!present.contains(it.key()))
            continue;
        Action action;
        action.kind = Action::Kind::Move;
        action.file = it.key();
        action.target = it.value();
        action.rule = "path_moved";
        action.detail = QString("Vanilla moved this file between %1 and %2").arg(plan.from, plan.to);
        if (present.contains(action.target) || !validProjectPath(action.target)) {
            action.kind = Action::Kind::Review;
            action.rule = "move_blocked";
            action.detail = QString("Vanilla moved this file to %1, which already exists in the pack or cannot be used.")
                                .arg(action.target);
        } else {
            bool read = false;
            const auto bytes = readAll(options.reader, root, action.file, FileLimit, &read);
            if (!read) {
                action.kind = Action::Kind::Review;
                action.rule = "unreadable";
                action.detail = "The file could not be read safely, so it was not planned for a move.";
            } else {
                action.sha256 = hex(sha(bytes));
                moved.insert(action.file);
            }
        }
        moveActions.append(action);
    }
    // A moved texture takes its animation sidecar with it.
    for (const auto &action : QVector<Action>(moveActions)) {
        const auto sidecar = action.file + ".mcmeta";
        if (action.kind != Action::Kind::Move || !action.file.endsWith(".png") || !present.contains(sidecar) || moved.contains(sidecar))
            continue;
        Action companion = action;
        companion.file = sidecar;
        companion.target = action.target + ".mcmeta";
        companion.rule = "path_moved_sidecar";
        bool read = false;
        const auto bytes = readAll(options.reader, root, sidecar, FileLimit, &read);
        if (!read || present.contains(companion.target)) {
            companion.kind = Action::Kind::Review;
            companion.rule = "move_blocked";
            companion.detail = "The animation metadata of a moved texture cannot move with it.";
        } else {
            companion.sha256 = hex(sha(bytes));
            companion.detail = "Animation metadata follows its texture";
            moved.insert(sidecar);
        }
        moveActions.append(companion);
    }
    // Vanilla-namespace files that vanished from the target without a counterpart are flagged.
    if (useBaselines)
        for (const auto &file : files)
            if (vanillaPath(file) && options.fromTree.files.contains(file) && !options.toTree.files.contains(file) &&
                !moved.contains(file) && !file.endsWith(".mcmeta") && !moves.contains(file))
                plan.actions.append({Action::Kind::Review, file, {}, "path_removed",
                    QString("This file exists in the %1 baseline but not in %2 and has no matching new path; "
                            "Minecraft %2 will ignore it unless you rename it by hand.").arg(plan.from, plan.to), {}, {}});

    const bool shadeForward = plan.to == "26.3" && plan.from != "26.3" && !plan.from.isEmpty();
    const bool shadeBackward = plan.from == "26.3" && plan.to != "26.3";
    int ordinal = 0;
    for (const auto &file : files) {
        if (canceled()) {
            plan.canceled = true;
            break;
        }
        QString ns, kind, rest;
        if (!file.endsWith(".json") || !splitAsset(file, &ns, &kind, &rest) ||
            (kind != "models" && kind != "blockstates" && kind != "items"))
            continue;
        ++plan.filesInspected;
        ++ordinal;
        bool read = false;
        const auto bytes = readAll(options.reader, root, file, JsonLimit, &read);
        QJsonParseError parse;
        const auto document = read ? QJsonDocument::fromJson(bytes, &parse) : QJsonDocument();
        if (!read || parse.error != QJsonParseError::NoError || !document.isObject())
            continue; // pack validation reports unreadable and malformed files
        auto object = document.object();
        QStringList rules, review;
        if (kind == "models") {
            int changed = 0;
            if (shadeForward || shadeBackward) {
                changed = migrateShade(object, shadeForward, &review);
                if (changed)
                    rules << "shade_migration";
            }
            if (object["overrides"].isArray() && !object["overrides"].toArray().isEmpty())
                plan.actions.append({Action::Kind::Review, file, {}, "model_overrides",
                    "Model \"overrides\" are not read by item definitions (Java 1.21.4 and later). Move the predicates to assets/"
                    + ns + "/items/ by hand.", {}, {}});
        }
        if (!ids.empty()) {
            QJsonValue value = object;
            if (rewrite(value, ids, false, 0)) {
                object = value.toObject();
                rules << "reference_updated";
            }
        }
        for (const auto &note : review)
            plan.actions.append({Action::Kind::Review, file, {}, "shade_direction_override", note, {}, {}});
        if (rules.isEmpty())
            continue;
        Action action;
        action.kind = Action::Kind::UpdateJson;
        action.file = file;
        action.rule = rules.join(',');
        action.sha256 = hex(sha(bytes));
        action.result = toJson(object);
        action.detail = rules.contains("shade_migration") && rules.contains("reference_updated")
            ? "Update shading fields and references to moved vanilla paths"
            : rules.contains("shade_migration") ? "Replace the removed element \"shade\" field"
                                               : "Point references at the moved vanilla paths";
        plan.actions.append(action);
        if (plan.actions.size() > ActionLimit) {
            plan.notes << QString("The plan was cut off at %1 actions; apply it and plan again for the rest.").arg(ActionLimit);
            break;
        }
    }
    plan.actions += moveActions; // updates first, then moves: an updated file may move afterwards
    for (auto &action : plan.actions)
        block(action, blocked);
    return plan;
}

namespace {
struct Step {
    QString kind, file, target, originalName, originalSha, resultSha;
    bool done = false;
};
QJsonObject stepJson(const Step &step) {
    return {{"kind", step.kind}, {"file", step.file}, {"target", step.target}, {"original", step.originalName},
            {"original_sha256", step.originalSha}, {"result_sha256", step.resultSha}, {"done", step.done}};
}
Step stepFrom(const QJsonObject &o) {
    return {o["kind"].toString(), o["file"].toString(), o["target"].toString(), o["original"].toString(),
            o["original_sha256"].toString(), o["result_sha256"].toString(), o["done"].toBool()};
}
bool writeManifest(const QString &path, const QString &state, const QVector<Step> &steps, const QString &error,
                   Revision *revision, QString *failure) {
    QJsonArray rows;
    for (const auto &step : steps)
        rows.append(stepJson(step));
    QJsonObject manifest{{"schema", 1}, {"kind", "migration"}, {"state", state}, {"steps", rows}};
    if (!error.isEmpty())
        manifest["error"] = error;
    if (!atomicWrite(path, QJsonDocument(manifest).toJson(), *revision, failure))
        return false;
    *revision = Revision::read(path);
    return true;
}
// Undoes steps in reverse order, each only over exactly the content the run wrote. Verification
// replays the steps on a virtual file state first, so the check covers chains (update, then move).
bool undoSteps(const QString &root, const QString &folder, const QVector<Step> &steps, QString *error, QStringList *files) {
    QMap<QString, QString> virtualHash; // path -> hash, "" absent
    auto currentHash = [&](const QString &relative) -> QString {
        if (virtualHash.contains(relative))
            return virtualHash.value(relative);
        QString path;
        if (!resolve(root, relative, &path, nullptr) || !QFileInfo::exists(path))
            return {};
        const auto revision = Revision::read(path, FileLimit);
        return revision.exists && revision.readable ? hex(revision.hash) : QStringLiteral("?");
    };
    for (qsizetype i = steps.size() - 1; i >= 0; --i) {
        const auto &step = steps[i];
        if (!step.done)
            continue;
        if (step.kind == "move") {
            if (currentHash(step.target) != step.resultSha)
                return fail(error, "Recovery conflict (changed since the migration): " + step.target);
            if (!currentHash(step.file).isEmpty())
                return fail(error, "Recovery conflict (the original path is in use again): " + step.file);
            virtualHash[step.target] = {};
            virtualHash[step.file] = step.originalSha;
        } else {
            if (currentHash(step.file) != step.resultSha)
                return fail(error, "Recovery conflict (changed since the migration): " + step.file);
            virtualHash[step.file] = step.originalSha; // empty: the run created the file
        }
    }
    for (qsizetype i = steps.size() - 1; i >= 0; --i) {
        const auto &step = steps[i];
        if (!step.done)
            continue;
        QString source, destination;
        if (!resolve(root, step.file, &source, error) || (step.kind == "move" && !resolve(root, step.target, &destination, error)))
            return false;
        if (step.kind != "move" && step.originalName.isEmpty()) { // created by the run
            if (!QFile::remove(source))
                return fail(error, "Could not remove " + step.file);
            if (files)
                *files << step.file;
            continue;
        }
        QFile original(folder + '/' + step.originalName);
        if (step.originalName.isEmpty() || !original.open(QIODevice::ReadOnly) || original.size() > FileLimit)
            return fail(error, "Original copy unavailable for " + step.file);
        const auto bytes = original.readAll();
        if (hex(sha(bytes)) != step.originalSha)
            return fail(error, "Original copy checksum mismatch for " + step.file);
        if (step.kind == "move") {
            if (!atomicWrite(source, bytes, Revision{}, error) || !QFile::remove(destination))
                return fail(error, error && !error->isEmpty() ? *error : "Could not restore " + step.file);
        } else if (!atomicWrite(source, bytes, Revision::read(source, FileLimit), error)) {
            return false;
        }
        if (files) {
            *files << step.file;
            if (!step.target.isEmpty())
                *files << step.target;
        }
    }
    return true;
}
} // namespace

Report executeMigration(const Plan &plan, const ExecuteOptions &options) {
    Report report;
    if (!plan.error.isEmpty() || plan.root.isEmpty()) {
        report.error = plan.error.isEmpty() ? "There is no plan to apply" : plan.error;
        return report;
    }
    QVector<const Action *> todo;
    for (const auto &action : plan.actions)
        if (action.automatic())
            todo << &action;
    if (todo.isEmpty()) {
        report.complete = true;
        return report;
    }
    // Everything is verified before the first write: stale sources and taken destinations stop the run.
    qint64 total = 0;
    QSet<QString> destinations;
    for (const auto *action : todo) {
        QString path, error;
        if (!resolve(plan.root, action->file, &path, &error)) {
            report.error = error;
            return report;
        }
        const auto revision = Revision::read(path, FileLimit);
        if (action->sha256.isEmpty()) { // pack.mcmeta that did not exist
            if (revision.exists) {
                report.error = action->file + " was created after the plan was made; plan again.";
                return report;
            }
            continue;
        }
        if (!revision.exists || !revision.readable || hex(revision.hash) != action->sha256) {
            report.error = action->file + " changed after the plan was made; plan again.";
            return report;
        }
        total += revision.size;
        if (action->kind == Action::Kind::Move) {
            QString destination;
            if (!resolve(plan.root, action->target, &destination, &error) || QFileInfo::exists(destination) ||
                destinations.contains(action->target)) {
                report.error = error.isEmpty() ? action->target + " is already in use; plan again." : error;
                return report;
            }
            destinations.insert(action->target);
        }
    }
    if (total > TotalLimit) {
        report.error = "The files to migrate exceed the 512 MiB journal budget; migrate a smaller pack.";
        return report;
    }
    const auto journal = Journals + QUuid::createUuid().toString(QUuid::WithoutBraces);
    QString error;
    if (!ensureProjectDirectory(plan.root, journal + "/manifest.json", &error)) {
        report.error = error.isEmpty() ? "Cannot create the migration journal" : error;
        return report;
    }
    QString folder;
    if (!resolve(plan.root, journal, &folder, &error)) {
        report.error = error;
        return report;
    }
    QVector<Step> steps;
    // Journal first: the original of every file the run will change. A file moved after an update
    // is journaled as the updated content it will have when its turn comes.
    QMap<QString, QByteArray> pending;
    for (qsizetype i = 0; i < todo.size(); ++i) {
        const auto *action = todo[i];
        const bool move = action->kind == Action::Kind::Move;
        Step step{move ? "move" : "update", action->file, action->target, {}, {}, {}, false};
        QByteArray bytes;
        if (!action->sha256.isEmpty()) {
            if (pending.contains(action->file)) {
                bytes = pending.value(action->file);
            } else {
                QString path;
                resolve(plan.root, action->file, &path);
                QFile input(path);
                if (!input.open(QIODevice::ReadOnly)) {
                    report.error = "Cannot read " + action->file;
                    return report;
                }
                bytes = input.readAll();
            }
            step.originalName = QString::number(i) + ".original";
            step.originalSha = hex(sha(bytes));
            if ((options.fault && options.fault("backup", int(i))) ||
                !atomicWrite(folder + '/' + step.originalName, bytes, Revision{}, &error)) {
                report.error = error.isEmpty() ? "Cannot write the migration journal" : error;
                return report;
            }
        }
        step.resultSha = move ? step.originalSha : hex(sha(action->result));
        if (move) {
            pending.remove(action->file);
            pending[action->target] = bytes;
        } else {
            pending[action->file] = action->result;
        }
        steps.append(step);
    }
    const auto manifestPath = folder + "/manifest.json";
    Revision manifestRevision;
    if (!writeManifest(manifestPath, "prepared", steps, {}, &manifestRevision, &error)) {
        report.error = error;
        return report;
    }
    // Apply in plan order (updates, then moves); a failure restores what already changed.
    qsizetype failedAt = -1;
    for (qsizetype i = 0; i < todo.size() && failedAt < 0; ++i) {
        const auto *action = todo[i];
        QString path, destination, failure;
        resolve(plan.root, action->file, &path);
        bool ok = true;
        if (options.fault && options.fault("write", int(i)))
            ok = false, failure = "Injected write failure";
        else if (action->kind == Action::Kind::Move) {
            QFile input(path);
            ok = input.open(QIODevice::ReadOnly) && resolve(plan.root, action->target, &destination, &failure) &&
                 ensureProjectDirectory(plan.root, action->target, &failure);
            QByteArray bytes;
            if (ok) {
                bytes = input.readAll();
                input.close();
                ok = atomicWrite(destination, bytes, Revision{}, &failure);
            }
            // The copy is verified before the original goes away.
            if (ok)
                ok = Revision::read(destination, FileLimit).hash == sha(bytes);
            if (ok && options.fault && options.fault("remove", int(i)))
                ok = false, failure = "Injected remove failure";
            else if (ok)
                ok = QFile::remove(path);
            if (!ok && failure.isEmpty())
                failure = "Could not move " + action->file;
        } else {
            ok = atomicWrite(path, action->result, action->sha256.isEmpty() ? Revision{} : Revision::read(path, FileLimit), &failure);
        }
        if (!ok) {
            failedAt = i;
            report.error = failure.isEmpty() ? "Could not write " + action->file : failure;
            break;
        }
        steps[i].done = true;
        QString ignored;
        writeManifest(manifestPath, "prepared", steps, {}, &manifestRevision, &ignored);
    }
    if (failedAt >= 0) {
        // A move that failed after writing its copy leaves a stray destination; remove it if it is ours.
        if (todo[failedAt]->kind == Action::Kind::Move) {
            QString destination;
            if (resolve(plan.root, todo[failedAt]->target, &destination) && QFileInfo::exists(destination) &&
                hex(Revision::read(destination, FileLimit).hash) == steps[failedAt].resultSha)
                QFile::remove(destination);
        }
        QString undoError;
        const bool restored = undoSteps(plan.root, folder, steps, &undoError, nullptr);
        QString ignored;
        writeManifest(manifestPath, restored ? "rolled_back" : "partial", steps, report.error, &manifestRevision, &ignored);
        if (!restored)
            report.error += "; recovery stopped: " + undoError + " (journal " + journal + ")";
        report.journal = restored ? QString() : journal;
        return report;
    }
    if (!writeManifest(manifestPath, "complete", steps, {}, &manifestRevision, &error)) {
        report.error = error;
        report.journal = journal;
        return report;
    }
    report.complete = true;
    report.journal = journal;
    report.applied = int(todo.size());
    for (const auto *action : todo) {
        report.files << action->file;
        if (!action->target.isEmpty())
            report.files << action->target;
    }
    return report;
}

bool rollbackMigration(const QString &root, const QString &journal, QString *error, QStringList *files) {
    if (!journal.startsWith(Journals) || journal.mid(Journals.size()).contains('/'))
        return fail(error, "Expected a migration journal");
    QString folder;
    if (!resolve(root, journal, &folder, error))
        return false;
    QFile input(folder + "/manifest.json");
    if (!input.open(QIODevice::ReadOnly) || input.size() > JsonLimit)
        return fail(error, "Journal unavailable");
    const auto manifest = QJsonDocument::fromJson(input.readAll()).object();
    input.close();
    if (manifest["schema"].toInt() != 1 || manifest["kind"] != "migration")
        return fail(error, "Unknown journal");
    if (manifest["state"] == "rolled_back")
        return fail(error, "This migration was already rolled back");
    QVector<Step> steps;
    for (const auto &value : manifest["steps"].toArray())
        steps.append(stepFrom(value.toObject()));
    if (!undoSteps(root, folder, steps, error, files))
        return false;
    Revision revision = Revision::read(folder + "/manifest.json");
    return writeManifest(folder + "/manifest.json", "rolled_back", steps, {}, &revision, error);
}
QString latestMigrationJournal(const QString &root) {
    QString base;
    if (!resolve(root, Journals.chopped(1), &base) || !QFileInfo(base).isDir())
        return {};
    QString newest;
    QDateTime newestTime;
    for (const auto &name : QDir(base).entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks)) {
        QFile input(base + '/' + name + "/manifest.json");
        if (!input.open(QIODevice::ReadOnly) || input.size() > JsonLimit)
            continue;
        const auto manifest = QJsonDocument::fromJson(input.readAll()).object();
        const auto time = QFileInfo(input).lastModified();
        if (manifest["kind"] == "migration" && manifest["state"] == "complete" && (newest.isEmpty() || time > newestTime)) {
            newest = Journals + name;
            newestTime = time;
        }
    }
    return newest;
}
} // namespace nova::migrate
