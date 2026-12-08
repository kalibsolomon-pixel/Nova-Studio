// SPDX-License-Identifier: GPL-3.0-or-later
#include "pack_fix.h"
#include "creation.h"
#include "project.h"
#include "validation.h"
#include "version_migrator.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QUuid>
#include <algorithm>
#include <cmath>

namespace nova::mc {
namespace {
constexpr qint64 DocumentLimit = 2 * 1024 * 1024;
constexpr int FileLimit = 64;
const QString Journals = ".nova/repairs/";

bool fail(QString *error, const QString &text) {
    if (error)
        *error = text;
    return false;
}
QString hex(const QByteArray &bytes) { return QString::fromLatin1(bytes.toHex()); }
QByteArray sha(const QByteArray &bytes) { return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256); }

// -- UV bounds ----------------------------------------------------------------------------------
template <typename Visit>
void eachUv(const QJsonObject &model, Visit visit) {
    const auto elements = model["elements"].toArray();
    for (int i = 0; i < elements.size() && i < 4096; ++i) {
        const auto faces = elements[i].toObject()["faces"].toObject();
        for (auto face = faces.begin(); face != faces.end(); ++face) {
            const auto uv = face.value().toObject()["uv"].toArray();
            if (uv.size() != 4)
                continue;
            bool numeric = true;
            for (const auto &value : uv)
                numeric &= value.isDouble();
            if (numeric)
                visit(i, face.key(), uv);
        }
    }
}
bool outside(double value) { return !(value >= 0 && value <= 16); }

// -- Reference separators -----------------------------------------------------------------------
bool referenceKey(const QString &key) {
    return key == "parent" || key == "texture" || key == "model" || key == "sprite";
}
int normalizeSeparators(QJsonValue &value, bool bindings, int depth) {
    if (depth > 64)
        return 0;
    int changed = 0;
    if (value.isArray()) {
        auto array = value.toArray();
        for (qsizetype i = 0; i < array.size(); ++i) {
            QJsonValue item = array[i];
            changed += normalizeSeparators(item, false, depth + 1);
            array[i] = item;
        }
        value = array;
    } else if (value.isObject()) {
        auto object = value.toObject();
        for (auto it = object.begin(); it != object.end(); ++it) {
            QJsonValue item = it.value();
            if (item.isString() && (bindings || referenceKey(it.key()))) {
                if (item.toString().contains('\\')) {
                    item = item.toString().replace('\\', '/');
                    ++changed;
                }
            } else {
                changed += normalizeSeparators(item, it.key() == "textures", depth + 1);
            }
            it.value() = item;
        }
        value = object;
    }
    return changed;
}

// -- Texture variables --------------------------------------------------------------------------
void collectReferences(const QJsonValue &value, QSet<QString> &used, int depth) {
    if (depth > 64)
        return;
    if (value.isString()) {
        if (value.toString().startsWith('#'))
            used.insert(value.toString().mid(1));
    } else if (value.isArray()) {
        for (const auto &item : value.toArray())
            collectReferences(item, used, depth + 1);
    } else if (value.isObject()) {
        const auto object = value.toObject();
        for (auto it = object.begin(); it != object.end(); ++it)
            collectReferences(it.value(), used, depth + 1);
    }
}
bool implicitVariable(const QString &name) {
    static const QRegularExpression layer("^layer\\d+$");
    return name == "particle" || layer.match(name).hasMatch();
}

// -- Animation ----------------------------------------------------------------------------------
bool frameIndex(const QJsonValue &entry, int *index) {
    const auto value = entry.isObject() ? entry.toObject().value("index") : entry;
    if (!value.isDouble() || value.toDouble() != std::floor(value.toDouble()) || std::abs(value.toDouble()) > 1e9)
        return false;
    *index = value.toInt();
    return true;
}
} // namespace

QJsonObject AutoFix::json() const {
    return {{"id", id}, {"description", description}, {"file", file}, {"safe", safe}};
}
int FixBatch::count(const QString &status) const {
    return int(std::count_if(outcomes.begin(), outcomes.end(),
                             [&](const FixOutcome &outcome) { return outcome.status == status; }));
}

