// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "project.h"
#include <QWidget>
class QListWidget;
namespace nova {
QListWidget *recentPackList();
void addRecentPack(QListWidget *list, const QString &path);
QString recentPacksDialog(QWidget *parent, QStringList &paths, const QString &active, QString missing);
struct NewPackResult {
    QString path;
    bool open = false;
};
NewPackResult newProjectDialog(QWidget *parent);
void projectPropertiesDialog(QWidget *parent, const QString &root);
// Edits the pack's style notes (.nova/project.json). Returns true when they were saved.
bool styleNotesDialog(QWidget *parent, const QString &root);
QString styleNotesSummary(const StyleNotes &notes);
} // namespace nova
