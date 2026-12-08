// SPDX-License-Identifier: GPL-3.0-or-later
#include "harmonizer_dialog.h"
#include "theme.h"
#include <QtConcurrent>
#include <QtWidgets>

namespace nova {
// A row of swatches for the master palette; each shows its colour as a tooltip.
class SwatchStrip : public QWidget {
    std::vector<QRgb> colors;

  public:
    explicit SwatchStrip(QWidget *parent = nullptr) : QWidget(parent) {
        setMinimumHeight(32);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setAccessibleName("Master palette");
    }
    void setColors(const std::vector<QRgb> &next) {
        colors = next;
        QStringList names;
        for (const auto color : colors)
            names << QColor(color).name().toUpper();
        setToolTip(names.join("  "));
        setAccessibleDescription(names.join(", "));
        update();
    }
    QSize sizeHint() const override { return {320, 32}; }

  protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        const auto &theme = ui::current();
        if (colors.empty()) {
            painter.setPen(theme.muted);
            painter.drawText(rect(), Qt::AlignCenter, "Choose hero textures to extract a palette");
            return;
        }
        const double width = double(this->width()) / double(colors.size());
        for (size_t i = 0; i < colors.size(); ++i) {
            const QRectF box(i * width, 0, width, height());
            painter.fillRect(box, QColor(colors[i]));
        }
        painter.setPen(theme.border);
        painter.drawRect(rect().adjusted(0, 0, -1, -1));
    }
};

namespace {
constexpr int HeroColumn = 1;
QImage load(const QString &path) {
    QImageReader reader(path, "png");
    const auto size = reader.size();
    if (!size.isValid() || size.width() > 4096 || size.height() > 4096)
        return {};
    return reader.read().convertToFormat(QImage::Format_RGBA8888);
}
QPixmap thumbnail(const QImage &image, int edge) {
    if (image.isNull())
        return {};
    const int scale = std::max(1, edge / std::max(1, std::max(image.width(), image.height())));
    return QPixmap::fromImage(image.scaled(image.size() * scale, Qt::KeepAspectRatio, Qt::FastTransformation));
}
} // namespace

