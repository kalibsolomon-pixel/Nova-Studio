// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// nova.pack.fix: plans the structured autofixes of pack validation for the authorized project and
// reports a (dry or applied) fix batch. Planning only reads; applying is mc::applyFixes, which the
// editor runs on its own thread after the permission and project checks of the service.
#include "inspection.h"
#include "validation.h"

namespace nova::mcp {
struct PackFixRequest {
    bool dryRun = false, safeOnly = true;
    QStringList fixIds, paths; // empty: every fix / the whole pack
};
struct PackFixPlan {
    QJsonObject error;               // a tool error when planning failed
    QVector<mc::Diagnostic> fixes;   // findings to repair, each with its replacement preview
    QJsonArray skipped;              // {path, fix, reason}
};
PackFixRequest packFixRequest(const QJsonObject &arguments);
PackFixPlan planPackFix(const Snapshot &, const PackFixRequest &, const std::shared_ptr<std::atomic_bool> &cancel);
QJsonObject packFixResult(const PackFixRequest &, const PackFixPlan &, const mc::FixBatch &);
}
