// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// nova.pack.migrate_plan (read-only dry run) and nova.pack.migrate (applies exactly the plan the
// caller reviewed): the MCP face of the journaled pack version migrator (app/version_migrator.h).
#include "inspection.h"
#include "scope.h"
#include "version_migrator.h"

namespace nova::mcp {
struct MigrationRequest {
    migrate::Options options;
    QString planId; // nova.pack.migrate: the plan the caller reviewed
    QJsonObject error;
};
// Reads the authorized project through `scope`; files with unsaved drafts are listed, never changed.
MigrationRequest migrationRequest(const Snapshot &, Scope &, const QJsonObject &arguments,
                                  const std::shared_ptr<std::atomic_bool> &cancel);
QJsonObject migrationPlanResult(const Snapshot &, const migrate::Plan &);
QJsonObject migrationReport(const migrate::Plan &, const migrate::Report &);
}
