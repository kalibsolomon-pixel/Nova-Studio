// SPDX-License-Identifier: GPL-3.0-or-later
#include "agent_tasks.h"
#include "assets.h"
#include "inspection.h"
#include "scope.h"
#include "pixel_art.h"
#include "texture_edit.h"
#include "service.h"
#include "models.h"
#include "theme.h"
#include <QtWidgets>

namespace nova {
bool agentTextureFolder(const QString &path) {
    if (!path.startsWith("assets/") || path.section('/', 2, 2) != "textures")
        return false;
    const auto sub = path.section('/', 3);
    return mcp::creationAssetPath(path.section('/', 1, 1), sub.isEmpty() ? "x" : sub + "/x", false) == path + "/x.png";
}
namespace {
// Keep the order in which colours occur so repeated tasks use stable indices.
// Never truncate a reference image to an arbitrary subset of its colours.
std::vector<QRgb> drawingColours(const QImage &image) {
    if (image.width() > texture::MaxSide || image.height() > texture::MaxSide)
        return {};
    std::vector<QRgb> result;
    QSet<QRgb> seen;
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x) {
            const auto pixel = image.pixel(x, y);
            if (qAlpha(pixel) && !seen.contains(pixel)) {
                if (seen.size() == texture::MaxPalette)
                    return {};
                result.push_back(pixel);
                seen.insert(pixel);
            }
        }
    return result;
}

QJsonArray paletteValues(const std::vector<QRgb> &colours) {
    QJsonArray values;
    for (auto pixel : colours) {
        const auto colour = QColor::fromRgba(pixel);
        auto value = colour.name(QColor::HexRgb);
        if (colour.alpha() != 255)
            value += QString::number(colour.alpha(), 16).rightJustified(2, '0');
        values.append(value.toUpper());
        if (values.size() == texture::MaxPalette)
            break;
    }
    return values;
}

void showColours(QLabel *strip, const QJsonArray &values) {
    const int count = int(values.size());
    if (!count)
        return;
    const int columns = count > 31 ? (count + 1) / 2 : count;
    const int side = qBound(5, 160 / columns, 16);
    QPixmap swatches(columns * side, side * (count > 31 ? 2 : 1));
    QPainter painter(&swatches);
    painter.fillRect(swatches.rect(), ui::checkerBrush(3));
    QStringList hex;
    for (int i = 0; i < count; ++i) {
        hex << values[i].toString();
        QRgb colour = 0;
        if (texture::parseColor(hex.last(), &colour))
            painter.fillRect(QRect(i % columns * side, i / columns * side, side, side), QColor::fromRgba(colour));
    }
    painter.end();
    strip->setPixmap(swatches);
    strip->setAccessibleName(QString("%1 palette colours").arg(count));
    strip->setToolTip(hex.join(" "));
}

const QString drawingInstructions = QStringLiteral(
    "Reply with one JSON object: palette (#RRGGBB or #RRGGBBAA strings) and rows "
    "(one string per pixel row, indices 0-9a-zA-Z, dot for transparent). If you already have a PNG, "
    "return {\"pngBase64\":\"...\"} (raw base64, static PNG up to 45 KiB) or one inline PNG image. Do not call tools.");
// The view requests only visible rows. Filtering never changes the checked set.
class TextureChoices final : public QAbstractListModel {
    QStringList files, tabs, nearby, matches;
    const AgentTaskContext &context;
    QString query, scope;
    const QString folder;
    int next = 0;
    bool loaded = false, selectedOnly = false;
    void loadSlice(const QSet<QString> &previous) {
        QElapsedTimer slice;
        slice.start();
        while (next < context.files.size()) {
            const auto &path = context.files.at(next++);
            if (!mc::Location::fromAsset(path, "textures").isEmpty() && mcp::logicalAsset(path)) {
                files.append(path);
                if (context.openTextures.contains(path))
                    tabs.append(path);
                if (!folder.isEmpty() && path.startsWith(folder) && path.indexOf('/', folder.size()) < 0)
                    nearby.append(path);
            }
            if (next % 64 == 0 && slice.hasExpired(4)) {
                QTimer::singleShot(0, this, [this, previous] { loadSlice(previous); });
                return;
            }
        }
        for (const auto &path : std::as_const(files))
            if (previous.contains(path))
                checked.insert(path);
        loaded = true;
        filter(query, false, scope);
    }
  public:
    QSet<QString> checked;
    TextureChoices(const AgentTaskContext &context, QListView *view, const QString &directory)
        : QAbstractListModel(view), context(context), folder(directory.isEmpty() ? QString{} : directory + '/') {
        if (context.previews)
            connect(context.previews, &AssetModel::assetIconReady, view->viewport(), qOverload<>(&QWidget::update));
    }
    void load(const QStringList &previous) {
        if (!loaded && !next)
            loadSlice(QSet<QString>(previous.begin(), previous.end()));
    }
    bool loading() const { return !loaded; }
    bool empty() const { return files.isEmpty(); }
    QString limit(const QSet<QString> &paths) const {
        if (paths.size() > 64)
            return "Choose up to 64 textures per task.";
        if (context.editing) {
            const auto available = qMax(0, mcp::MaxOpenTextureDocuments - int(context.openTextures.size()));
            const auto required = std::count_if(paths.cbegin(), paths.cend(),
                [&](const auto &path) { return !context.openTextures.contains(path); });
            if (required > available)
                return QString("Nova can open %1 more textures. Select fewer files or close some tabs.").arg(available);
        }
        return {};
    }
    QString selectProblem() const {
        if (matches.isEmpty())
            return "No matching textures.";
        if (matches.size() > 64)
            return "Narrow the search to at most 64 results.";
        auto combined = checked;
        for (const auto &match : matches)
            combined.insert(match);
        if (combined.size() == checked.size())
            return "All matching textures are already selected.";
        return limit(combined);
    }
    void filter(const QString &text, bool onlyChecked, const QString &within) {
        query = text;
        scope = within;
        if (!loaded)
            return;
        beginResetModel();
        selectedOnly = onlyChecked;
        auto needle = query.trimmed();
        if (needle.count(':') == 1)
            needle = "assets/" + needle.section(':', 0, 0) + "/textures/" + needle.section(':', 1);
        if (onlyChecked) {
            matches = checked.values();
            matches.sort();
        } else
            matches = scope == "tabs" ? tabs : scope == "folder" ? nearby : files;
        if (!needle.isEmpty())
            matches = matches.filter(needle, Qt::CaseInsensitive);
        endResetModel();
    }
    int rowCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : int(matches.size());
    }
    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid() || index.row() >= matches.size())
            return {};
        const auto &path = matches.at(index.row());
        if (role == Qt::DisplayRole)
            return mc::Location::fromAsset(path, "textures");
        if (role == Qt::ToolTipRole || role == Qt::AccessibleTextRole)
            return path;
        if (role == Qt::DecorationRole) {
            QPixmap icon(24, 24);
            QPainter painter(&icon);
            painter.fillRect(icon.rect(), ui::checkerBrush(4));
            if (const auto doc = context.openTextures.value(path).lock()) {
                const auto size = doc->image.size().scaled(icon.size(), Qt::KeepAspectRatio).expandedTo({1, 1});
                QRect box(QPoint{}, size);
                box.moveCenter(icon.rect().center());
                painter.drawImage(box, doc->image);
            } else if (context.previews)
                painter.drawPixmap(icon.rect(), context.previews->assetIcon(path).pixmap(64, 64));
            painter.end();
            return QIcon(icon);
        }
        if (role == Qt::CheckStateRole)
            return checked.contains(path) ? Qt::Checked : Qt::Unchecked;
        return {};
    }
    Qt::ItemFlags flags(const QModelIndex &index) const override {
        return QAbstractListModel::flags(index) | Qt::ItemIsUserCheckable;
    }
    bool setData(const QModelIndex &index, const QVariant &value, int role) override {
        if (role != Qt::CheckStateRole || !index.isValid() || index.row() >= matches.size())
            return false;
        const auto &path = matches.at(index.row());
        if (value.toInt() == Qt::Checked)
            checked.insert(path);
        else {
            checked.remove(path);
            if (selectedOnly) {
                beginRemoveRows({}, index.row(), index.row());
                matches.removeAt(index.row());
                endRemoveRows();
                return true;
            }
        }
        emit dataChanged(index, index, {role});
        return true;
    }
    void selectMatches(bool clear) {
        beginResetModel();
        if (clear) {
            checked.clear();
            if (selectedOnly)
                matches.clear();
        } else
            for (const auto &path : std::as_const(matches))
                checked.insert(path);
        endResetModel();
    }
};
} // namespace

