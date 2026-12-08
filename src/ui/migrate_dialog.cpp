// SPDX-License-Identifier: GPL-3.0-or-later
#include "migrate_dialog.h"
#include "theme.h"
#include "vanilla/migration_tree.h"
#include <QtConcurrent>
#include <QtWidgets>

namespace nova {
namespace {
QString actionText(migrate::Action::Kind kind) {
    switch (kind) {
    case migrate::Action::Kind::UpdateMetadata: return "Update metadata";
    case migrate::Action::Kind::UpdateJson: return "Update";
    case migrate::Action::Kind::Move: return "Move";
    case migrate::Action::Kind::Review: return "Review by hand";
    }
    return {};
}
QString declaredVersion(const QString &root) {
    QFile metadata(root + "/pack.mcmeta");
    if (metadata.open(QIODevice::ReadOnly) && metadata.size() <= 1024 * 1024)
        return migrate::detectVersion(QJsonDocument::fromJson(metadata.readAll()).object());
    return {};
}
migrate::Options optionsFor(const QString &root, const QString &target, bool extend, const QStringList &blocked) {
    migrate::Options options;
    options.to = target;
    options.extendRange = extend;
    options.blocked = blocked;
    options.from = declaredVersion(root);
    // Baselines are compared only when both versions are cached and verified; nothing is downloaded.
    options.toTree = vanilla::migrationTree(target);
    if (!options.from.isEmpty())
        options.fromTree = vanilla::migrationTree(options.from);
    return options;
}
} // namespace

MigrateDialog::MigrateDialog(Context c, QWidget *parent) : QDialog(parent), context(std::move(c)) {
    qRegisterMetaType<nova::migrate::Report>();
    setObjectName("migrateDialog");
    setWindowTitle("Migrate Pack Version");
    auto layout = new QVBoxLayout(this);
    layout->setSpacing(ui::SpaceM);
    detected = new QLabel;
    detected->setObjectName("migrateDetected");
    layout->addWidget(detected);
    auto row = new QHBoxLayout;
    row->addWidget(new QLabel("Migrate to"));
    target = new QComboBox;
    target->setObjectName("migrateTarget");
    for (const auto &version : gameVersions())
        target->addItem(QString("Java %1 · format %2").arg(version.id, version.format.text()), version.id);
    row->addWidget(target);
    previewButton = new QPushButton("Preview plan");
    previewButton->setObjectName("migratePreview");
    row->addWidget(previewButton);
    row->addStretch();
    layout->addLayout(row);
    extend = new QCheckBox("Keep supporting the current version (extend the format range)");
    extend->setObjectName("migrateExtend");
    layout->addWidget(extend);
    switchTarget = new QCheckBox("Switch Nova's Minecraft version to the target afterwards");
    switchTarget->setObjectName("migrateSwitch");
    switchTarget->setChecked(true);
    layout->addWidget(switchTarget);
    summary = new QLabel("Preview the plan to see every file Nova would update, move or leave for you. "
                         "Nothing is written until you migrate.");
    summary->setObjectName("migrateSummary");
    summary->setWordWrap(true);
    summary->setProperty("role", "hint");
    layout->addWidget(summary);
    actions = new QTreeWidget;
    actions->setObjectName("migratePlan");
    actions->setColumnCount(4);
    actions->setHeaderLabels({"Action", "File", "New path", "Why"});
    actions->setRootIsDecorated(false);
    actions->setUniformRowHeights(true);
    actions->header()->setSectionResizeMode(1, QHeaderView::Stretch);
    actions->header()->setSectionResizeMode(3, QHeaderView::Stretch);
    actions->setMinimumHeight(220);
    layout->addWidget(actions, 1);
    status = new QLabel;
    status->setObjectName("migrateStatus");
    status->setWordWrap(true);
    layout->addWidget(status);
    auto buttons = new QHBoxLayout;
    rollbackButton = new QPushButton("Roll back last migration…");
    rollbackButton->setObjectName("migrateRollback");
    buttons->addWidget(rollbackButton);
    buttons->addStretch();
    applyButton = new QPushButton("Migrate");
    applyButton->setObjectName("migrateRun");
    ui::setPrimary(applyButton);
    buttons->addWidget(applyButton);
    auto close = new QPushButton("Close");
    close->setObjectName("migrateClose");
    buttons->addWidget(close);
    layout->addLayout(buttons);
    resize(820, 560);

    const auto now = context.currentTarget ? context.currentTarget() : QString();
    const auto declared = declaredVersion(context.root);
    detected->setText(declared.isEmpty() ? "pack.mcmeta declares no format Nova recognizes."
                                         : QString("pack.mcmeta declares Java %1.").arg(declared));
    // Default to the newest version the pack does not already declare.
    for (int i = 0; i < target->count(); ++i)
        if (target->itemData(i).toString() != declared && target->itemData(i).toString() != now) {
            target->setCurrentIndex(i);
            break;
        }
    connect(previewButton, &QPushButton::clicked, this, &MigrateDialog::preview);
    connect(applyButton, &QPushButton::clicked, this, &MigrateDialog::apply);
    connect(rollbackButton, &QPushButton::clicked, this, &MigrateDialog::rollback);
    connect(close, &QPushButton::clicked, this, &QDialog::accept);
    connect(target, &QComboBox::currentIndexChanged, this, [this] { havePlan = false; sync(); });
    connect(extend, &QCheckBox::toggled, this, [this] { havePlan = false; sync(); });
    connect(&planWatcher, &QFutureWatcherBase::finished, this, [this] {
        planning = false;
        current = planWatcher.result();
        havePlan = current.error.isEmpty();
        showPlan(current);
        sync();
        emit planReady();
    });
    connect(&runWatcher, &QFutureWatcherBase::finished, this, [this] {
        running = false;
        const auto report = runWatcher.result();
        havePlan = false;
        if (report.complete) {
            status->setText(report.applied ? QString("Migrated %1 file(s). Roll back restores every original.")
                                                 .arg(report.files.size())
                                           : QString("Nothing needed to change."));
            if (report.applied && switchTarget->isChecked() && context.setTarget)
                context.setTarget(current.to);
        } else {
            status->setText("The pack was left as it was: " + report.error);
        }
        if (context.changed && !report.files.isEmpty())
            context.changed(report.files);
        actions->clear();
        sync();
        emit applied(report);
    });
    sync();
}
MigrateDialog::~MigrateDialog() {
    planWatcher.waitForFinished();
    runWatcher.waitForFinished();
}
void MigrateDialog::sync() {
    const bool idle = !busy();
    previewButton->setEnabled(idle);
    target->setEnabled(idle);
    extend->setEnabled(idle);
    applyButton->setEnabled(idle && havePlan && current.automaticActions() > 0);
    rollbackButton->setEnabled(idle && !migrate::latestMigrationJournal(context.root).isEmpty());
}
void MigrateDialog::showPlan(const migrate::Plan &plan) {
    actions->clear();
    if (!plan.error.isEmpty()) {
        summary->setText(plan.error);
        return;
    }
    for (const auto &action : plan.actions) {
        auto item = new QTreeWidgetItem({actionText(action.kind), action.file, action.target, action.detail});
        item->setToolTip(3, action.detail + " (" + action.rule + ")");
        if (!action.automatic())
            item->setForeground(0, ui::current().warning);
        actions->addTopLevelItem(item);
    }
    summary->setText(QString("Java %1 → %2 · %3 to update, %4 to move, %5 for you to review%6\n%7")
        .arg(plan.from.isEmpty() ? QString("unknown") : plan.from, plan.to)
        .arg(plan.count(migrate::Action::Kind::UpdateMetadata) + plan.count(migrate::Action::Kind::UpdateJson))
        .arg(plan.count(migrate::Action::Kind::Move)).arg(plan.count(migrate::Action::Kind::Review))
        .arg(plan.baselineUsed ? QString(" · vanilla baselines compared") : QString(), plan.notes.join('\n')));
    status->setText(plan.automaticActions() ? "Review the plan, then migrate. Each changed file is journaled first."
                                            : "There is nothing to migrate automatically.");
}
void MigrateDialog::preview() {
    if (busy())
        return;
    planning = true;
    havePlan = false;
    status->setText("Planning…");
    sync();
    const auto root = context.root, version = target->currentData().toString();
    const bool range = extend->isChecked();
    const auto blocked = context.blocked ? context.blocked() : QStringList();
    planWatcher.setFuture(QtConcurrent::run([root, version, range, blocked] {
        return migrate::planMigration(root, optionsFor(root, version, range, blocked));
    }));
}
void MigrateDialog::apply() {
    if (busy() || !havePlan || current.automaticActions() == 0)
        return;
    if (QMessageBox::question(this, "Migrate pack",
            QString("Apply %1 change(s) for Java %2? Originals are journaled first and a failed step restores the pack. "
                    "%3 file(s) need your review and are not touched.")
                .arg(current.automaticActions()).arg(current.to).arg(current.count(migrate::Action::Kind::Review)),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
        return;
    running = true;
    status->setText("Migrating…");
    sync();
    const auto plan = current;
    runWatcher.setFuture(QtConcurrent::run([plan] { return migrate::executeMigration(plan); }));
}
void MigrateDialog::rollback() {
    if (busy())
        return;
    const auto journal = migrate::latestMigrationJournal(context.root);
    if (journal.isEmpty())
        return;
    if (QMessageBox::question(this, "Roll back migration",
            "Restore every file the last migration changed? If any of them was edited since, nothing is restored.",
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
        return;
    QString error;
    QStringList files;
    if (!migrate::rollbackMigration(context.root, journal, &error, &files)) {
        status->setText("Rollback stopped: " + error);
        return;
    }
    status->setText(QString("Rolled back %1 file(s).").arg(files.size()));
    havePlan = false;
    actions->clear();
    if (context.changed)
        context.changed(files);
    sync();
}
} // namespace nova
