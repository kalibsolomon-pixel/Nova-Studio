// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Journaled Minecraft version migration of a resource pack.
//
// planMigration() is a dry run: it compares the pack with a target profile (Nova's version registry,
// the verified vanilla baseline trees when the caller has them, and built-in rules) and lists every
// file to update, move or flag for manual review. executeMigration() applies the automatic actions
// one file at a time, journaling the original of everything it changes first and verifying each
// result; a failure restores what the run already changed, and rollbackMigration() restores a
// finished run as long as nothing was edited since. Only project-relative paths are touched, each
// checked for links and escapes, and nothing is written outside the pack.
#include "project.h"
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <QStringList>
#include <QVector>
#include <atomic>
#include <functional>
#include <memory>

class QIODevice;
namespace nova::migrate {
// The files of a verified vanilla baseline for one version (path -> SHA-256), when it is cached.
struct BaselineTree {
    QString version;
    QMap<QString, QString> files;
    bool available() const { return !version.isEmpty() && !files.isEmpty(); }
};
struct Options {
    QString from;   // empty: detected from pack.mcmeta
    QString to;     // a version of gameVersions()
    BaselineTree fromTree, toTree;
    // true: keep the lowest format the pack declares and extend the range up to the target,
    // false (default): declare exactly the target.
    bool extendRange = false;
    QStringList blocked; // project-relative files with unsaved edits: never changed, listed for review
    // Reads one project-relative file safely; the default opens it from `root` after the same
    // containment checks every Nova write uses.
    std::function<std::unique_ptr<QIODevice>(const QString &)> reader;
    std::shared_ptr<std::atomic_bool> cancel;
};
struct Action {
    enum class Kind { UpdateMetadata, UpdateJson, Move, Review };
    Kind kind = Kind::Review;
    QString file, target;  // target: the destination of a Move
    QString rule, detail;  // stable rule id and a sentence for people
    QString sha256;        // content the plan was made from (apply refuses if the file changed)
    QByteArray result;     // new content of an update
    bool automatic() const { return kind != Kind::Review; }
    QJsonObject json() const;
};
QString kindName(Action::Kind);
struct Plan {
    QString root, from, to, error;
    bool baselineUsed = false, canceled = false;
    QVector<Action> actions;
    QStringList notes;  // what the plan could not know (for example: no cached baseline)
    int filesInspected = 0;
    int count(Action::Kind) const;
    int automaticActions() const;
    // A fingerprint of the actions: the same plan twice has the same id, so a caller can apply
    // exactly the plan it reviewed.
    QString id() const;
    QJsonObject json(int limit = 200) const;
};
// Never writes. The target must be in gameVersions().
Plan planMigration(const QString &root, const Options &);

struct Report {
    bool complete = false;
    QString journal, error;
    int applied = 0;
    QStringList files; // every path written, created or removed
};
struct ExecuteOptions {
    // Test hook: return true to fail at a stage ("backup", "write", "remove") of an action index.
    std::function<bool(const QString &stage, int index)> fault;
};
// Applies the plan's automatic actions. Re-checks every source against the plan first: any file
// that changed since planning stops the run before it writes anything.
Report executeMigration(const Plan &, const ExecuteOptions & = {});
// Restores the originals of a journal ("" journals are refused) if no file changed since the run.
bool rollbackMigration(const QString &root, const QString &journal, QString *error = nullptr,
                       QStringList *files = nullptr);
// The newest completed, not yet rolled back migration journal ("" when there is none).
QString latestMigrationJournal(const QString &root);

// pack.mcmeta content that declares `version`, keeping the description and unknown fields.
QJsonObject metadataFor(const QJsonObject &existing, const GameVersion &version, const QString &description = {},
                        bool extendRange = false);
// The registry version a pack.mcmeta targets ("" when it declares none Nova knows).
QString detectVersion(const QJsonObject &metadata);
} // namespace nova::migrate