int uvOutOfBounds(const QJsonObject &model, QString *firstField) {
    int count = 0;
    eachUv(model, [&](int element, const QString &face, const QJsonArray &uv) {
        for (int i = 0; i < 4; ++i)
            if (outside(uv[i].toDouble())) {
                if (!count && firstField)
                    *firstField = QString("/elements/%1/faces/%2/uv/%3").arg(element).arg(face).arg(i);
                ++count;
            }
    });
    return count;
}
int backslashReferences(const QJsonObject &document) {
    QJsonValue value = document;
    return normalizeSeparators(value, false, 0);
}
int invalidFrameEntries(const QJsonObject &mcmeta, int frameCount) {
    int invalid = 0;
    for (const auto &entry : mcmeta["animation"].toObject()["frames"].toArray()) {
        int index = 0;
        if (!frameIndex(entry, &index) || index < 0 || index >= frameCount)
            ++invalid;
    }
    return invalid;
}
QStringList unusedTextureVariables(const QJsonObject &source, const QJsonObject &resolved) {
    const auto bindings = source["textures"].toObject();
    if (bindings.isEmpty() || resolved["elements"].toArray().isEmpty())
        return {};
    QSet<QString> used;
    collectReferences(resolved["elements"], used, 0);
    // Variables whose binding is another variable keep that variable alive, wherever it is bound.
    const auto inherited = resolved["textures"].toObject();
    QStringList pending = used.values();
    while (!pending.isEmpty()) {
        const auto name = pending.takeLast();
        for (const auto &map : {bindings, inherited}) {
            const auto target = map.value(name);
            const auto text = target.isString() ? target.toString() : target.toObject()["sprite"].toString();
            if (text.startsWith('#') && !used.contains(text.mid(1))) {
                used.insert(text.mid(1));
                pending << text.mid(1);
            }
        }
    }
    QStringList unused;
    for (auto it = bindings.begin(); it != bindings.end(); ++it)
        if (!used.contains(it.key()) && !implicitVariable(it.key()))
            unused << it.key();
    unused.sort();
    return unused;
}
QJsonObject packMetadataFor(const QJsonObject &existing, const QString &version, const QString &description) {
    const GameVersion *target = nullptr;
    for (const auto &candidate : gameVersions())
        if (candidate.id == version || (!target && candidate.id == "1.21.11"))
            target = &candidate;
    return migrate::metadataFor(existing, *target, description);
}

std::optional<FixEffect> applyAutoFix(const AutoFix &fix, const QJsonObject &document, QString *error) {
    FixEffect effect;
    effect.document = document;
    if (fix.id == FixId::ClampUv) {
        auto elements = document["elements"].toArray();
        for (int i = 0; i < elements.size() && i < 4096; ++i) {
            auto element = elements[i].toObject();
            auto faces = element["faces"].toObject();
            for (auto face = faces.begin(); face != faces.end(); ++face) {
                auto object = face.value().toObject();
                auto uv = object["uv"].toArray();
                if (uv.size() != 4)
                    continue;
                bool changed = false;
                for (int c = 0; c < 4; ++c) {
                    if (!uv[c].isDouble() || !outside(uv[c].toDouble()))
                        continue;
                    const double value = uv[c].toDouble();
                    // NaN cannot occur in JSON; infinities clamp like any other out-of-range number.
                    uv[c] = std::clamp(value, 0.0, 16.0);
                    ++effect.changes;
                    changed = true;
                }
                if (changed) {
                    object["uv"] = uv;
                    face.value() = object;
                }
            }
            element["faces"] = faces;
            elements[i] = element;
        }
        effect.document["elements"] = elements;
        effect.summary = QString("Clamped %1 UV value(s) to 0–16").arg(effect.changes);
    } else if (fix.id == FixId::NormalizePaths) {
        QJsonValue value = document;
        effect.changes = normalizeSeparators(value, false, 0);
        effect.document = value.toObject();
        effect.summary = QString("Replaced backslashes in %1 reference(s)").arg(effect.changes);
    } else if (fix.id == FixId::RemoveUnusedTextures) {
        auto bindings = document["textures"].toObject();
        QSet<QString> referenced;
        collectReferences(document["elements"], referenced, 0);
        for (const auto &name : fix.params["variables"].toArray()) {
            const auto key = name.toString();
            // Never drop a variable this document itself still points at.
            if (!bindings.contains(key) || referenced.contains(key))
                continue;
            bindings.remove(key);
            ++effect.changes;
        }
        effect.document["textures"] = bindings;
        effect.summary = QString("Removed %1 unused texture variable(s)").arg(effect.changes);
    } else if (fix.id == FixId::TrimAnimationFrames) {
        const int count = fix.params["frameCount"].toInt();
        auto animation = document["animation"].toObject();
        QJsonArray kept;
        for (const auto &entry : animation["frames"].toArray()) {
            int index = 0;
            if (frameIndex(entry, &index) && index >= 0 && index < count)
                kept.append(entry);
            else
                ++effect.changes;
        }
        if (kept.isEmpty())
            animation.remove("frames"); // without frames Minecraft plays every frame in order
        else
            animation["frames"] = kept;
        effect.document["animation"] = animation;
        effect.summary = QString("Removed %1 playback entr%2 outside the %3 available frame(s)")
                             .arg(effect.changes).arg(effect.changes == 1 ? "y" : "ies").arg(count);
    } else if (fix.id == FixId::RepairPackMetadata || fix.id == FixId::CreatePackMetadata) {
        const bool create = fix.id == FixId::CreatePackMetadata;
        effect.document = packMetadataFor(create ? QJsonObject{} : document, fix.params["version"].toString(),
                                          fix.params["description"].toString());
        effect.changes = effect.document == document ? 0 : 1;
        effect.summary = create ? "Created pack.mcmeta for Minecraft " + fix.params["version"].toString()
                                : "Repaired the pack format fields for Minecraft " + fix.params["version"].toString();
    } else {
        fail(error, "Unknown autofix " + fix.id);
        return std::nullopt;
    }
    if (!effect.changes) {
        fail(error, "The fix would change nothing");
        return std::nullopt;
    }
    return effect;
}

