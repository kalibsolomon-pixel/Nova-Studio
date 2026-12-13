// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "gamelog.h"
#include "validation.h"
#include <QComboBox>
#include <QFutureWatcher>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTreeWidget>
#include <QWidget>
#include <QProgressBar>
namespace nova {
class AssetModel;
struct ResourceContext {
    QString root, asset, folder;
    Index index;
    std::shared_ptr<mc::Library> library;
    QMap<QString,QJsonObject> documents;
};
class ResourceTools : public QWidget {
    QTreeWidget *problems;
    QComboBox *scope, *issueType;
    QLineEdit *filter;
    QLabel *status, *detail, *matchCount, *empty;
    QPushButton *run, *cancelButton, *open, *repair, *exportButton;
    QPushButton *fixOne, *fixAll, *undoFix, *clearFilters;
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
    void filterIssues(int first = 0);
    int visibleIssues = 0;
    QVector<int> visibleSafeFixes;
    void select();
    void fix();
    // One-click autofixes: applied through revision-checked atomic writes with a journal, so
    // "Undo last fix" restores the originals.
    bool reportCurrent(quint64 generation) const;
    void applyAutofixes(quint64 generation, const QVector<int> &findings, const QString &what);
    void fixSelected();
    void fixAllSafe();
    void undoLastFix();
    void refreshUndo();
    void revalidateAfterEdit();
    void exportReport(bool json);

  public:
    std::function<ResourceContext()> context;
    std::function<void(const QString &path, int line, const QString &message)> navigate;
    std::function<void(const QStringList &)> changed;
    explicit ResourceTools(QWidget *parent = nullptr);
    ~ResourceTools() override;
    void validate();
    void projectChanged();
    void setMinecraftWarnings(const QList<testing::ResourceWarning> &warnings);
};
bool createAssetDialog(const ResourceContext &, QWidget *parent, AssetModel *previews, bool useSelectedTexture,
                       const QImage &artwork,
                       const std::function<QString(const QString &)> &conflict,
                       const std::function<void(const QStringList &, const QString &)> &created);
} // namespace nova
