// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Tools > Palette Harmonizer…: extracts a master palette from hero textures, previews the result on a
// target, and applies it to a chosen set of textures through the batch pipeline (dry run, backups
// outside the pack, manifest).
#include "batch.h"
#include "palette_harmonizer.h"
#include <QDialog>
#include <QFutureWatcher>
#include <functional>
#include <memory>

class QCheckBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QRadioButton;
class QSlider;
class QSpinBox;
class QTreeWidget;
class QTreeWidgetItem;
namespace nova {
class SwatchStrip;
class HarmonizerDialog : public QDialog {
    Q_OBJECT
  public:
    struct Context {
        QString root;
        QStringList files;     // project-relative index entries
        QString selected;      // the asset selected in the explorer, offered as the hero
        std::function<QStringList()> openDocuments; // absolute PNG paths with unsaved edits
        std::function<void(const QStringList &)> changed; // project-relative files written
    };
    HarmonizerDialog(Context context, QWidget *parent = nullptr);
    ~HarmonizerDialog() override;
    const std::vector<QRgb> &masterPalette() const { return palette; }
    const batch::Plan &plan() const { return currentPlan; }
    bool busy() const { return running; }
    // The same steps the buttons perform, for tests and automation.
    void setHeroes(const QStringList &files);
    void setTargets(const QStringList &files);
    void extract();
    bool dryRun();
    void apply(bool confirmed = false);
  signals:
    void harmonized(const nova::batch::Report &report);

  private:
    Context context;
    std::vector<QRgb> palette;
    batch::Plan currentPlan;
    batch::Pipeline pipeline;
    bool running = false, runInPlace = false;
    std::shared_ptr<batch::Plan> runPlan; // the plan being executed; its items carry each result
    std::shared_ptr<std::atomic_bool> cancel = std::make_shared<std::atomic_bool>(false);
    QTreeWidget *textures;
    QLineEdit *filter, *directory;
    QSpinBox *colorCount;
    QSlider *strength, *lightness;
    QLabel *strengthLabel, *lightnessLabel, *before, *after, *summary, *status;
    SwatchStrip *swatches;
    QRadioButton *toBackups, *toCopies;
    QPushButton *extractButton, *dryRunButton, *applyButton, *browse;
    QFutureWatcher<batch::Report> watcher;
    QStringList checked(int column) const;
    void rebuildPipeline();
    void invalidate();
    void showPreview();
    batch::Output output() const;
};
} // namespace nova