namespace {
struct Target {
    QString file, path;
    Revision revision;
    QByteArray original, result;
    bool create = false;
    QVector<qsizetype> outcomes; // indexes into FixBatch::outcomes
    qsizetype applied = 0;
};
bool writeManifest(const QString &path, const QJsonObject &manifest, Revision *revision, QString *error) {
    if (!atomicWrite(path, QJsonDocument(manifest).toJson(), *revision, error))
        return false;
    *revision = Revision::read(path);
    return true;
}
// Puts back what a batch replaced, but only over the content this batch wrote.
bool restore(const QString &root, const QJsonArray &entries, const QString &folder, QString *error) {
    struct Step {
        QString path;
        bool existed;
        QByteArray original;
        Revision current;
    };
    QVector<Step> steps;
    for (const auto &value : entries) {
        const auto entry = value.toObject();
        Step step;
        if (entry["written"].isBool() && !entry["written"].toBool())
            continue;
        if (!safeDestination(root, entry["path"].toString(), &step.path, error))
            return false;
        step.existed = entry["existed"].toBool();
        step.current = Revision::read(step.path, DocumentLimit);
        if (!step.current.exists) {
            if (!step.existed)
                continue; // already gone
            return fail(error, "Recovery conflict (file removed): " + entry["path"].toString());
        }
        if (!step.current.readable || hex(step.current.hash) != entry["result_sha256"].toString())
            return fail(error, "Recovery conflict (changed since the fix): " + entry["path"].toString());
        if (step.existed) {
            QFile original(folder + '/' + entry["original"].toString());
            if (!original.open(QIODevice::ReadOnly) || original.size() > DocumentLimit)
                return fail(error, "Original copy unavailable for " + entry["path"].toString());
            step.original = original.readAll();
            if (hex(sha(step.original)) != entry["original_sha256"].toString())
                return fail(error, "Original copy checksum mismatch for " + entry["path"].toString());
        }
        steps.append(step);
    }
    for (const auto &step : steps)
        if (step.existed ? !atomicWrite(step.path, step.original, step.current, error) : !QFile::remove(step.path))
            return fail(error, error && !error->isEmpty() ? *error : "Could not restore " + step.path);
    return true;
}
} // namespace