QString AgentTask::summary() const {
    QStringList parts;
    switch (kind) {
    case Draw:
        parts << (output == "review" ? "Review in chat" : output == "save" ? "Save new PNG" : "Open as draft")
              << QString("%1 × %2").arg(size.width()).arg(size.height());
        break;
    case Retexture: parts << (output == "overlay" ? "Review overlay in chat" : "Retexture"); break;
    case Recolour: parts << QString("%1 selected texture%2").arg(targets.size()).arg(targets.size() == 1 ? "" : "s"); break;
    case Related: parts << "Find related assets"; break;
    case Audit: parts << "Check this pack"; break;
    }
    if (!palette.isEmpty())
        parts << QString("%1 colours").arg(palette.size());
    if (!referencePixels.isEmpty())
        parts << (previewReference.isNull() ? "Texture reference" : "Chat reference");
    if (!styleNotes.isEmpty())
        parts << "Style notes";
    return parts.join(" · ");
}

void ArtworkReply::append(const QString &chunk) {
    if (text.size() + chunk.size() > 64 * 1024)
        overflow = true;
    else if (!overflow)
        text += chunk;
}
void ArtworkReply::attach(const QJsonObject &content) {
    const auto data = content["data"].toString();
    if (content["type"] != "image" || content["mimeType"] != "image/png" || !png.isEmpty() ||
        data.isEmpty() || data.size() > 61440)
        overflow = true;
    else
        png = data;
}
QString ArtworkReply::decode(QJsonObject &drawing, QImage &pixels) const {
    if (overflow)
        return "Ask for one small PNG or one palette drawing under 64 KiB.";
    if (!png.isEmpty()) {
        if (!palette.isEmpty())
            return "This task uses a fixed palette. Ask for indexed pixel rows.";
        drawing = {{"pngBase64", png}};
    } else {
        auto json = text.trimmed();
        if (json.startsWith("```") && json.endsWith("```") && json.contains('\n'))
            json = json.section('\n', 1).chopped(3).trimmed();
        drawing = QJsonDocument::fromJson(json.toUtf8()).object();
        if (drawing.contains("pngBase64")) {
            if (!palette.isEmpty())
                return "This task uses a fixed palette. Ask for indexed pixel rows.";
            if (drawing.size() != 1 || !drawing.value("pngBase64").isString())
                return "A PNG reply must contain only the pngBase64 string.";
        } else if (!palette.isEmpty()) {
            if (drawing.contains("palette") && drawing["palette"].toArray() != palette)
                return "The reply changed the requested palette. Ask for rows only.";
            drawing["palette"] = palette;
        }
        if (!drawing.contains("pngBase64") &&
            (drawing.size() != 2 || !drawing.contains("rows") || !drawing.contains("palette")))
            return "The reply needs a JSON object containing only palette and rows, or one inline PNG.";
    }
    const auto result = mcp::pixelArtImage(drawing, pixels);
    if (result.contains("error"))
        return result["error"].toObject()["message"].toString("Could not read this drawing.");
    if (pixels.size() != size)
        return QString("The agent sent %1 × %2 pixels. Request %3 × %4 to match this task.")
            .arg(pixels.width()).arg(pixels.height()).arg(size.width()).arg(size.height());
    return {};
}

