// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The cached vanilla baseline of a version as the file tree the pack version migrator compares.
#include "version_migrator.h"

namespace nova::vanilla {
// Empty (not available()) when no verified baseline is cached for `version`. Never downloads.
migrate::BaselineTree migrationTree(const QString &version);
} // namespace nova::vanilla