HarmonizerDialog::HarmonizerDialog(Context c, QWidget *parent) : QDialog(parent), context(std::move(c)) {
    setObjectName("harmonizerDialog");
    setWindowTitle("Palette Harmonizer");
    auto layout = new QVBoxLayout(this);
    layout->setSpacing(ui::SpaceM);
    auto intro = new QLabel("Pick hero textures that define the namespace's colours, then pull other textures toward "
                            "that palette. Transparency and shading are kept. Nothing changes until you apply.");
    intro->setWordWrap(true);
    intro->setProperty("role", "hint");
    layout->addWidget(intro);

    filter = new QLineEdit;
    filter->setObjectName("harmonizerFilter");
    filter->setPlaceholderText("Filter textures");
    filter->setClearButtonEnabled(true);
    layout->addWidget(filter);
    textures = new QTreeWidget;
    textures->setObjectName("harmonizerTextures");
    textures->setColumnCount(2);
    textures->setHeaderLabels({"Apply to", "Hero"});
    textures->setRootIsDecorated(false);
    textures->setUniformRowHeights(true);
    textures->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    textures->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    textures->setMinimumHeight(180);
    for (const auto &file : context.files) {
        if (!file.endsWith(".png", Qt::CaseInsensitive) || !file.startsWith("assets/"))
            continue;
        auto item = new QTreeWidgetItem({file, QString()});
        item->setCheckState(0, Qt::Unchecked);
        item->setCheckState(HeroColumn, file == context.selected ? Qt::Checked : Qt::Unchecked);
        textures->addTopLevelItem(item);
    }
    layout->addWidget(textures, 1);

    auto paletteRow = new QHBoxLayout;
    paletteRow->addWidget(new QLabel("Master palette"));
    colorCount = new QSpinBox;
    colorCount->setObjectName("harmonizerColors");
    colorCount->setRange(2, harmonize::MaxPaletteColors);
    colorCount->setValue(12);
    colorCount->setSuffix(" colours");
    paletteRow->addWidget(colorCount);
    extractButton = new QPushButton("Extract from heroes");
    extractButton->setObjectName("harmonizerExtract");
    paletteRow->addWidget(extractButton);
    paletteRow->addStretch();
    layout->addLayout(paletteRow);
    swatches = new SwatchStrip;
    swatches->setObjectName("harmonizerSwatches");
    layout->addWidget(swatches);

    auto sliders = new QGridLayout;
    strength = new QSlider(Qt::Horizontal);
    strength->setObjectName("harmonizerStrength");
    strength->setRange(0, 100);
    strength->setValue(100);
    strengthLabel = new QLabel;
    lightness = new QSlider(Qt::Horizontal);
    lightness->setObjectName("harmonizerLightness");
    lightness->setRange(0, 100);
    lightness->setValue(80);
    lightnessLabel = new QLabel;
    sliders->addWidget(new QLabel("Strength"), 0, 0);
    sliders->addWidget(strength, 0, 1);
    sliders->addWidget(strengthLabel, 0, 2);
    sliders->addWidget(new QLabel("Keep lightness"), 1, 0);
    sliders->addWidget(lightness, 1, 1);
    sliders->addWidget(lightnessLabel, 1, 2);
    sliders->setColumnStretch(1, 1);
    layout->addLayout(sliders);

    auto compare = new QHBoxLayout;
    for (auto [label, name, member] : {std::tuple{"Before", "harmonizerBefore", &before}, std::tuple{"After", "harmonizerAfter", &after}}) {
        auto column = new QVBoxLayout;
        column->addWidget(new QLabel(label), 0, Qt::AlignHCenter);
        *member = new QLabel;
        (*member)->setObjectName(name);
        (*member)->setMinimumSize(160, 160);
        (*member)->setAlignment(Qt::AlignCenter);
        (*member)->setFrameShape(QFrame::StyledPanel);
        column->addWidget(*member);
        compare->addLayout(column);
    }
    layout->addLayout(compare);

    toBackups = new QRadioButton("Update the textures, keeping backups in");
    toBackups->setObjectName("harmonizerInPlace");
    toBackups->setChecked(true);
    toCopies = new QRadioButton("Write harmonized copies to");
    toCopies->setObjectName("harmonizerCopies");
    directory = new QLineEdit(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/harmonizer-backups/" +
                              QFileInfo(context.root).fileName() + "-" + QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss"));
    directory->setObjectName("harmonizerDirectory");
    browse = new QPushButton("Browse…");
    auto destination = new QGridLayout;
    destination->addWidget(toBackups, 0, 0);
    destination->addWidget(toCopies, 1, 0);
    destination->addWidget(directory, 0, 1, 2, 1);
    destination->addWidget(browse, 0, 2, 2, 1);
    destination->setColumnStretch(1, 1);
    layout->addLayout(destination);

    summary = new QLabel;
    summary->setObjectName("harmonizerSummary");
    summary->setWordWrap(true);
    layout->addWidget(summary);
    status = new QLabel;
    status->setObjectName("harmonizerStatus");
    status->setWordWrap(true);
    layout->addWidget(status);
    auto buttons = new QHBoxLayout;
    buttons->addStretch();
    dryRunButton = new QPushButton("Dry run");
    dryRunButton->setObjectName("harmonizerDryRun");
    buttons->addWidget(dryRunButton);
    applyButton = new QPushButton("Apply");
    applyButton->setObjectName("harmonizerApply");
    ui::setPrimary(applyButton);
    buttons->addWidget(applyButton);
    auto close = new QPushButton("Close");
    buttons->addWidget(close);
    layout->addLayout(buttons);
    resize(760, 820);

    auto labels = [this] {
        strengthLabel->setText(QString("%1%").arg(strength->value()));
        lightnessLabel->setText(QString("%1%").arg(lightness->value()));
    };
    labels();
    connect(strength, &QSlider::valueChanged, this, [this, labels] { labels(); invalidate(); showPreview(); });
    connect(lightness, &QSlider::valueChanged, this, [this, labels] { labels(); invalidate(); showPreview(); });
    connect(filter, &QLineEdit::textChanged, this, [this](const QString &text) {
        for (int i = 0; i < textures->topLevelItemCount(); ++i)
            textures->topLevelItem(i)->setHidden(!text.isEmpty() && !textures->topLevelItem(i)->text(0).contains(text, Qt::CaseInsensitive));
    });
    connect(textures, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem *item, int column) {
        if (column == HeroColumn && item->checkState(HeroColumn) == Qt::Checked)
            item->setCheckState(0, Qt::Unchecked); // a hero is a reference, not a target
        invalidate();
    });
    connect(textures, &QTreeWidget::currentItemChanged, this, [this] { showPreview(); });
    connect(colorCount, &QSpinBox::valueChanged, this, [this] { invalidate(); });
    connect(extractButton, &QPushButton::clicked, this, &HarmonizerDialog::extract);
    connect(dryRunButton, &QPushButton::clicked, this, [this] { dryRun(); });
    connect(applyButton, &QPushButton::clicked, this, [this] { apply(); });
    connect(close, &QPushButton::clicked, this, &QDialog::accept);
    connect(toBackups, &QRadioButton::toggled, this, [this] { invalidate(); });
    connect(directory, &QLineEdit::textChanged, this, [this] { invalidate(); });
    connect(browse, &QPushButton::clicked, this, [this] {
        const auto chosen = QFileDialog::getExistingDirectory(this, "Choose a folder outside the resource pack", directory->text());
        if (!chosen.isEmpty())
            directory->setText(chosen);
    });
    connect(&watcher, &QFutureWatcherBase::finished, this, [this] {
        running = false;
        const auto report = watcher.result();
        status->setText(report.error.isEmpty()
            ? QString("%1 texture(s) harmonized%2%3. Manifest: %4").arg(report.done)
                  .arg(report.failed ? QString(" · %1 failed").arg(report.failed) : QString())
                  .arg(report.skipped ? QString(" · %1 skipped").arg(report.skipped) : QString(), report.manifest)
            : report.error);
        if (runPlan)
            currentPlan = *runPlan;
        QStringList written;
        for (const auto &item : currentPlan.items)
            if (item.status == batch::Item::Status::Done && runInPlace)
                written << item.relative;
        if (context.changed && !written.isEmpty())
            context.changed(written);
        invalidate();
        emit harmonized(report);
    });
    if (!checked(HeroColumn).isEmpty())
        extract();
    invalidate();
}
HarmonizerDialog::~HarmonizerDialog() {
    cancel->store(true);
    watcher.waitForFinished();
}
QStringList HarmonizerDialog::checked(int column) const {
    QStringList files;
    for (int i = 0; i < textures->topLevelItemCount(); ++i)
        if (textures->topLevelItem(i)->checkState(column) == Qt::Checked)
            files << textures->topLevelItem(i)->text(0);
    return files;
}
void HarmonizerDialog::setHeroes(const QStringList &files) {
    for (int i = 0; i < textures->topLevelItemCount(); ++i)
        textures->topLevelItem(i)->setCheckState(HeroColumn, files.contains(textures->topLevelItem(i)->text(0)) ? Qt::Checked : Qt::Unchecked);
}
void HarmonizerDialog::setTargets(const QStringList &files) {
    for (int i = 0; i < textures->topLevelItemCount(); ++i) {
        auto item = textures->topLevelItem(i);
        item->setCheckState(0, files.contains(item->text(0)) && item->checkState(HeroColumn) != Qt::Checked ? Qt::Checked : Qt::Unchecked);
    }
}
batch::Output HarmonizerDialog::output() const {
    batch::Output out;
    out.inPlace = toBackups->isChecked();
    if (out.inPlace)
        out.backupDirectory = directory->text().trimmed();
    else
        out.directory = directory->text().trimmed();
    return out;
}
void HarmonizerDialog::invalidate() {
    currentPlan = {};
    summary->setText(palette.empty() ? "Choose hero textures and extract a palette."
                                     : QString("%1-colour master palette. Choose the textures to harmonize, then run a dry run.").arg(palette.size()));
    applyButton->setEnabled(false);
    dryRunButton->setEnabled(!running && !palette.empty() && !checked(0).isEmpty());
    extractButton->setEnabled(!running && !checked(HeroColumn).isEmpty());
}
void HarmonizerDialog::extract() {
    std::vector<QImage> heroes;
    for (const auto &file : checked(HeroColumn).mid(0, 16)) {
        const auto image = load(context.root + '/' + file);
        if (!image.isNull())
            heroes.push_back(image);
    }
    palette = harmonize::extractMasterPalette(heroes, colorCount->value());
    swatches->setColors(palette);
    status->setText(palette.empty() ? "The hero textures have no visible pixels to take colours from." : QString());
    invalidate();
    showPreview();
}
void HarmonizerDialog::rebuildPipeline() {
    pipeline = {};
    pipeline.name = "Palette Harmonizer";
    pipeline.steps.push_back({"harmonize_palette", {{"palette", harmonize::paletteText(palette)}, {"strength", strength->value()},
                                                    {"preserve_luminance", lightness->value()}}});
}
void HarmonizerDialog::showPreview() {
    auto item = textures->currentItem();
    if (!item || palette.empty()) {
        before->clear();
        after->clear();
        return;
    }
    const auto image = load(context.root + '/' + item->text(0));
    harmonize::Settings settings;
    settings.palette = palette;
    settings.strength = strength->value();
    settings.luminance = lightness->value();
    before->setPixmap(thumbnail(image, 160));
    after->setPixmap(thumbnail(harmonize::apply(image, settings), 160));
}
bool HarmonizerDialog::dryRun() {
    if (running || palette.empty())
        return false;
    rebuildPipeline();
    // A texture with unsaved edits would be overwritten from its older file: never offered.
    const auto open = context.openDocuments ? context.openDocuments() : QStringList();
    QStringList targets, skipped;
    for (const auto &file : checked(0))
        (open.contains(QDir::cleanPath(context.root + '/' + file)) ? skipped : targets) << file;
    currentPlan = batch::plan(pipeline, context.root, targets, output());
    summary->setText(currentPlan.summary() +
                     (skipped.isEmpty() ? QString() : QString("\n%1 texture(s) with unsaved edits are left out: save them first.").arg(skipped.size())));
    for (const auto &item : currentPlan.items)
        if (item.status != batch::Item::Status::Ready)
            summary->setText(summary->text() + "\n" + item.relative + ": " + item.message);
    applyButton->setEnabled(currentPlan.ready > 0);
    return currentPlan.ready > 0;
}
void HarmonizerDialog::apply(bool confirmed) {
    if (running || currentPlan.ready == 0)
        return;
    if (!confirmed &&
        QMessageBox::question(this, "Apply palette",
            output().inPlace ? QString("Harmonize %1 texture(s)? Each original is copied to the backup folder first, and a manifest records every file.")
                                   .arg(currentPlan.ready)
                             : QString("Write %1 harmonized copy/copies? The originals stay untouched.").arg(currentPlan.ready),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
        return;
    running = true;
    applyButton->setEnabled(false);
    dryRunButton->setEnabled(false);
    status->setText("Harmonizing…");
    runPlan = std::make_shared<batch::Plan>(currentPlan);
    const auto plan = runPlan;
    const auto pipe = pipeline;
    const auto out = output();
    runInPlace = out.inPlace;
    const auto token = cancel;
    watcher.setFuture(QtConcurrent::run([plan, pipe, out, token] {
        ops::Context ctx;
        return batch::execute(pipe, *plan, out, ctx, token.get());
    }));
}
} // namespace nova