FixBatch applyFixes(const QString &root, const QVector<Diagnostic> &diagnostics, bool dryRun) {
    FixBatch batch;
    batch.dryRun = dryRun;
    QMap<QString, Target> targets;
    QStringList order;
    QSet<QString> seen;
    for (const auto &d : diagnostics) {
        if (!d.fix.valid())
            continue;
        const auto key = d.file + '\n' + d.fix.id;
        if (seen.contains(key)) {
            batch.outcomes.append({d.file, d.fix.id, "skipped", "Already covered by another finding", 0});
            continue;
        }
        seen.insert(key);
        auto &target = targets[d.file];
        if (target.file.isEmpty()) {
            target.file = d.file;
            target.revision = d.revision;
            order << d.file;
        }
        target.outcomes.append(batch.outcomes.size());
        batch.outcomes.append({d.file, d.fix.id, "skipped", {}, 0});
    }
    if (order.size() > FileLimit) {
        batch.error = QString("Too many files for one batch (limit %1)").arg(FileLimit);
        for (auto &outcome : batch.outcomes)
            outcome.message = batch.error;
        return batch;
    }
    // Phase 1: read every file and compute every result before anything is written.
    QVector<Target *> ready;
    for (const auto &file : order) {
        auto &target = targets[file];
        auto message = [&](const QString &text, const QString &status = "failed") {
            for (auto index : target.outcomes) {
                batch.outcomes[index].status = status;
                batch.outcomes[index].message = text;
            }
        };
        QString error;
        if (!safeDestination(root, file, &target.path, &error))
            { message(error); continue; }
        QJsonObject document;
        const auto current = Revision::read(target.path, DocumentLimit);
        target.create = !current.exists;
        if (target.create) {
            if (target.revision.exists) { message("The file was removed after validation; revalidate"); continue; }
        } else {
            if (!target.revision.exists || !target.revision.sameContent(current)) {
                message("The file changed after validation; revalidate before fixing");
                continue;
            }
            QFile input(target.path);
            if (!current.readable || !input.open(QIODevice::ReadOnly)) { message("Cannot read the original"); continue; }
            target.original = input.readAll();
            if (sha(target.original) != target.revision.hash) { message("The file changed after validation; revalidate before fixing"); continue; }
            QJsonParseError parse;
            const auto parsed = QJsonDocument::fromJson(target.original, &parse);
            // An empty file is a document with nothing in it; anything else must be a JSON object.
            if (!target.original.trimmed().isEmpty() &&
                (parse.error != QJsonParseError::NoError || !parsed.isObject())) {
                message("The file is not a JSON object");
                continue;
            }
            document = parsed.object();
        }
        int changes = 0;
        for (auto index : target.outcomes) {
            const auto &outcome = batch.outcomes[index];
            const auto fix = std::find_if(diagnostics.begin(), diagnostics.end(), [&](const Diagnostic &d) {
                return d.file == outcome.file && d.fix.id == outcome.fixId;
            });
            QString why;
            const auto effect = applyAutoFix(fix->fix, document, &why);
            if (!effect) {
                batch.outcomes[index].status = "failed";
                batch.outcomes[index].message = why;
                continue;
            }
            document = effect->document;
            batch.outcomes[index].status = "planned";
            batch.outcomes[index].message = effect->summary;
            batch.outcomes[index].changes = effect->changes;
            changes += effect->changes;
            ++target.applied;
        }
        if (!changes)
            continue;
        target.result = QJsonDocument(document).toJson();
        ready.append(&target);
    }
    for (auto *target : ready)
        batch.files << target->file;
    if (dryRun || ready.isEmpty()) {
        batch.complete = true;
        return batch;
    }
    // Phase 2: journal the originals, then replace each file atomically.
    const auto journal = Journals + QUuid::createUuid().toString(QUuid::WithoutBraces);
    QString folder, error;
    if (!safeDestination(root, journal, &folder, &error) || !QDir().mkpath(folder)) {
        batch.error = error.isEmpty() ? "Cannot create the repair journal" : error;
        for (auto &outcome : batch.outcomes)
            if (outcome.status == "planned") { outcome.status = "failed"; outcome.message = batch.error; }
        batch.files.clear();
        return batch;
    }
    QJsonArray entries;
    for (qsizetype i = 0; i < ready.size(); ++i) {
        const auto *target = ready[i];
        QJsonObject entry{{"path", target->file}, {"existed", !target->create},
                          {"result_sha256", hex(sha(target->result))}, {"written", false}};
        if (!target->create) {
            const auto name = QString::number(i) + ".original";
            if (!atomicWrite(folder + '/' + name, target->original, Revision{}, &error)) {
                batch.error = error;
                break;
            }
            entry["original"] = name;
            entry["original_sha256"] = hex(sha(target->original));
        }
        entries.append(entry);
    }
    QJsonObject manifest{{"schema", 1}, {"kind", "pack-fix"}, {"state", "prepared"}, {"files", entries}};
    Revision manifestRevision;
    const auto manifestPath = folder + "/manifest.json";
    if (batch.error.isEmpty() && !writeManifest(manifestPath, manifest, &manifestRevision, &batch.error))
        batch.error = batch.error.isEmpty() ? "Cannot write the repair journal" : batch.error;
    qsizetype written = 0;
    if (batch.error.isEmpty()) {
        for (; written < ready.size(); ++written) {
            auto *target = ready[written];
            if (target->create && !QDir().mkpath(QFileInfo(target->path).absolutePath())) {
                batch.error = "Cannot create the folder for " + target->file;
                break;
            }
            if (!atomicWrite(target->path, target->result, target->create ? Revision{} : target->revision, &error)) {
                batch.error = error.isEmpty() ? "Cannot write " + target->file : error;
                break;
            }
            auto entry = entries[written].toObject();
            entry["written"] = true;
            entries[written] = entry;
            manifest["files"] = entries;
            if (!writeManifest(manifestPath, manifest, &manifestRevision, &error)) {
                batch.error = error;
                ++written; // the file itself was replaced
                break;
            }
        }
    }
    if (batch.error.isEmpty()) {
        manifest["state"] = "complete";
        batch.journal = journal;
        batch.complete = writeManifest(manifestPath, manifest, &manifestRevision, &batch.error);
        for (auto &outcome : batch.outcomes)
            if (outcome.status == "planned")
                outcome.status = "applied";
        return batch;
    }
    // A write failed: put back what this batch already replaced so the pack is left as it was.
    QJsonArray done;
    for (qsizetype i = 0; i < written && i < entries.size(); ++i) {
        auto entry = entries[i].toObject();
        entry["written"] = true;
        done.append(entry);
    }
    QString restoreError;
    const bool restored = restore(root, done, folder, &restoreError);
    manifest["state"] = restored ? "rolled_back" : "partial";
    manifest["error"] = batch.error;
    QString ignored;
    writeManifest(manifestPath, manifest, &manifestRevision, &ignored);
    batch.journal = restored ? QString() : journal;
    batch.files.clear();
    if (!restored)
        batch.error += "; recovery stopped: " + restoreError;
    for (auto &outcome : batch.outcomes)
        if (outcome.status == "planned") {
            outcome.status = "failed";
            outcome.message = restored ? "Rolled back: " + batch.error : batch.error;
        }
    return batch;
}

