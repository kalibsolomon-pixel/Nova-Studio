// SPDX-License-Identifier: GPL-3.0-or-later
#include "migration_tree.h"
#include "cache.h"

namespace nova::vanilla {
migrate::BaselineTree migrationTree(const QString &version) {
    migrate::BaselineTree tree;
    const BaselineCache cache;
    if (!cache.mayHold(version))
        return tree;
    const auto entry = cache.latest(version, BaselineCache::Check::Sizes);
    if (!entry)
        return tree;
    tree.version = version;
    for (auto it = entry->files.begin(); it != entry->files.end(); ++it)
        tree.files.insert(it.key(), it.value().sha256);
    return tree;
}
} // namespace nova::vanilla
