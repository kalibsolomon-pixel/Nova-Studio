// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Resources > Migrate Pack Version…: previews the dry-run plan of the journaled version migrator,
// applies it and rolls the last run back (app/version_migrator.h).
#include "version_migrator.h"
#include <QDialog>
#include <QFutureWatcher>
#include <functional>
#include <memory>

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QTreeWidget;
namespace nova {
class MigrateDialog : public QDialog {
    Q_OBJECT
  public:
    struct Context {
        QString root;
        std::function<QStringList()> blocked;                 // project-relative files with unsaved edits
        std::function<QString()> currentTarget;               // Nova's selected Minecraft version
        std::function<void(const QString &)> setTarget;       // switches Nova's selected version
        std::function<void(const QStringList &)> changed;     // files written, created or removed
    };
    MigrateDialog(Context context, QWidget *parent = nullptr);
    ~MigrateDialog() override;
    const migrate::Plan &plan() const { return current; }
    // Plans (a dry run); the result arrives through planReady().
    void preview();
    void apply();
    void rollback();
    bool busy() const { return planning || running; }
  signals:
    void planReady();
    void applied(const nova::migrate::Report &report);

  private:
    Context context;
    migrate::Plan current;
    bool havePlan = false, planning = false, running = false;
    QComboBox *target;
    QCheckBox *extend, *switchTarget;
    QLabel *detected, *summary, *status;
    QTreeWidget *actions;
    QPushButton *previewButton, *applyButton, *rollbackButton;
    QFutureWatcher<migrate::Plan> planWatcher;
    QFutureWatcher<migrate::Report> runWatcher;
    void sync();
    void showPlan(const migrate::Plan &);
};
} // namespace nova
#include <QMetaType>
Q_DECLARE_METATYPE(nova::migrate::Report)