AgentTask prepareAgentTask(QWidget *parent, const QString &brief, const AgentTaskContext &context,
                           const AgentTask &previous) {
    const auto drawingReference = previous.kind == AgentTask::Draw && !previous.referencePath.isEmpty()
        ? previous.referencePath : context.asset;
    auto asset = drawingReference;
    const auto &colours = context.colours;
    const bool editing = context.editing;
    QDialog dialog(parent);
    dialog.setObjectName("agentTaskDialog");
    dialog.setWindowTitle("Prepare an agent task");
    dialog.resize(510, 410);
    auto layout = new QVBoxLayout(&dialog);
    auto task = new QComboBox;
    task->setAccessibleName("Task");
    task->setObjectName("agentTaskKind");
    using enum AgentTask::Kind;
    task->addItem("Create pixel art", Draw);
    if (!context.chatOnly) {
        if (previous.kind == Retexture || std::any_of(context.openAssets.begin(), context.openAssets.end(),
                [](const QString &path) { return path.endsWith(".png"); }))
            task->addItem("Retexture the open texture", Retexture);
        task->addItem("Recolour a set of textures", Recolour);
        if (!context.openAssets.isEmpty() || previous.kind == Related)
            task->addItem("Find related assets", Related);
        task->addItem("Check this pack for problems", Audit);
    }
    layout->addWidget(task);
    auto target = new QComboBox;
    target->setObjectName("agentTaskTarget");
    target->setAccessibleName("Task target");
    target->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    target->setMinimumContentsLength(16);
    layout->addWidget(target);
    auto details = new QWidget;
    auto form = new QFormLayout(details);
    form->setContentsMargins(0, ui::SpaceS, 0, 0);
    auto folder = new QComboBox;
    folder->setObjectName("agentTextureFolder");
    folder->setAccessibleName("Texture folder");
    folder->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    folder->setMinimumContentsLength(16);
    const auto current = QFileInfo(asset).path();
    for (const auto &dir : context.folders) {
        const auto sub = dir.section('/', 3);
        if (!agentTextureFolder(dir))
            continue;
        const auto ns = dir.section('/', 1, 1);
        folder->addItem(ns + " / textures" + (sub.isEmpty() ? QString{} : '/' + sub), dir);
    }
    int index = folder->findData(context.preferredFolder);
    if (index < 0)
        index = folder->findData(current);
    if (index >= 0)
        folder->setCurrentIndex(index);
    form->addRow("Folder", folder);
    auto name = new QLineEdit;
    name->setObjectName("agentTextureName");
    name->setAccessibleName("New texture filename");
    name->setPlaceholderText("e.g. ruby_ore");
    name->setMaxLength(200);
    auto fileRow = new QHBoxLayout;
    fileRow->addWidget(name, 1);
    auto extension = ui::hint(".png");
    fileRow->addWidget(extension);
    form->addRow("Filename", fileRow);
    auto dimensions = new QHBoxLayout;
    auto side = [](const QString &title) {
        auto value = new QSpinBox;
        value->setObjectName("agentTexture" + title);
        value->setAccessibleName(title + " in pixels");
        value->setRange(1, 256);
        value->setValue(16);
        value->setSuffix(" px");
        return value;
    };
    auto width = side("Width"), height = side("Height");
    dimensions->addWidget(width, 1);
    dimensions->addWidget(new QLabel("×"), 0, Qt::AlignCenter);
    dimensions->addWidget(height, 1);
    const bool variant = !previous.previewReference.isNull();
    const auto imageFor = [&](const QString &path) {
        return context.referenceImage && path.endsWith(".png") && context.openAssets.contains(path)
            ? context.referenceImage(path) : QImage{};
    };
    const auto source = variant ? previous.previewReference : imageFor(drawingReference);
    auto sizes = new QPushButton("Presets…", details);
    sizes->setObjectName("agentSizePresets");
    sizes->setAccessibleName("Texture size presets");
    sizes->setAutoDefault(false);
    auto menu = new QMenu(sizes);
    sizes->setMenu(menu);
    const auto preset = [&](QSize size, const QString &prefix = {}) {
        const auto label = prefix + QString("%1 × %2").arg(size.width()).arg(size.height());
        return menu->addAction(label, details, [=] {
            width->setValue(size.width());
            height->setValue(size.height());
        });
    };
    if (!source.isNull() && source.width() <= texture::MaxSide && source.height() <= texture::MaxSide) {
        preset(source.size(), variant ? "Chat preview · " : "Open texture · ")->setObjectName("agentMatchSize");
        menu->addSeparator();
    }
    for (int n : {8, 16, 32, 64, 128, 256})
        preset({n, n});
    dimensions->addWidget(sizes);
    form->addRow("Size", dimensions);
    auto match = new QCheckBox("Use", details);
    match->setObjectName("agentUsePalette");
    match->setAccessibleName("Use selected palette");
    match->setToolTip("Include just these colours. Sharing the reference pixels is a separate choice.");
    auto palettes = new QComboBox(details);
    palettes->setObjectName("agentPaletteSource");
    palettes->setAccessibleName("Palette source");
    const auto active = paletteValues(colours);
    const auto sampled = paletteValues(drawingColours(source));
    if (!active.isEmpty())
        palettes->addItem(colours.size() > texture::MaxPalette ? "Active · first 62" : "Active palette", active);
    if (!sampled.isEmpty())
        palettes->addItem(variant ? "Chat preview" : "Open texture", sampled);
    if (!previous.palette.isEmpty()) {
        int previousIndex = palettes->findData(previous.palette);
        if (previousIndex < 0) {
            previousIndex = palettes->count();
            palettes->addItem("Previous colours", previous.palette);
        }
        palettes->setCurrentIndex(previousIndex);
        match->setChecked(true);
    }
    if (!palettes->count()) {
        match->hide();
        palettes->hide();
    } else {
        auto strip = new QLabel;
        strip->setObjectName("agentPaletteColours");
        showColours(strip, palettes->currentData().toJsonArray());
        QObject::connect(palettes, &QComboBox::currentIndexChanged, strip, [=] {
            showColours(strip, palettes->currentData().toJsonArray());
        });
        QObject::connect(palettes, &QComboBox::activated, match, [match] { match->setChecked(true); });
        auto row = new QHBoxLayout;
        row->addWidget(match);
        row->addWidget(palettes);
        row->addStretch();
        row->addWidget(strip);
        form->addRow("Colours", row);
    }
    auto output = new QComboBox;
    output->setObjectName("agentTextureOutput");
    if (editing)
        output->addItem("Open as a draft", "draft");
    output->addItem("Review in chat", "review");
    if (editing)
        output->addItem("Save the new PNG to the pack", "save");
    output->setEnabled(editing);
    form->addRow("Result", output);
    if (!previous.path.isEmpty()) {
        folder->setCurrentIndex(folder->findData(QFileInfo(previous.path).path()));
        name->setText(QFileInfo(previous.path).completeBaseName());
        width->setValue(previous.size.width());
        height->setValue(previous.size.height());
        const int mode = output->findData(previous.output);
        if (mode >= 0)
            output->setCurrentIndex(mode);
    }
    layout->addWidget(details);
    QSize canvas;
    bool canOverlay = false;
    auto retexture = new QComboBox;
    retexture->setObjectName("agentRetextureOutput");
    retexture->setAccessibleName("Retexture result");
    retexture->addItem(editing ? "Edit the active layer as a draft" : "Suggest changes", "direct");
    retexture->addItem("Review overlay in chat", "overlay");
    if (previous.output == "overlay")
        retexture->setCurrentIndex(1);
    layout->addWidget(retexture);
    auto selection = new QWidget;
    auto picker = new QVBoxLayout(selection);
    picker->setContentsMargins(0, 0, 0, 0);
    auto search = new QLineEdit;
    search->setObjectName("agentTargetFilter");
    search->setAccessibleName("Filter pack textures");
    search->setPlaceholderText("Filter by name, folder or ID…");
    search->setToolTip("Enter toggles a single match. Press Down to browse and Space to check a texture.");
    search->setClearButtonEnabled(true);
    auto only = new QCheckBox("Selected only");
    only->setObjectName("agentSelectedOnly");
    auto scope = new QComboBox;
    scope->setObjectName("agentTargetScope");
    scope->setAccessibleName("Textures to search");
    scope->addItem("All textures", "all");
    scope->addItem("Open tabs", "tabs");
    const auto directory = agentTextureFolder(context.preferredFolder) ? context.preferredFolder :
        agentTextureFolder(current) ? current : QString{};
    if (!directory.isEmpty()) {
        scope->addItem("This folder", "folder");
        scope->setItemData(scope->count() - 1, directory, Qt::ToolTipRole);
    }
    auto filters = new QHBoxLayout;
    filters->addWidget(scope);
    filters->addWidget(search, 1);
    filters->addWidget(only);
    picker->addLayout(filters);
    auto list = new QListView;
    list->setObjectName("agentTargetList");
    list->setAccessibleName("Textures to recolour");
    list->setUniformItemSizes(true);
    list->setIconSize({24, 24});
    list->setTextElideMode(Qt::ElideMiddle);
    list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list->setMinimumHeight(105);
    auto choices = new TextureChoices(context, list, directory);
    list->setModel(choices);
    auto empty = ui::hint({}, list->viewport());
    empty->setObjectName("agentTargetEmpty");
    empty->setAlignment(Qt::AlignCenter);
    empty->setWordWrap(true);
    auto emptyLayout = new QVBoxLayout(list->viewport());
    emptyLayout->addWidget(empty);
    picker->addWidget(list, 1);
    auto tools = new QHBoxLayout;
    auto count = ui::hint({});
    count->setObjectName("agentTargetCount");
    auto select = new QPushButton("Select matches");
    select->setObjectName("agentSelectMatches");
    auto clear = new QPushButton("Clear all");
    clear->setObjectName("agentClearTargets");
    select->setAutoDefault(false);
    clear->setAutoDefault(false);
    tools->addWidget(count, 1);
    tools->addWidget(select);
    tools->addWidget(clear);
    picker->addLayout(tools);
    layout->addWidget(selection, 2);
    QJsonObject pixels;
    auto reference = new QWidget;
    auto referenceRow = new QHBoxLayout(reference);
    referenceRow->setContentsMargins(0, 0, 0, 0);
    auto attach = new QCheckBox(variant ? "Use this chat preview as a reference" : "Include open texture as a reference");
    attach->setObjectName("agentIncludePixels");
    referenceRow->addWidget(attach);
    referenceRow->addStretch();
    auto caption = ui::hint({});
    auto swatch = new QLabel;
    swatch->setAccessibleName("Texture reference preview");
    referenceRow->addWidget(caption);
    referenceRow->addWidget(swatch);
    auto updateReference = [&] {
        const auto kind = task->currentData().toInt();
        asset = kind == Retexture || kind == Related ? target->currentData().toString() : drawingReference;
        const auto image = kind == Retexture ? imageFor(asset) : source;
        canvas = image.size();
        canOverlay = !canvas.isEmpty() && canvas.width() <= texture::MaxSide && canvas.height() <= texture::MaxSide;
        pixels = mcp::textureReference(image, context.acceptsImages);
        attach->setChecked(!pixels.isEmpty() && ((variant && kind == Draw) ||
            (previous.referencePath == asset && previous.referencePixels == pixels)));
        if (pixels.isEmpty())
            return;
        const bool png = pixels.contains("pngBase64");
        caption->setText(QString("%1 · %2 × %3").arg(png ? "PNG" : "Pixel rows").arg(image.width()).arg(image.height()));
        QPixmap preview(40, 40);
        QPainter painter(&preview);
        painter.fillRect(preview.rect(), ui::checkerBrush(5));
        const auto size = image.size().scaled(preview.size(), Qt::KeepAspectRatio);
        painter.drawImage(QRect(QPoint((40 - size.width()) / 2, (40 - size.height()) / 2), size), image);
        painter.end();
        swatch->setPixmap(preview);
        reference->setToolTip(variant ? "Send only the pixels of this preview." :
            asset + "\nSend the visible frame, including unsaved edits. "
                    "No other frames or layer data are attached.");
    };
    layout->addWidget(reference);
    auto style = new QWidget;
    auto styleRow = new QHBoxLayout(style);
    styleRow->setContentsMargins(0, 0, 0, 0);
    auto includeNotes = new QCheckBox("Include pack style notes");
    includeNotes->setObjectName("agentIncludeStyle");
    includeNotes->setChecked(!context.styleNotes.isEmpty() && previous.styleNotes == context.styleNotes);
    auto viewNotes = new QPushButton("Review notes…");
    viewNotes->setObjectName("agentReviewStyle");
    viewNotes->setAutoDefault(false);
    styleRow->addWidget(includeNotes);
    styleRow->addStretch();
    styleRow->addWidget(viewNotes);
    layout->addWidget(style);
    QObject::connect(viewNotes, &QPushButton::clicked, &dialog, [&] {
        QDialog notes(&dialog);
        notes.setWindowTitle("Pack style notes");
        auto body = new QVBoxLayout(&notes);
        auto text = new QPlainTextEdit;
        text->setReadOnly(true);
        text->setAccessibleName("Notes to include with this request");
        QStringList sections;
        for (auto it = context.styleNotes.begin(); it != context.styleNotes.end(); ++it)
            if (!it.value().toString().isEmpty())
                sections << it.key().left(1).toUpper() + it.key().mid(1) + '\n' + it.value().toString();
        text->setPlainText(sections.join("\n\n"));
        body->addWidget(text);
        auto close = new QDialogButtonBox(QDialogButtonBox::Close);
        QObject::connect(close, &QDialogButtonBox::rejected, &notes, &QDialog::reject);
        body->addWidget(close);
        notes.resize(480, 350);
        notes.exec();
    });
    auto info = ui::hint({});
    info->setObjectName("agentTaskInfo");
    info->setWordWrap(true);
    info->setTextFormat(Qt::PlainText);
    layout->addWidget(info);
    auto description = new QPlainTextEdit(brief);
    description->setObjectName("agentTaskBrief");
    description->setAccessibleName("Task description");
    description->setTabChangesFocus(true);
    description->setMinimumHeight(70);
    layout->addWidget(description, 1);
    auto problem = new QLabel;
    problem->setObjectName("agentTaskProblem");
    problem->setWordWrap(true);
    problem->setTextFormat(Qt::PlainText);
    problem->setProperty("role", "warning");
    layout->addWidget(problem);
    auto buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    auto insert = buttons->addButton("Use in message", QDialogButtonBox::AcceptRole);
    insert->setObjectName("agentTaskInsert");
    ui::setPrimary(insert);
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QString destination;
    auto update = [&] {
        const auto kind = task->currentData().toInt();
        details->setVisible(kind == Draw);
        target->setVisible(kind == Retexture || kind == Related);
        retexture->setVisible(kind == Retexture && (canOverlay || retexture->currentData() == "overlay"));
        selection->setVisible(kind == Recolour);
        reference->setVisible(!pixels.isEmpty() && (kind == Draw || (!variant && kind == Retexture)));
        style->setVisible(!context.styleNotes.isEmpty() && (kind == Draw || kind == Recolour || kind == Retexture));
        const auto text = description->toPlainText().trimmed();
        QString error;
        if (kind == Draw) {
            const auto dir = folder->currentData().toString();
            auto stem = name->text().trimmed();
            extension->setVisible(!stem.endsWith(".png"));
            if (stem.endsWith(".png"))
                stem.chop(4);
            const auto sub = dir.section('/', 3);
            destination = mcp::creationAssetPath(dir.section('/', 1, 1), sub.isEmpty() ? stem : sub + '/' + stem, false);
            if (dir.isEmpty())
                error = "Create a texture folder in this pack first.";
            else if (stem.isEmpty())
                error = "Enter a filename for the new texture.";
            else if (destination.isEmpty() || stem.contains('/'))
                error = "Use a valid lowercase filename with letters, digits, dots, underscores or hyphens.";
            else if (context.occupied(destination))
                error = "This name is already in use. Choose another or retexture the open file.";
            description->setPlaceholderText(variant ? "What should change in this version?" : "Describe the subject, colours and style…");
            info->setText(context.chatOnly ? "Chat preview only. Other tasks become available when the agent connects to Nova tools."
                          : !editing ? "Read-only · Preview the artwork here without changing the pack."
                          : output->currentData() == "review" ? "Preview the reply here. You decide whether to open a draft."
                          : output->currentData() == "save" ? "Create and save one new texture. Existing files stay untouched."
                          : "Open as an unsaved draft so you can inspect the pixels before saving.");
        } else if (kind == Retexture || kind == Related) {
            const auto doc = context.openTextures.value(asset).lock();
            if (!context.openAssets.contains(asset))
                error = "The original tab is closed. Choose an open asset or reopen the tab.";
            else if (kind == Retexture && (!doc || canvas.isEmpty()))
                error = "Finish editing the texture, then reopen this task.";
            else if (kind == Retexture && !canOverlay && retexture->currentData() == "overlay")
                error = "Overlays need a texture up to 256 × 256. Choose another texture or result.";
            if (kind == Retexture && doc) {
                QStringList details{QString("%1 × %2 px").arg(canvas.width()).arg(canvas.height())};
                if (const auto layer = doc->layer(doc->activeLayer()))
                    details << "Layer · " + layer->name;
                if (doc->animated())
                    details << QString("Frame %1").arg(doc->activeFrameIndex() + 1);
                if (doc->hasSelection())
                    details << "Selection active";
                const bool overlay = retexture->currentData() == "overlay";
                info->setText(details.join("   ·   ") + '\n' +
                    (overlay && editing ? "Apply paints over this layer within your selection. Transparent pixels leave it unchanged." :
                     overlay ? "Preview only. Your texture stays unchanged." :
                     editing ? "Keep edits as a draft." : "Suggest changes without editing the texture."));
            } else
                info->setText("Read only · Find dependencies and where this asset is used.");
            description->setPlaceholderText(kind == Related ? "Optional focus, such as missing models…" : "Describe the changes…");
        } else if (kind == Recolour) {
            const auto &checked = choices->checked;
            empty->setVisible(choices->rowCount() == 0);
            empty->setText(choices->loading() ? "Finding pack textures…" : choices->empty() ?
                "This pack has no textures to recolour." : only->isChecked() ?
                "No selected textures match. Clear the search or turn off Selected only." :
                scope->currentData() == "tabs" && search->text().isEmpty() ? "No pack textures are open. Try All textures." :
                scope->currentData() == "folder" && search->text().isEmpty() ? "No textures in this folder. Try All textures." :
                "No matching textures. Try a different folder or name.");
            scope->setEnabled(!only->isChecked());
            select->setVisible(!only->isChecked());
            only->setEnabled(!checked.isEmpty() || only->isChecked());
            count->setText(QString("%1 selected · %2 found").arg(checked.size()).arg(choices->rowCount()));
            const auto reason = choices->selectProblem();
            select->setEnabled(reason.isEmpty());
            select->setToolTip(reason.isEmpty() ? "Add every matching texture to the selection." : reason);
            clear->setEnabled(!checked.isEmpty());
            if (!choices->loading() && !choices->empty() && checked.isEmpty())
                error = "Select the textures to include.";
            else
                error = choices->limit(checked);
            info->setText(!only->isChecked() && scope->currentData() == "folder" ? "Folder · " + directory :
                          editing ? "Review the results together. Each texture stays unsaved with its own undo step."
                                  : "Read-only · Plan changes to the selected textures.");
            description->setPlaceholderText("Describe the colour change, for example, turn copper highlights teal.");
        } else {
            info->setText("Check saved files and open drafts. Report problems without modifying the pack.");
            description->setPlaceholderText("Optional focus, such as missing textures…");
        }
        problem->setText(error);
        problem->setVisible(!error.isEmpty());
        insert->setEnabled(error.isEmpty() && (kind != Recolour || !choices->checked.isEmpty()) &&
                           (!text.isEmpty() || kind == Audit || kind == Related));
    };

    const auto changeKind = [&] {
        const auto kind = task->currentData().toInt();
        if (kind == Recolour)
            choices->load(previous.targets);
        if (kind == Retexture || kind == Related) {
            const QSignalBlocker block(target);
            const auto preferred = previous.kind == kind && !previous.asset.isEmpty() ? previous.asset :
                target->currentIndex() < 0 ? context.asset : target->currentData().toString();
            target->clear();
            for (const auto &path : context.openAssets) {
                if (kind == Retexture && !path.endsWith(".png"))
                    continue;
                target->addItem((path == context.asset ? "Active · " : "") + path, path);
                target->setItemData(target->count() - 1, path, Qt::ToolTipRole);
            }
            if (previous.kind == kind && !previous.asset.isEmpty() && target->findData(previous.asset) < 0)
                target->addItem("Closed · " + previous.asset, previous.asset);
            if (const int index = target->findData(preferred); index >= 0)
                target->setCurrentIndex(index);
        }
        updateReference();
        update();
    };
    QObject::connect(target, &QComboBox::currentIndexChanged, &dialog, [&] {
        updateReference();
        update();
    });
    QObject::connect(task, &QComboBox::currentIndexChanged, &dialog, changeKind);
    QObject::connect(choices, &QAbstractItemModel::dataChanged, &dialog, update);
    QObject::connect(choices, &QAbstractItemModel::modelReset, &dialog, update);
    QObject::connect(choices, &QAbstractItemModel::rowsRemoved, &dialog, [&] {
        if (choices->checked.isEmpty())
            only->setChecked(false);
        update();
    });
    const auto filterChoices = [=] { choices->filter(search->text(), only->isChecked(), scope->currentData().toString()); };
    QObject::connect(search, &QLineEdit::textChanged, choices, filterChoices);
    QObject::connect(scope, &QComboBox::currentIndexChanged, choices, filterChoices);
    QObject::connect(only, &QCheckBox::toggled, choices, [=](bool enabled) {
        const QSignalBlocker block(search);
        if (enabled)
            search->clear();
        filterChoices();
    });
    QObject::connect(select, &QPushButton::clicked, choices, [choices] { choices->selectMatches(false); });
    QObject::connect(clear, &QPushButton::clicked, choices, [=] {
        only->setChecked(false);
        choices->selectMatches(true);
    });
    auto browse = [=] {
        if (!choices->rowCount())
            return;
        list->setFocus();
        list->setCurrentIndex(choices->index(0));
    };
    new QShortcut(Qt::Key_Down, search, browse, Qt::WidgetShortcut);
    for (auto key : {Qt::Key_Return, Qt::Key_Enter})
        new QShortcut(key, search, [=] {
            if (choices->rowCount() != 1)
                return browse();
            const auto item = choices->index(0);
            const bool checked = item.data(Qt::CheckStateRole).toInt() == Qt::Checked;
            choices->setData(item, checked ? Qt::Unchecked : Qt::Checked, Qt::CheckStateRole);
            search->selectAll();
        }, Qt::WidgetShortcut);
    QObject::connect(folder, &QComboBox::currentIndexChanged, &dialog, update);
    QObject::connect(name, &QLineEdit::textChanged, &dialog, update);
    QObject::connect(description, &QPlainTextEdit::textChanged, &dialog, update);
    QObject::connect(output, &QComboBox::currentIndexChanged, &dialog, update);
    QObject::connect(retexture, &QComboBox::currentIndexChanged, &dialog, update);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        update();
        if (insert->isEnabled())
            dialog.accept();
    });
    const int selected = task->findData(previous.kind);
    if (selected >= 0 && task->currentIndex() != selected)
        task->setCurrentIndex(selected);
    else
        changeKind();
    if (task->currentData() == Draw && !variant)
        name->setFocus();
    else if (task->currentData() == Recolour)
        search->setFocus();
    else
        description->setFocus();
    if (dialog.exec() != QDialog::Accepted)
        return {};

    AgentTask result;
    result.kind = AgentTask::Kind(task->currentData().toInt());
    switch (result.kind) {
    case Draw: {
        result.path = destination;
        result.size = QSize(width->value(), height->value());
        result.output = output->currentData().toString();
        auto logical = destination.section('/', 3);
        logical.chop(4);
        result.message = QString("%1 %2 × %3 pixel art for %4:%5. ")
                             .arg(editing ? "Create" : "Plan").arg(width->value()).arg(height->value())
                             .arg(destination.section('/', 1, 1), logical);
        if (output->currentData() == "review") {
            result.message += "Show a preview in chat only. Do not create or save files.";
            result.instructions = drawingInstructions;
        } else {
            const bool save = output->currentData() == "save";
            result.message += save ? "Save only this new texture." : "Leave it open as a draft.";
            result.instructions = QString("Use nova.texture.create_png once with palette and rows or pngBase64, "
                                          "returnPreview=true and save=%1.").arg(save ? "true" : "false");
        }
        if (match->isChecked()) {
            const auto palette = palettes->currentData().toJsonArray();
            result.message += QString(" Use the %1 supplied colours.").arg(palette.size());
            const auto values = QString::fromUtf8(QJsonDocument(palette).toJson(QJsonDocument::Compact));
            result.palette = palette;
            if (result.output == "review") {
                result.instructions = "Do not call tools. Reply with only a JSON object containing rows, "
                                      "one string per pixel row. Nova supplies the palette locally.";
            } else {
                result.instructions.replace("palette and rows or pngBase64", "palette and rows");
            }
            result.instructions += " Index characters 0-9a-zA-Z in order, dot for transparent. Palette " + values;
        }
        break;
    }
    case Retexture:
        result.asset = asset;
        result.size = canvas;
        if (const auto doc = context.openTextures.value(asset).lock()) {
            result.documentId = doc->instanceId();
            result.layer = doc->activeLayer();
            result.frame = doc->activeFrame();
        }
        if (retexture->currentData() == "overlay") {
            result.path = asset;
            result.output = "overlay";
            result.message = QString("Draw a %1 × %2 overlay for %3. Keep untouched areas transparent. "
                                     "Preview in chat only. Do not edit or save files.")
                                 .arg(canvas.width()).arg(canvas.height()).arg(asset);
            result.instructions = drawingInstructions;
            break;
        }
        result.message = editing ? "Retexture " + asset + ". Show a preview and leave the changes unsaved."
                                 : "Plan changes to " + asset + " without editing or saving.";
        if (editing)
            result.instructions = "Use nova.texture.put_pixels with pngBase64 or palette and rows, or nova.edit.batch. "
                                  "Set returnPreview=true.";
        break;
    case Recolour:
        result.targets = choices->checked.values();
        result.targets.sort();
        result.message = editing ? "Recolour only the listed textures and show the results together. Leave all edits unsaved."
                                 : "Plan a recolour for only the listed files without editing or saving.";
        result.message += '\n' + result.targets.join('\n');
        result.instructions = "The supplied targets correspond to the listed paths in order. Use only these assets.";
        if (editing)
            result.instructions += " Use nova.texture.adjust_bulk once with returnPreview=true. Check the contact sheet and report any failed targets.";
        break;
    case Related:
        result.asset = asset;
        result.message = "Explain what uses " + asset + " and what it depends on. Do not edit or save.";
        result.instructions = "Use nova.asset.relationships.";
        break;
    case Audit:
        result.message = "Check saved files and open drafts. Group problems by cause "
                         "and suggest fixes without editing or saving.";
        result.instructions = "Use nova.pack.validate.";
        break;
    }
    if (!reference->isHidden() && attach->isChecked()) {
        result.referencePixels = pixels;
        if (variant) {
            result.previewReference = source;
            result.message += " Make a variant of the attached chat preview.";
        } else {
            result.referencePath = asset;
            result.message += " Use the attached pixels from " + QFileInfo(asset).fileName() + " as a reference.";
        }
    }
    if (!style->isHidden() && includeNotes->isChecked()) {
        result.styleNotes = context.styleNotes;
        result.message.insert(result.message.section('\n', 0, 0).size(), " Follow the attached pack style notes.");
    }
    const auto detail = description->toPlainText().trimmed();
    if (!detail.isEmpty())
        result.message += '\n' + detail;
    return result;
}
} // namespace nova