bool undoFixes(const QString &root, const QString &journal, QString *error, QStringList *files) {
    if (!journal.startsWith(Journals) || journal.mid(Journals.size()).contains('/'))
        return fail(error, "Expected a repair journal");
    QString folder;
    if (!safeDestination(root, journal, &folder, error))
        return false;
    QFile input(folder + "/manifest.json");
    if (!input.open(QIODevice::ReadOnly) || input.size() > DocumentLimit)
        return fail(error, "Journal unavailable");
    auto manifest = QJsonDocument::fromJson(input.readAll()).object();
    input.close();
    if (manifest["schema"].toInt() != 1 || manifest["kind"] != "pack-fix")
        return fail(error, "Unknown journal");
    if (manifest["state"] == "undone")
        return fail(error, "These fixes were already undone");
    if (!restore(root, manifest["files"].toArray(), folder, error))
        return false;
    manifest["state"] = "undone";
    if (files)
        for (const auto &entry : manifest["files"].toArray())
            *files << entry.toObject()["path"].toString();
    Revision revision = Revision::read(folder + "/manifest.json");
    return atomicWrite(folder + "/manifest.json", QJsonDocument(manifest).toJson(), revision, error);
}
QString latestFixJournal(const QString &root) {
    QString base;
    if (!safeDestination(root, Journals.chopped(1), &base))
        return {};
    QString newest;
    QDateTime newestTime;
    for (const auto &name : QDir(base).entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks)) {
        QFile input(base + '/' + name + "/manifest.json");
        if (!input.open(QIODevice::ReadOnly) || input.size() > DocumentLimit)
            continue;
        const auto manifest = QJsonDocument::fromJson(input.readAll()).object();
        const auto time = QFileInfo(input).lastModified();
        if (manifest["kind"] == "pack-fix" && manifest["state"] == "complete" && (newest.isEmpty() || time > newestTime)) {
            newest = Journals + name;
            newestTime = time;
        }
    }
    return newest;
}
} // namespace nova::mc
