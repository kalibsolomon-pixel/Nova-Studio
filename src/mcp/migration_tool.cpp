// SPDX-License-Identifier: GPL-3.0-or-later
#include "migration_tool.h"
#include "protocol.h"
#include "vanilla/migration_tree.h"

namespace nova::mcp {
MigrationRequest migrationRequest(const Snapshot &s, Scope &scope, const QJsonObject &arguments,
                                  const std::shared_ptr<std::atomic_bool> &cancel) {
    MigrationRequest request;
    auto &options = request.options;
    options.to = arguments["target_version"].toString();
    options.from = arguments["source_version"].toString();
    options.extendRange = arguments["extend_range"].toBool();
    request.planId = arguments["plan_id"].toString();
    const auto known = [](const QString &id) {
        for (const auto &version : gameVersions())
            if (version.id == id)
                return true;
        return false;
    };
    if (!known(options.to) || (!options.from.isEmpty() && !known(options.from))) {
        QJsonArray versions;
        for (const auto &version : gameVersions())
            versions.append(version.id);
        request.error = toolError("unsupported_version", "Choose Minecraft versions from Nova's registry.",
                                  {{"supported", versions}});
        return request;
    }
    options.cancel = cancel;
    options.reader = [&scope](const QString &relative) { return scope.open(relative); };
    QStringList blocked = s.drafts.keys();
    blocked += s.unavailableDrafts.keys();
    options.blocked = blocked;
    // Baselines are compared only when both versions are cached and verified; nothing is downloaded.
    options.toTree = vanilla::migrationTree(options.to);
    if (options.from.isEmpty()) {
        const auto file = s.index.records.contains("pack.mcmeta") ? scope.open("pack.mcmeta") : nullptr;
        if (file && file->size() <= 1024 * 1024)
            options.from = migrate::detectVersion(QJsonDocument::fromJson(file->readAll()).object());
    }
    if (!options.from.isEmpty())
        options.fromTree = vanilla::migrationTree(options.from);
    return request;
}
QJsonObject migrationPlanResult(const Snapshot &s, const migrate::Plan &plan) {
    if (!plan.error.isEmpty())
        return toolError("migration_unavailable", plan.error);
    auto result = plan.json();
    result["generation"] = s.generation;
    return result;
}
QJsonObject migrationReport(const migrate::Plan &plan, const migrate::Report &report) {
    if (!report.complete)
        return toolError("migration_failed", report.error.isEmpty() ? "Nova could not apply the migration." : report.error,
                         {{"unchanged", report.journal.isEmpty()}});
    const bool changed = report.applied > 0;
    QJsonObject counts{{"update_metadata", plan.count(migrate::Action::Kind::UpdateMetadata)},
                       {"update_json", plan.count(migrate::Action::Kind::UpdateJson)},
                       {"move", plan.count(migrate::Action::Kind::Move)}, {"review", plan.count(migrate::Action::Kind::Review)}};
    QJsonObject result{{"applied", changed}, {"changed", changed}, {"from", plan.from}, {"to", plan.to},
                       {"journal", report.journal.isEmpty() ? QJsonValue() : QJsonValue(report.journal)},
                       {"counts", counts}, {"files", QJsonArray::fromStringList(report.files)},
                       {"changeSummary", QJsonObject{{"assetPath", report.files.value(0, "pack.mcmeta")}}}};
    if (changed)
        result["undo"] = "The user can restore every file with Resources > Migrate Pack Version > Roll back; originals are journaled in " + report.journal + ".";
    return result;
}
}
