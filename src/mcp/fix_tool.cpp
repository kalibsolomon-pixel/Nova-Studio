// SPDX-License-Identifier: GPL-3.0-or-later
#include "fix_tool.h"
#include "protocol.h"
#include "scope.h"
#include <algorithm>

namespace nova::mcp {
namespace {
constexpr int MaxFixes = 256;
QStringList strings(const QJsonValue &value) {
    QStringList list;
    for (const auto &item : value.toArray())
        list << item.toString();
    return list;
}
} // namespace

PackFixRequest packFixRequest(const QJsonObject &arguments) {
    PackFixRequest request;
    request.dryRun = arguments["dry_run"].toBool();
    request.safeOnly = arguments.contains("safe_only") ? arguments["safe_only"].toBool() : true;
    request.fixIds = strings(arguments["fix_ids"]);
    request.paths = strings(arguments["paths"]);
    return request;
}

PackFixPlan planPackFix(const Snapshot &s, const PackFixRequest &request,
                        const std::shared_ptr<std::atomic_bool> &cancel) {
    PackFixPlan plan;
    auto canceled = [&] { return cancel && cancel->load(); };
    Scope scope(s.root, s.rootIdentity);
    if (scope.identity().isEmpty()) {
        plan.error = toolError("asset_unavailable", "The authorized project root has changed.");
        return plan;
    }
    // Saved files only: a never-saved model has no file to repair.
    Index editable;
    for (const auto &candidate : s.index.files)
        if (logicalAsset(candidate) && !s.provisional.contains(candidate)) {
            editable.files.append(candidate);
            editable.records.insert(candidate, s.index.records.value(candidate));
        }
    for (const auto &path : request.paths)
        if (!editable.records.contains(path)) {
            plan.error = toolError("asset_not_found", "A requested path is not a saved pack file: " + path.left(200));
            return plan;
        }
    mc::Library library(s.version);
    library.update(s.root, editable, {}, cancel);
    QMap<QString, QJsonObject> documents;
    for (auto it = s.models.begin(); it != s.models.end(); ++it)
        if (editable.records.contains(it.key()) && s.drafts.contains(it.key()))
            documents.insert(it.key(), it.value());
    if (canceled())
        return plan;
    const auto report = mc::ValidationEngine().run(s.root, editable, library, request.paths, {}, cancel, {}, documents);
    if (canceled() || report.canceled) {
        plan.error = toolError("operation_canceled", "The operation was canceled.");
        return plan;
    }
    auto skip = [&](const mc::Diagnostic &d, const QString &reason) {
        if (plan.skipped.size() < 64)
            plan.skipped.append(QJsonObject{{"path", d.file}, {"fix", d.fix.id}, {"reason", reason}});
    };
    for (const auto &d : report.diagnostics) {
        if (!d.fix.valid() || (!request.fixIds.isEmpty() && !request.fixIds.contains(d.fix.id)))
            continue;
        const auto texture = d.file.endsWith(".png.mcmeta") ? d.file.chopped(7) : d.file;
        if (s.drafts.contains(d.file) || s.drafts.contains(texture) || s.unavailableDrafts.contains(d.file) ||
            s.unavailableDrafts.contains(texture))
            skip(d, "open_unsaved_document: save or close the open document first");
        else if (request.safeOnly && !d.fix.safe)
            skip(d, "needs_review: not a safe fix; pass safe_only=false to include it");
        else if (d.replacement.isEmpty())
            skip(d, "no_preview: the finding has no revision-checked repair");
        else if (d.revision.exists && !scope.open(d.file))
            skip(d, "unsafe_path: the file failed project containment");
        else if (plan.fixes.size() >= MaxFixes)
            skip(d, "limit: too many fixes in one call; apply these first");
        else
            plan.fixes.append(d);
    }
    return plan;
}

QJsonObject packFixResult(const PackFixRequest &request, const PackFixPlan &plan, const mc::FixBatch &batch) {
    QJsonArray rows;
    for (const auto &outcome : batch.outcomes) {
        const auto d = std::find_if(plan.fixes.begin(), plan.fixes.end(), [&](const mc::Diagnostic &item) {
            return item.file == outcome.file && item.fix.id == outcome.fixId;
        });
        rows.append(QJsonObject{{"path", outcome.file}, {"fix", outcome.fixId},
            {"description", d == plan.fixes.end() ? QString() : d->fix.description},
            {"safe", d != plan.fixes.end() && d->fix.safe}, {"finding", d == plan.fixes.end() ? QString() : d->code},
            {"status", outcome.status}, {"message", outcome.message}, {"changes", outcome.changes}});
    }
    const bool applied = !request.dryRun && batch.count("applied") > 0;
    QJsonObject counts{{"planned", batch.count("planned")}, {"applied", batch.count("applied")},
                       {"skipped", batch.count("skipped") + int(plan.skipped.size())},
                       {"failed", batch.count("failed")}};
    QJsonObject result{{"dryRun", request.dryRun}, {"applied", applied}, {"changed", applied},
                       {"fixes", rows}, {"skipped", plan.skipped}, {"counts", counts},
                       {"files", QJsonArray::fromStringList(batch.files)},
                       {"journal", batch.journal.isEmpty() ? QJsonValue() : QJsonValue(batch.journal)},
                       {"changeSummary", QJsonObject{{"assetPath", batch.files.value(0, "pack.mcmeta")}}}};
    if (applied)
        result["undo"] = "Originals are journaled in " + batch.journal +
                         "; the user can restore them with Undo last fix in Nova's Problems panel.";
    return result;
}
}
