// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "gamelog.h"
#include "validation.h"
#include <QComboBox>
#include <QFutureWatcher>
#include <QLabel>
#include <QPushButton>
#include <QTreeWidget>
#include <QWidget>
#include <QProgressBar>
namespace nova {
struct ResourceContext {
    QString root, asset, folder;
    Index index;
    std::shared_ptr<mc::Library> library;
    QMap<QString,QJsonObject> documents;
};
class ResourceTools : public QWidget {
    QTreeWidget *problems;
    QComboBox *scope;
    QLabel *status, *detail;
    QPushButton *run, *cancelButton, *open, *repair, *exportText, *exportJson;
    QPushButton *fixOne, *fixAll, *undoFix;
    QProgressBar *progress;
    mc::ValidationEngine engine;
    mc::ValidationReport report;
    std::shared_ptr<std::atomic_bool> cancel;
    QFutureWatcher<QPair<mc::ValidationEngine, mc::ValidationReport>> *watcher = nullptr;
    QString reportRoot;
    quint64 population = 0;
    QList<testing::ResourceWarning> minecraftWarnings;
    void populate(int offset = 0);
    void populateMinecraft();
    void select();
    void fix();
    // One-click autofixes: applied through revision-checked atomic writes with a journal, so
    // "Undo last fix" restores the originals.
    void applyAutofixes(const QVector<int> &findings, const QString &what);
    void fixSelected();
    void fixAllSafe();
    void undoLastFix();
    void refreshAutofixes();
    void exportReport(bool json);

  public:
    std::function<ResourceContext()> context;
    std::function<void(const QString &)> navigate;
    std::function<void(const QStringList &)> changed;
    explicit ResourceTools(QWidget *parent = nullptr);
    ~ResourceTools() override;
    void validate();
    void setMinecraftWarnings(const QList<testing::ResourceWarning> &warnings);
};
void createAssetDialog(const ResourceContext &, QWidget *parent,
                       const std::function<void(const QStringList &)> &created);
} // namespace nova
