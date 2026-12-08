// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Structured autofixes for pack lint findings. A validation Diagnostic that Nova can repair
// deterministically carries an AutoFix: a stable id, a description, the target file and the
// parameters the repair needs. The same pure transform previews a fix (dry run), computes the
// replacement shown in the Problems panel and applies it, so every entry point agrees.
// Applying goes through revision-checked atomic writes with a journal that can be undone.
#include "revision.h"
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <optional>

namespace nova::mc {
namespace FixId {
inline constexpr auto ClampUv = "clamp_uv";                     // model UVs into [0, 16]
inline constexpr auto TrimAnimationFrames = "trim_animation_frames"; // .png.mcmeta frame indices
inline constexpr auto NormalizePaths = "normalize_path_separators";  // backslashes in references
inline constexpr auto RemoveUnusedTextures = "remove_unused_textures";
inline constexpr auto RepairPackMetadata = "repair_pack_metadata";   // pack_format / range fields
inline constexpr auto CreatePackMetadata = "create_pack_metadata";   // pack.mcmeta is missing
} // namespace FixId

struct AutoFix {
    QString id, description, file;
    bool safe = false; // behaviour-preserving enough for "Fix All Safe"; others need an explicit request
    QJsonObject params;
    bool valid() const { return !id.isEmpty(); }
    QJsonObject json() const;
};
struct FixEffect {
    QJsonObject document;
    int changes = 0;
    QString summary;
};
// Pure transform of one parsed JSON document (an empty object for CreatePackMetadata). Fails, with
// the reason, when the fix is unknown or would change nothing.
std::optional<FixEffect> applyAutoFix(const AutoFix &, const QJsonObject &document, QString *error = nullptr);

// Detectors shared by validation. Each only reads the document.
// Number of UV components outside [0, 16]; the pointer of the first one goes to firstField.
int uvOutOfBounds(const QJsonObject &model, QString *firstField = nullptr);
// Number of reference strings (parent, textures, face textures, model, sprite) containing '\'.
int backslashReferences(const QJsonObject &document);
// Playback entries of a .png.mcmeta animation that point outside [0, frameCount).
int invalidFrameEntries(const QJsonObject &mcmeta, int frameCount);
// Texture variables of a model that neither its elements (own or inherited) nor another binding use.
QStringList unusedTextureVariables(const QJsonObject &source, const QJsonObject &resolved);
// pack.mcmeta that targets a Minecraft version, keeping the description and unknown fields.
QJsonObject packMetadataFor(const QJsonObject &existing, const QString &version, const QString &description = {});

// Applying fixes to a pack on disk.
struct FixOutcome {
    QString file, fixId, status, message; // status: planned, applied, skipped, failed
    int changes = 0;
};
struct FixBatch {
    bool dryRun = false, complete = false;
    QString journal, error; // journal: project-relative folder, usable with undoFixes
    QVector<FixOutcome> outcomes;
    QStringList files; // files changed (or that would change)
    int count(const QString &status) const;
};
struct Diagnostic;
// Applies the autofixes carried by diagnostics. Files are grouped so several fixes to one file are
// written once. Every write is revision-checked and atomic; originals are journaled first. A write
// failure restores the files already written. With dryRun nothing is written.
FixBatch applyFixes(const QString &root, const QVector<Diagnostic> &diagnostics, bool dryRun = false);
// Restores the originals of a journal if every file still has the content the batch wrote.
bool undoFixes(const QString &root, const QString &journal, QString *error = nullptr,
               QStringList *files = nullptr);
// The newest completed, not yet undone fix journal of the project ("" when there is none), so a
// batch applied by an agent can be undone from the editor too.
QString latestFixJournal(const QString &root);
} // namespace nova::mc
