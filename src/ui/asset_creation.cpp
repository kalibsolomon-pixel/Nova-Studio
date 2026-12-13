// SPDX-License-Identifier: GPL-3.0-or-later
#include "resourcetools.h"
#include "assets.h"
#include "creation.h"
#include "jsoneditor.h"
#include "theme.h"
#include <QtConcurrent>
#include <QtWidgets>

namespace nova {
namespace {
using Type = mc::AssetType;
using Shape = mc::ModelTemplate;
class TexturePreview final : public QLabel {
    QImage pixels;
    void renderPixels() {
        if (pixels.isNull())
            return clear();
        const auto bounds = (contentsRect().size() - QSize(12, 12)).expandedTo({1, 1});
        const auto scale = std::min(bounds.width() / pixels.width(), bounds.height() / pixels.height());
        const auto size = scale ? pixels.size() * scale :
            pixels.size().scaled(bounds, Qt::KeepAspectRatio).expandedTo({1, 1});
        QPixmap preview(size * devicePixelRatioF());
        preview.setDevicePixelRatio(devicePixelRatioF());
        QPainter painter(&preview);
        const QRect target(QPoint{}, size);
        painter.fillRect(target, ui::checkerBrush(8));
        painter.drawImage(target, pixels);
        painter.end();
        setPixmap(preview);
    }
    void resizeEvent(QResizeEvent *event) override {
        QLabel::resizeEvent(event);
        renderPixels();
    }
  public:
    void setPixels(const QImage &image) {
        pixels = image;
        setAccessibleName(QString("Texture preview %1 × %2").arg(pixels.width()).arg(pixels.height()));
        renderPixels();
    }
};
// Paint requests thumbnails only for visible suggestions. Size calculation and
// filtering must not schedule thousands of PNG reads or model renders.
class ReferenceDelegate final : public QStyledItemDelegate {
    AssetModel *previews;
  public:
    QString category;
    ReferenceDelegate(AssetModel *model, QListView *list) : QStyledItemDelegate(list), previews(model) {
        connect(model, &AssetModel::assetIconReady, list->viewport(), qOverload<>(&QWidget::update));
    }
    QSize sizeHint(const QStyleOptionViewItem &opt, const QModelIndex &) const override {
        return {0, qMax(32, opt.fontMetrics.height() + ui::SpaceM)};
    }
    void paint(QPainter *painter, const QStyleOptionViewItem &opt, const QModelIndex &index) const override {
        auto option = opt;
        initStyleOption(&option, index);
        const auto path = mc::Location::parse(option.text).asset(category);
        option.icon = previews->assetIcon(path);
        option.features |= QStyleOptionViewItem::HasDecoration;
        option.decorationSize = {24, 24};
        option.textElideMode = Qt::ElideMiddle;
        const auto style = option.widget ? option.widget->style() : QApplication::style();
        style->drawControl(QStyle::CE_ItemViewItem, &option, painter, option.widget);
    }
};
QString packNamespace(const ResourceContext &c) {
    for (const auto &path : {c.asset, c.folder})
        if (path.startsWith("assets/") && !path.section('/', 1, 1).isEmpty())
            return path.section('/', 1, 1);
    for (const auto &dir : c.index.directories.value("assets"))
        if (dir.startsWith("assets/") && dir != "assets/minecraft")
            return dir.section('/', 1, 1);
    return c.index.directories.contains("assets/minecraft") ? "minecraft" : "nova";
}
QString suggestedId(Type type, const QString &ns) {
    QString name;
    switch (type) {
    case Type::BlockSet:
    case Type::Blockstate: name = "new_block"; break;
    case Type::ItemSet:
    case Type::ItemDefinition: name = "new_item"; break;
    case Type::ItemModel: name = "item/new_item"; break;
    case Type::Texture:
    case Type::AnimatedTexture: name = "block/new_texture"; break;
    default: name = "block/new_model"; break;
    }
    return ns + ':' + name;
}
QString purpose(const QString &path) {
    if (path.endsWith(".png")) return "Texture";
    if (path.endsWith(".mcmeta")) return "Animation";
    if (path.section('/', 2, 2) == "blockstates") return "Blockstate";
    if (path.section('/', 2, 2) == "items") return "Item definition";
    return "Model";
}
} // namespace

bool createAssetDialog(const ResourceContext &c, QWidget *parent, AssetModel *previews, bool useSelectedTexture,
                       const QImage &artwork,
                       const std::function<QString(const QString &)> &conflict,
                       const std::function<void(const QStringList &, const QString &)> &created) {
    if (c.root.isEmpty() || !c.library) {
        QMessageBox::information(parent, "Create asset", "Open a resource pack first.");
        return false;
    }
    QDialog dialog(parent);
    dialog.setObjectName("createAssetDialog");
    dialog.setWindowTitle("Create Minecraft asset");
    dialog.resize(680, 640);
    auto layout = new QVBoxLayout(&dialog);
    layout->setSpacing(ui::SpaceL);
    auto form = new QFormLayout;
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    layout->addLayout(form);
    auto type = new QComboBox;
    type->setObjectName("assetType");
    auto option = [type](const QString &text, Type kind) { type->addItem(text, int(kind)); };
    option("Block set", Type::BlockSet);
    option("Item set", Type::ItemSet);
    const bool drawing = !artwork.isNull();
    if (!drawing) {
        option("Model / texture pair", Type::ModelTexturePair);
        option("Texture template", Type::Texture);
        option("Animated texture", Type::AnimatedTexture);
        option("Block model", Type::BlockModel);
        option("Item model", Type::ItemModel);
        option("Basic blockstate", Type::Blockstate);
        option("Item model definition", Type::ItemDefinition);
    }
    const auto kind = [type] { return Type(type->currentData().toInt()); };
    form->addRow("Create", type);
    auto tip = ui::hint({});
    tip->setWordWrap(true);
    form->addRow(QString(), tip);
    auto id = new QLineEdit;
    id->setObjectName("assetIdentifier");
    id->setPlaceholderText("namespace:path");
    id->setMaxLength(1024);
    auto idLabel = new QLabel;
    idLabel->setBuddy(id);
    form->addRow(idLabel, id);
    auto shape = new QComboBox;
    shape->setObjectName("assetTemplate");
    shape->addItems({"Full cube", "Single cuboid", "Crossed planes", "Flat item", "Layered item",
                     "Multi-element block"});
    form->addRow("Template", shape);
    auto existing = new QCheckBox("Use an existing texture");
    existing->setObjectName("reuseTexture");
    form->addRow(QString(), existing);
    auto ref = new QLineEdit;
    ref->setObjectName("assetReference");
    ref->setClearButtonEnabled(true);
    auto browse = new QPushButton("Browse…");
    browse->setAutoDefault(false);
    browse->setObjectName("browseAssetReferences");
    auto referenceRow = new QHBoxLayout;
    referenceRow->addWidget(ref, 1);
    referenceRow->addWidget(browse);
    auto refLabel = new QLabel;
    refLabel->setBuddy(ref);
    form->addRow(refLabel, referenceRow);
    auto size = new QSpinBox;
    size->setObjectName("assetTextureSize");
    size->setRange(1, 1024);
    size->setValue(16);
    size->setSuffix(" px");
    form->addRow("Texture side", size);

    auto heading = new QHBoxLayout;
    auto summary = ui::sectionTitle("Files to create");
    heading->addWidget(summary);
    heading->addStretch();
    const auto version = c.library->version();
    heading->addWidget(ui::hint("Minecraft " + version));
    layout->addLayout(heading);
    auto files = new QTreeWidget;
    files->setObjectName("assetFiles");
    files->setHeaderLabels({"Resource", "Pack path", "Size"});
    files->setRootIsDecorated(false);
    files->setUniformRowHeights(true);
    files->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    files->header()->setStretchLastSection(false);
    files->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    files->header()->setSectionResizeMode(1, QHeaderView::Stretch);
    files->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    files->setTextElideMode(Qt::ElideMiddle);
    files->setAccessibleName("Files to create");
    layout->addWidget(files);
    auto contents = new QStackedWidget;
    auto source = new ui::JsonEditor;
    source->setObjectName("assetPlan");
    source->setAccessibleName("Generated JSON");
    source->setReadOnly(true);
    contents->addWidget(source);
    auto image = new TexturePreview;
    image->setObjectName("assetTexturePreview");
    image->setAlignment(Qt::AlignCenter);
    image->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    contents->addWidget(image);
    auto message = ui::emptyState("Preparing preview…");
    message->setTextFormat(Qt::PlainText);
    message->setWordWrap(true);
    contents->addWidget(message);
    layout->addWidget(contents, 1);
    auto issue = new QLabel;
    issue->setObjectName("assetPlanIssue");
    issue->setWordWrap(true);
    issue->setTextFormat(Qt::PlainText);
    issue->setProperty("role", "warning");
    issue->hide();
    layout->addWidget(issue);
    auto row = new QHBoxLayout;
    row->addWidget(new QLabel("After creating"));
    auto after = new QComboBox;
    after->setObjectName("assetAfterCreate");
    after->setAccessibleName("After creating");
    row->addWidget(after);
    row->addStretch();
    auto buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    auto apply = buttons->addButton("Create", QDialogButtonBox::AcceptRole);
    apply->setObjectName("createAssetApply");
    ui::setPrimary(apply);
    row->addWidget(buttons);
    layout->addLayout(row);

    const auto ns = packNamespace(c);
    const auto selected = mc::Location::fromAsset(c.asset, "textures");
    if (selected.section(':', 1).startsWith("item/"))
        type->setCurrentIndex(type->findData(int(Type::ItemSet)));
    auto completer = new QCompleter(&dialog);
    completer->setFilterMode(Qt::MatchContains);
    completer->setCaseSensitivity(Qt::CaseInsensitive);
    auto suggestions = new QListView;
    suggestions->setUniformItemSizes(true);
    suggestions->setObjectName("assetReferenceSuggestions");
    suggestions->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    completer->setPopup(suggestions);
    auto delegate = new ReferenceDelegate(previews, suggestions);
    suggestions->setItemDelegate(delegate);
    auto references = new QStringListModel(completer);
    completer->setModel(references);
    ref->setCompleter(completer);
    auto showReferences = [=] {
        if (!browse->isVisible() || !browse->isEnabled())
            return;
        ref->setFocus();
        ref->selectAll();
        completer->setCompletionPrefix({});
        completer->complete();
        suggestions->setCurrentIndex(completer->currentIndex());
    };
    QObject::connect(browse, &QPushButton::clicked, &dialog, showReferences);
    auto shortcut = new QShortcut(QKeySequence(Qt::ALT | Qt::Key_Down), ref);
    shortcut->setContext(Qt::WidgetShortcut);
    QObject::connect(shortcut, &QShortcut::activated, &dialog, showReferences);
    QHash<QString, QStringList> cachedIds;
    QString lastSuggestion;
    auto fields = [&](bool reset) {
        const Type t = kind();
        const bool linked = t == Type::BlockSet || t == Type::ItemSet;
        const bool item = t == Type::ItemSet || t == Type::ItemModel;
        const bool association = t == Type::Blockstate || t == Type::ItemDefinition;
        const bool pixels = t == Type::Texture || t == Type::AnimatedTexture;
        const bool pair = t == Type::ModelTexturePair;
        const bool reuse = linked && existing->isChecked();
        const bool hasReference = (!pixels && !linked) || reuse;
        const bool hasImage = pixels || pair || (linked && !reuse);
        if (reset) {
            const auto suggestion = suggestedId(t, ns);
            if (id->text().isEmpty() || id->text() == lastSuggestion)
                id->setText(suggestion);
            lastSuggestion = suggestion;
            shape->setCurrentIndex(int(item ? Shape::FlatItem : Shape::Cube));
            ref->clear();
        }
        idLabel->setText(linked || association ? (t == Type::BlockSet || t == Type::Blockstate ? "Block ID" : "Item ID")
                                               : pixels ? "Texture ID" : "Model ID");
        tip->setText(drawing ? QString("Save the %1 × %2 chat preview as a new PNG with a matching model and %3.")
                                 .arg(artwork.width()).arg(artwork.height()).arg(item ? "item definition" : "blockstate")
                            : linked ? "Enter an existing game ID, such as " + ns + ":ruby. Nova links its model and texture."
                            : t == Type::AnimatedTexture ? "Create two square frames with matching animation metadata."
                            : pixels ? "Create a square checker texture you can paint over."
                            : pair ? "Create a model and a matching checker texture. Leave the texture ID blank to match the model."
                            : "Use a namespace and path without the file extension. Check the generated references below.");
        form->setRowVisible(shape, !pixels && !association);
        form->setRowVisible(existing, linked && !drawing);
        form->setRowVisible(referenceRow, hasReference);
        browse->setVisible(hasReference && !pair);
        form->setRowVisible(size, hasImage && !drawing);
        refLabel->setText(association ? "Model ID" : pair ? "New texture ID" : "Texture ID");
        ref->setPlaceholderText(reuse ? "Find a texture in this pack" : "Defaults to the same ID");
        if (hasReference && !pair) {
            const QString category = association ? "models" : "textures";
            delegate->category = category;
            if (!cachedIds.contains(category)) {
                auto &ids = cachedIds[category];
                for (const auto &path : c.index.files) {
                    const auto resource = mc::Location::fromAsset(path, category);
                    if (!resource.isEmpty())
                        ids << resource;
                }
            }
            references->setStringList(cachedIds.value(category));
            browse->setEnabled(references->rowCount() > 0);
            browse->setToolTip(browse->isEnabled() ? "Browse pack " + category + " (Alt+Down)" :
                                                    "No " + category + " in this pack yet.");
            if (reuse && ref->text().isEmpty()) {
                const auto game = mc::Location::parse(id->text().trimmed());
                const mc::Location matching{game.nameSpace, (item ? "item/" : "block/") + game.path};
                if (useSelectedTexture && !selected.isEmpty())
                    ref->setText(selected);
                else if (game.valid() && c.index.records.contains(matching.asset("textures")))
                    ref->setText(matching.id());
                else if (c.index.records.contains(c.asset))
                    ref->setText(selected);
            }
        } else {
            references->setStringList({});
        }
        const auto previous = after->currentData();
        after->clear();
        if (!pixels)
            after->addItem(association ? "Show in Models / UV" : "Open model", "json");
        if (hasImage)
            after->addItem("Open texture", "png");
        after->addItem("Keep current tab", "none");
        if (after->findData(previous) >= 0)
            after->setCurrentIndex(after->findData(previous));
    };

    mc::CreationPlan pending;
    auto showFile = [&] {
        const auto index = files->indexOfTopLevelItem(files->currentItem());
        if (index < 0 || index >= pending.files.size())
            return;
        const auto &file = pending.files.at(index);
        if (file.relative.endsWith(".png")) {
            image->setPixels(QImage::fromData(file.bytes, "PNG"));
            contents->setCurrentWidget(image);
        } else {
            source->setPlainText(QString::fromUtf8(file.bytes));
            contents->setCurrentWidget(source);
        }
    };
    QObject::connect(files, &QTreeWidget::currentItemChanged, &dialog, showFile);
    auto check = [&] {
        auto error = pending.error;
        if (pending.valid() && !existing->isHidden() && existing->isChecked()) {
            const auto relative = mc::Location::parse(ref->text().trimmed()).asset("textures");
            QString absolute;
            if (!mc::safeDestination(c.root, relative, &absolute) || !QFileInfo(absolute).isFile())
                error = "The selected texture is no longer available in this pack. Choose another texture.";
        }
        if (pending.valid() && error.isEmpty())
            for (const auto &file : std::as_const(pending.files))
                if (!(error = conflict(file.relative)).isEmpty())
                    break;
        issue->setText(error);
        issue->setVisible(!error.isEmpty());
        apply->setEnabled(error.isEmpty() && pending.valid());
    };
    auto showPlan = [&](mc::CreationPlan plan) {
        pending = std::move(plan);
        const auto count = pending.files.size();
        summary->setText(count == 1 ? "1 file to create" : count ? QString("%1 files to create").arg(count) : "Files to create");
        apply->setText(count > 1 ? QString("Create %1 files").arg(count) : "Create");
        int rowHeight = files->fontMetrics().height() + ui::SpaceL;
        for (const auto &file : std::as_const(pending.files)) {
            auto entry = new QTreeWidgetItem(files, {purpose(file.relative), file.relative,
                                                     QLocale().formattedDataSize(file.bytes.size())});
            entry->setToolTip(1, file.relative);
        }
        if (count) {
            files->setCurrentItem(files->topLevelItem(drawing ? count - 1 : 0));
            rowHeight = files->visualItemRect(files->topLevelItem(0)).height();
        } else {
            message->setText("Enter a valid asset ID to preview the files.");
        }
        files->setFixedHeight(files->header()->sizeHint().height() + qMax(1, int(count)) * rowHeight +
                              files->frameWidth() * 2 + ui::SpaceS);
        check();
    };

    // Coalesce typing and keep PNG generation off the UI thread. A stale result
    // must never enable Create, even if the next preview is still pending.
    QTimer debounce;
    debounce.setSingleShot(true);
    debounce.setInterval(120);
    QFutureWatcher<mc::CreationPlan> watcher;
    bool busy = false, changed = false;
    auto invalidate = [&] {
        changed = true;
        pending = {};
        apply->setEnabled(false);
        files->clear();
        source->clear();
        image->setPixels({});
        issue->hide();
        message->setText("Preparing preview…");
        contents->setCurrentWidget(message);
        debounce.start();
    };
    QObject::connect(&debounce, &QTimer::timeout, &dialog, [&] {
        if (busy)
            return;
        changed = false;
        mc::CreationRequest request;
        request.type = kind();
        request.id = id->text().trimmed();
        request.shape = Shape(shape->currentIndex());
        request.texture = ref->isHidden() ? QString{} : ref->text().trimmed();
        request.textureSize = size->value();
        request.artwork = artwork;
        request.version = version;
        const auto location = mc::Location::parse(request.id);
        auto reject = [&](const QString &why) { showPlan({c.root, why, {}}); };
        if (!request.id.contains(':') || !location.valid() || request.id.endsWith(".json") || request.id.endsWith(".png"))
            return reject("Use a lowercase namespace:path without the extension, for example " + lastSuggestion + ".");
        if (!existing->isHidden() && existing->isChecked()) {
            const auto texture = mc::Location::parse(request.texture).asset("textures");
            if (texture.isEmpty() || !c.index.records.contains(texture))
                return reject("Choose an existing pack texture or clear Use an existing texture.");
        }
        busy = true;
        watcher.setFuture(QtConcurrent::run([root = c.root, request] { return mc::planCreation(root, request); }));
    });
    QObject::connect(&watcher, &QFutureWatcher<mc::CreationPlan>::finished, &dialog, [&] {
        busy = false;
        if (!changed)
            showPlan(watcher.result());
        else if (!debounce.isActive())
            debounce.start(0);
    });
    QObject::connect(type, &QComboBox::currentIndexChanged, &dialog, [&] { fields(true); invalidate(); });
    QObject::connect(existing, &QCheckBox::toggled, &dialog, [&] { fields(false); invalidate(); });
    QObject::connect(id, &QLineEdit::textChanged, &dialog, invalidate);
    QObject::connect(shape, &QComboBox::currentIndexChanged, &dialog, invalidate);
    QObject::connect(ref, &QLineEdit::textChanged, &dialog, invalidate);
    QObject::connect(size, &QSpinBox::valueChanged, &dialog, invalidate);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        check();
        if (!apply->isEnabled())
            return;
        apply->setEnabled(false);
        const auto result = mc::executeCreation(pending);
        QString open;
        if (result.complete)
            for (const auto &path : result.written)
                if (path.endsWith('.' + after->currentData().toString())) {
                    open = path;
                    break;
                }
        if (!result.written.isEmpty())
            created(result.written, open);
        if (result.complete) {
            dialog.accept();
            return;
        }
        auto error = result.error;
        if (!result.written.isEmpty())
            error += "\nUse Resources → Recover Partial Creation… with " + result.journal;
        issue->setText(error);
        issue->show();
    });
    fields(true);
    if (useSelectedTexture && !selected.isEmpty()) {
        if (drawing || c.index.records.contains(c.asset)) {
            const auto resource = mc::Location::parse(selected);
            auto path = resource.path;
            if (path.startsWith("item/") || path.startsWith("block/"))
                path = path.section('/', 1);
            id->setText(resource.nameSpace + ':' + path);
            existing->setChecked(!drawing);
        } else {
            // A missing reference from Related Assets already names its full texture ID.
            type->setCurrentIndex(type->findData(int(Type::Texture)));
            id->setText(selected);
        }
    }
    invalidate();
    files->setFixedHeight(files->fontMetrics().height() * 6);
    id->setFocus();
    id->selectAll();
    return dialog.exec() == QDialog::Accepted;
}
} // namespace nova
