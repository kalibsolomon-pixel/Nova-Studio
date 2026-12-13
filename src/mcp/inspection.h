// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "core.h"
#include "index.h"
#include "resources.h"
#include <QJsonObject>
#include <QSet>

namespace nova::mc { class Library; }
namespace nova::mcp {
struct RelationshipCache {
    QString generation, version;
    QMap<QString, AssetIdentity> records;
    std::shared_ptr<const mc::Library> library;
    QMap<QString, AssetIdentity> identifierRecords;
    QHash<QString, QString> identifiers;
};
QJsonObject summarizeAnimation(const AnimationState &state);
QJsonObject textureEditContext(const Document &doc);
// An open document whose content differs from the pack (nova.pack.validate, nova.asset.relationships).
struct DraftInfo {
    QString type, revision; // revision: this connection's token
    bool provisional = false;
    // The file content the document was opened or last saved from (SHA-256), for draft/disk conflicts.
    QByteArray savedHash;
    bool savedExists = false;
};
// One entry of the resource stack the user configured for this project and version (Models ›
// Resource stack). Agents see its position, kind, status and folder name, never its location.
struct StackEntry {
    QString label, status, reason; // status: loaded, unavailable
    QString root;                  // canonical folder of a loaded source (internal only)
    bool vanilla = false;          // a verified vanilla resource source (nova-vanilla.json)
};
struct Snapshot {
    QString root, generation, projectId, version;
    QByteArray rootIdentity, idKey;
    QString indexRevision;
    QSet<QString> provisional;
    QMap<QString, AssetIdentity> diskRecords;
    Index index;
    std::shared_ptr<RelationshipCache> relationships;
    QMap<QString, QString> revisions, openAssetPaths;
    // Only IDs requested in this snapshot. An empty value records an unknown ID.
    QHash<QString, QString> resolvedTargets;
    QMap<QString, std::shared_ptr<const Document>> animationDocuments;
    QSet<QString> textureTargets;
    QMap<QString, std::shared_ptr<const Document>> textureDocuments;
    QSet<QString> busyTextures;
    QMap<QString, QJsonObject> textures, animations, models;
    QJsonObject styleNotes;                 // nova.project.info, nova://project/style-notes
    int unsavedCount = 0;                   // open documents of this project not fully saved
    int freeDocumentSlots = -1;             // nova.texture.adjust_bulk: texture tabs that may still open
    QMap<QString, DraftInfo> drafts;        // nova.pack.validate: open unsaved documents
    QMap<QString, QString> unavailableDrafts; // nova.pack.validate: path → why it could not be read
    // MCP Phase 3 (nova.vanilla.*, nova.asset.relationships, nova.pack.validate).
    QVector<mc::ResourceSource> resourceSources; // loaded stack sources, precedence order
    QList<StackEntry> resourceStack;             // every configured stack entry, precedence order
    QString vanillaCacheRoot;                    // Nova's managed cache (never reported)
    QString baselineVersion, baselineIdentity;   // the project's vanilla baseline binding, if any
};
QString assetIdentifier(const Snapshot &, const QString &path);
// Exact pack texture reference, either namespace:path or assets/.../textures/...png.
QString projectTexturePath(const QString &reference);
// A bounded PNG or text attachment using the same pixel formats as nova.texture.read.
QJsonObject textureReference(const QImage &image, bool acceptsImages);
QString resolveAssetPath(const Snapshot &, const QString &assetId, const std::atomic_bool *cancel = nullptr);
// A bulk edit can yield between slices of one pass over the pack's files.
struct TargetLookup {
    QSet<QString> remaining;
    qsizetype next = 0;
    bool advance(Snapshot &snapshot);
};
QJsonObject inspect(const Snapshot &, const QString &tool, const QJsonObject &arguments,
                    const std::shared_ptr<std::atomic_bool> &cancel);
}
