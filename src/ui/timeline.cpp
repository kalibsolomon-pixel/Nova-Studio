// SPDX-License-Identifier: GPL-3.0-or-later
#include "timeline.h"
#include "metrics.h"
#include "theme.h"
#include <QtWidgets>
#include <algorithm>
#include <array>
namespace nova {
QString animationDurationText(qint64 ticks) {
    if (ticks < 20)
        return QString::number(ticks * 50) + " ms";
    return QString::number(double(ticks) / 20, 'f', ticks % 20 == 0 ? 0 : ticks % 2 == 0 ? 1 : 2) + " s";
}
namespace {
// Keep the transport and frame groups intact. Compact the least frequent
// commands first and allow scrolling once even the icons no longer fit.
class TransportRow : public QScrollArea {
  public:
    QList<QToolButton *> frameButtons, extraButtons;
    QToolButton *onion = nullptr;
    void fit() {
        auto layout = widget()->layout();
        const auto style = [](const QList<QToolButton *> &buttons, Qt::ToolButtonStyle value) {
            for (auto button : buttons)
                button->setToolButtonStyle(value);
        };
        layout->setSpacing(ui::SpaceS);
        onion->setToolButtonStyle(Qt::ToolButtonTextOnly);
        style(frameButtons, Qt::ToolButtonTextBesideIcon);
        style(extraButtons, Qt::ToolButtonTextBesideIcon);
        if (layout->sizeHint().width() > viewport()->width())
            style(extraButtons, Qt::ToolButtonIconOnly);
        if (layout->sizeHint().width() > viewport()->width())
            style(frameButtons, Qt::ToolButtonIconOnly);
        if (layout->sizeHint().width() > viewport()->width())
            layout->setSpacing(0);
        if (layout->sizeHint().width() > viewport()->width())
            onion->setToolButtonStyle(Qt::ToolButtonIconOnly);
        widget()->setMinimumWidth(layout->sizeHint().width());
    }
    void resizeEvent(QResizeEvent *event) override {
        QScrollArea::resizeEvent(event);
        if (widget())
            fit();
    }
};
class FrameDelegate final : public QStyledItemDelegate {
  public:
    using QStyledItemDelegate::QStyledItemDelegate;
    static QSize cardSize(int thumbnail, const QFont &font) {
        return {std::max(120, thumbnail + 4 * ui::SpaceL),
                thumbnail + 4 * ui::SpaceL + 2 * QFontMetrics(font).lineSpacing() + ui::SpaceS};
    }
    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &) const override {
        return cardSize(option.decorationSize.height(), option.font);
    }
    void paint(QPainter *p, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        const auto &t = ui::current();
        const bool selected = option.state & QStyle::State_Selected;
        const bool hovered = option.state & QStyle::State_MouseOver;
        const auto background = qvariant_cast<QBrush>(index.data(Qt::BackgroundRole));
        const QRect card = option.rect.adjusted(ui::SpaceS, ui::SpaceS, -ui::SpaceS, -ui::SpaceS);
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        p->setPen(QPen(selected ? t.accent : Qt::transparent, selected ? 2 : 1));
        p->setBrush(selected ? QBrush(t.accentMuted) : hovered ? QBrush(t.raised) : background);
        p->drawRoundedRect(QRectF(card).adjusted(1, 1, -1, -1), ui::RadiusM, ui::RadiusM);
        // The outline stays outside the content padding; selection never tints artwork.
        const auto thumbnail = qvariant_cast<QPixmap>(index.data(Qt::DecorationRole));
        const auto size = thumbnail.size().scaled(option.decorationSize, Qt::KeepAspectRatio);
        const QRect image(card.center().x() - size.width() / 2, card.top() + ui::SpaceL, size.width(), size.height());
        p->setRenderHint(QPainter::SmoothPixmapTransform, false);
        p->drawPixmap(image, thumbnail);
        const auto lines = index.data(Qt::DisplayRole).toString().split('\n');
        const int line = QFontMetrics(option.font).lineSpacing();
        const QRect metadata(card.left() + ui::SpaceL, image.bottom() + 1 + ui::SpaceL,
                             card.width() - 2 * ui::SpaceL, line);
        auto caption = option.font;
        caption.setPointSizeF(ui::TypeCaption);
        p->setFont(caption);
        p->setPen(selected ? t.selectionText : t.muted);
        p->drawText(metadata, Qt::AlignCenter, p->fontMetrics().elidedText(lines.value(0), Qt::ElideRight, metadata.width()));
        p->setFont(option.font);
        p->setPen(t.text);
        p->drawText(metadata.translated(0, line + ui::SpaceS), Qt::AlignCenter,
                    QFontMetrics(option.font).elidedText(lines.value(1), Qt::ElideRight, metadata.width()));
        if (option.state & QStyle::State_HasFocus) {
            p->setBrush(Qt::NoBrush);
            p->setPen(QPen(t.accent, 1, Qt::DotLine));
            p->drawRoundedRect(QRectF(card).adjusted(3, 3, -3, -3), ui::RadiusS, ui::RadiusS);
        }
        p->restore();
    }
};
}
int TimelineModel::rowCount(const QModelIndex &parent) const { return parent.isValid() ? 0 : int(entries.size()); }
QUuid TimelineModel::frameAt(int row) const { return row >= 0 && row < int(entries.size()) ? entries[size_t(row)].frame : QUuid{}; }
QVariant TimelineModel::data(const QModelIndex &index, int role) const {
    if (!document || !index.isValid() || index.row() >= rowCount()) return {};
    auto entry = entries[size_t(index.row())];
    auto frame = std::find_if(frames.begin(), frames.end(), [&](const auto &f) { return f.first == entry.frame; });
    if (frame == frames.end()) return {};
    const int ticks = entry.ticks ? entry.ticks : defaultTicks;
    if (role == Qt::DisplayRole) return QString("%1%2 · %3 %4\n%5")
        .arg(cursor == index.row() ? "▶ " : "").arg(index.row() + 1).arg(ticks).arg(ticks == 1 ? "tick" : "ticks")
        .arg(frame->second);
    if (role == Qt::ToolTipRole) return QString("Entry %1 → %2\n%3 ticks = %4 ms%5\nDrag to reorder playback references")
        .arg(index.row() + 1).arg(frame->second).arg(ticks).arg(qint64(ticks) * 50).arg(entry.ticks ? "" : " (default)");
    if (role == Qt::UserRole) return entry.frame;
    if (role == Qt::BackgroundRole && entry.frame == document->activeFrame()) return QBrush(ui::current().accentMuted);
    if (role == Qt::DecorationRole) {
        QElapsedTimer timer;
        timer.start();
        auto image = document->frameComposite(entry.frame);
        if (image.isNull()) return {};
        const auto &theme = ui::current();
        const QString key = QString::number(image.cacheKey()) + ':' + QString::number(thumbnailSize) +
                            ':' + QString::number(theme.checkerDark.rgb()) + ':' + QString::number(theme.checkerLight.rgb());
        if (auto cached = thumbnails.object(key)) return *cached;
        QPixmap pixmap(thumbnailSize, thumbnailSize);
        pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);
        const auto size = image.size().scaled(thumbnailSize, thumbnailSize, Qt::KeepAspectRatio).expandedTo({1, 1});
        const QRect target((thumbnailSize - size.width()) / 2, (thumbnailSize - size.height()) / 2, size.width(), size.height());
        // Keep the checker inside the frame so a rectangular texture has a clear edge.
        painter.setBrushOrigin(target.topLeft());
        painter.fillRect(target, ui::checkerBrush(6));
        painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
        painter.drawImage(target, image);
        painter.end();
        thumbnails.insert(key, new QPixmap(pixmap), thumbnailSize * thumbnailSize * 4);
        if (metrics)
            metrics->record("animation_thumbnail_miss", timer);
        return pixmap;
    }
    return {};
}
bool TimelineModel::sync(const std::shared_ptr<Document> &doc) {
    auto state = doc ? doc->animationState() : AnimationState{};
    std::vector<std::pair<QUuid, QString>> nextFrames;
    for (const auto &frame : state.frames) nextFrames.push_back({frame.id, frame.name});
    const bool documentChanged = doc != document;
    bool structure = documentChanged || entries.size() != state.entries.size() || nextFrames != frames;
    if (!structure) for (size_t i = 0; i < entries.size(); ++i)
        if (entries[i].frame != state.entries[i].frame) { structure = true; break; }
    if (structure) beginResetModel();
    document = doc; entries = std::move(state.entries); frames = std::move(nextFrames); defaultTicks = state.defaultTicks;
    // Pixel identity and thumbnail size already key the bounded cache.
    // Playback order changes can reuse thumbnails for unchanged pixels.
    if (documentChanged) thumbnails.clear();
    if (structure) endResetModel();
    else if (!entries.empty()) emit dataChanged(index(0), index(rowCount() - 1));
    return structure;
}
Qt::ItemFlags TimelineModel::flags(const QModelIndex &index) const {
    return index.isValid() ? QAbstractListModel::flags(index) | Qt::ItemIsDragEnabled | Qt::ItemIsDropEnabled : Qt::ItemIsDropEnabled;
}
QStringList TimelineModel::mimeTypes() const { return {"application/x-nova-playback-entry"}; }
QMimeData *TimelineModel::mimeData(const QModelIndexList &indices) const {
    auto data = new QMimeData;
    if (document && indices.size() == 1) data->setData(mimeTypes()[0],
        document->id().toByteArray() + '|' + QByteArray::number(document->changeSerial()) + '|' + QByteArray::number(indices[0].row()));
    return data;
}
bool TimelineModel::dropMimeData(const QMimeData *data, Qt::DropAction action, int row, int, const QModelIndex &parent) {
    if (action == Qt::IgnoreAction) return true;
    if (!document || action != Qt::MoveAction) return false;
    auto parts = data->data(mimeTypes()[0]).split('|');
    if (parts.size() != 3 || parts[0] != document->id().toByteArray() || parts[1].toULongLong() != document->changeSerial()) return false;
    const int from = parts[2].toInt();
    int to = row >= 0 ? row : parent.isValid() ? parent.row() : rowCount();
    if (to > from) --to;
    if (from < 0 || from >= rowCount() || to < 0 || to >= rowCount()) return false;
    emit moveRequested(from, to); return true;
}
void TimelineModel::setThumbnailSize(int size) {
    thumbnailSize = std::clamp(size, 32, 112); thumbnails.clear();
    if (rowCount()) emit dataChanged(index(0), index(rowCount() - 1));
}
void TimelineModel::setCursor(int value) {
    const int old = cursor; cursor = value;
    if (old >= 0 && old < rowCount()) emit dataChanged(index(old), index(old));
    if (cursor >= 0 && cursor < rowCount()) emit dataChanged(index(cursor), index(cursor));
}
TimelinePanel::TimelinePanel(DocumentSession *s, QWidget *parent) : QWidget(parent), session(s), playback(this) {
    setObjectName("animationTimeline");
    setAttribute(Qt::WA_StyledBackground); // one panel fill behind every row, like the other docks
    setMinimumWidth(240);
    auto layout = new QVBoxLayout(this);
    layout->setContentsMargins(ui::SpaceXL, ui::SpaceS, ui::SpaceXL, ui::SpaceS); layout->setSpacing(ui::SpaceS);
    auto scrollRow = [](QHBoxLayout *row, QScrollArea *scroll) {
        auto content = new QWidget; content->setLayout(row); row->setContentsMargins(0, 0, 0, 0);
        scroll->setFrameShape(QFrame::NoFrame); scroll->setWidget(content);
        scroll->setWidgetResizable(true); scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded); scroll->setMinimumWidth(0);
        content->adjustSize();
        row->setSizeConstraint(QLayout::SetMinimumSize);
        scroll->setFixedHeight(content->sizeHint().height() + ui::ScrollBarWidth);
    };
    auto controls = new QHBoxLayout;
    // Transport controls are icon buttons; frame commands pair an icon with their label.
    auto button = [&](const QString &text, const QString &name, std::function<void()> callback,
                      const QString &icon = {}, bool iconOnly = false) {
        auto b = new QToolButton; b->setText(text); b->setObjectName(name); b->setToolTip(text);
        b->setAccessibleName(text);
        if (!icon.isEmpty()) {
            b->setProperty("novaIcon", icon);
            b->setIcon(ui::lineIcon(icon));
            b->setIconSize({ui::IconSize, ui::IconSize});
            b->setToolButtonStyle(iconOnly ? Qt::ToolButtonIconOnly : Qt::ToolButtonTextBesideIcon);
        }
        controls->addWidget(b); connect(b, &QToolButton::clicked, this, callback); return b;
    };
    button("First frame", "animationFirst", [this] { navigate(0, true); }, "first", true);
    button("Previous frame", "animationPrevious", [this] { navigate(-1); }, "previous", true);
    auto play = button("Play", "animationPlay", [this] {
        if (playback.playing()) playback.pause(); else { emit beforeContextChange(); playback.play(); }
    }, "play", true);
    button("Stop", "animationStop", [this] { playback.stop(); }, "stop", true);
    button("Next frame", "animationNext", [this] { navigate(1); }, "next", true);
    button("Last frame", "animationLast", [this] { navigate(-1, true); }, "last", true);
    controls->addSpacing(ui::SpaceS); // a hairline separates transport, playback and frame groups
    { auto rule = new QFrame; rule->setProperty("role", "vrule"); rule->setFixedSize(1, ui::IconSize); controls->addWidget(rule); }
    controls->addSpacing(ui::SpaceS);
    auto loop = new QCheckBox("Loop"); loop->setChecked(true); controls->addWidget(loop);
    loop->setObjectName("animationLoop");
    controls->addSpacing(ui::SpaceS);
    connect(loop, &QCheckBox::toggled, &playback, &PlaybackController::setLoop);
    auto speed = new QComboBox; speed->addItems({"0.25×", "0.5×", "1×", "2×", "4×"}); speed->setCurrentIndex(2);
    speed->setObjectName("animationSpeed");
    speed->setToolTip("Preview speed only; exported ticks are unchanged"); controls->addWidget(speed);
    connect(speed, &QComboBox::currentIndexChanged, this, [this](int i) { playback.setSpeed(std::array{.25, .5, 1., 2., 4.}[size_t(i)]); });
    controls->addSpacing(ui::SpaceS); // a hairline separates transport, playback and frame groups
    { auto rule = new QFrame; rule->setProperty("role", "vrule"); rule->setFixedSize(1, ui::IconSize); controls->addWidget(rule); }
    controls->addSpacing(ui::SpaceS);
    auto transport = new TransportRow;
    transport->frameButtons = {
        button("Frame", "addFrame", [this] { frameCommand(FrameCommand::Add); }, "add"),
        button("Duplicate", "duplicateFrame", [this] { frameCommand(FrameCommand::Duplicate); }, "duplicate"),
        button("Delete", "deleteFrame", [this] { frameCommand(FrameCommand::Delete); }, "delete")};
    const QStringList descriptions{"Add blank frame", "Duplicate source frame", "Delete source frame and its entries"};
    for (int i = 0; i < descriptions.size(); ++i) {
        transport->frameButtons[i]->setToolTip(descriptions[i]);
        transport->frameButtons[i]->setAccessibleName(descriptions[i]);
    }
    controls->addStretch();
    auto properties = button("Properties…", "animationProperties", [this] { emit propertiesRequested(); }, "settings");
    auto top = new QHBoxLayout;
    top->addWidget(transport, 1);
    sequenceTime = ui::hint({});
    sequenceTime->setObjectName("sequenceDuration");
    sequenceTime->setWordWrap(false);
    top->addWidget(sequenceTime);
    layout->addLayout(top);
    model = new TimelineModel(this);
    view = new QListView; view->setObjectName("frameTimeline"); view->setModel(model);
    view->setItemDelegate(new FrameDelegate(view));
    view->setViewMode(QListView::IconMode); view->setFlow(QListView::LeftToRight); view->setWrapping(false);
    view->setResizeMode(QListView::Adjust); view->setUniformItemSizes(true);
    view->setGridSize(FrameDelegate::cardSize(72, view->font()));
    view->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff); // one row of frames scrolls sideways
    view->setIconSize({72, 72}); view->setMinimumHeight(view->gridSize().height() + ui::ScrollBarWidth);
    view->setSelectionMode(QAbstractItemView::ExtendedSelection);
    view->setDragDropMode(QAbstractItemView::InternalMove); view->setDefaultDropAction(Qt::MoveAction);
    view->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel); view->setContextMenuPolicy(Qt::CustomContextMenu);
    layout->addWidget(view, 1);
    connect(view, &QListView::clicked, this, &TimelinePanel::selected);
    connect(view->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] {
        if (!syncing) updateTiming();
    });
    connect(view->selectionModel(), &QItemSelectionModel::currentChanged, this, [this](const QModelIndex &index) { if (!syncing) selected(index); });
    connect(view, &QListView::customContextMenuRequested, this, &TimelinePanel::contextMenu);
    connect(model, &TimelineModel::moveRequested, this, &TimelinePanel::moveEntry);
    auto timingRow = new QHBoxLayout;
    sources = new QComboBox; sources->setObjectName("sourceFrameSelector"); sources->setMinimumContentsLength(8);
    sources->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    // Field labels are muted so the values lead; each names exactly what it sets.
    auto fieldLabel = [](const QString &text) { auto l = new QLabel(text); l->setProperty("role", "hint"); return l; };
    // Groups in the settings rows are split by the same hairline as the transport row.
    const auto divider = [](QHBoxLayout *row) {
        row->addSpacing(ui::SpaceL);
        auto rule = new QFrame; rule->setProperty("role", "vrule"); rule->setFixedSize(1, ui::IconSize); row->addWidget(rule);
        row->addSpacing(ui::SpaceL);
    };
    timingRow->setSpacing(ui::SpaceS);
    sources->setAccessibleName("Source frame");
    timingRow->addWidget(fieldLabel("Source")); timingRow->addWidget(sources);
    divider(timingRow);
    duration = new QSpinBox; duration->setObjectName("entryDuration"); duration->setRange(0, INT_MAX);
    duration->setSpecialValueText("Default"); duration->setSuffix(" ticks"); duration->setKeyboardTracking(false);
    timingRow->addWidget(fieldLabel("Entry")); timingRow->addWidget(duration);
    timingRow->addSpacing(ui::SpaceXL);
    defaultTime = new QSpinBox; defaultTime->setObjectName("defaultDuration"); defaultTime->setRange(1, INT_MAX);
    defaultTime->setSuffix(" ticks"); defaultTime->setKeyboardTracking(false);
    // The unit reads as a word, singular for one tick.
    for (auto spin : {duration, defaultTime}) {
        const auto unit = [spin](int v) {
            spin->setSuffix(v == 1 ? " tick" : " ticks");
            // Leave room for the arrows and suffix without reserving ten digits
            // in every document. Grow the field for longer frame times.
            const int digits = std::max(3, int(QString::number(v).size()));
            const int unused = int(QString::number(spin->maximum()).size()) - digits;
            spin->setFixedWidth(spin->sizeHint().width() - spin->fontMetrics().horizontalAdvance(QString(unused, '0')));
        };
        connect(spin, &QSpinBox::valueChanged, spin, unit);
        unit(spin->value());
    }
    timingRow->addWidget(fieldLabel("Default")); timingRow->addWidget(defaultTime);
    timing = new QLabel("1 tick = 50 ms"); timing->setProperty("role", "hint");
    timing->setObjectName("selectionDuration");
    duration->setAccessibleName("Selected entry duration");
    defaultTime->setAccessibleName("Default entry duration");
    timingRow->insertWidget(timingRow->indexOf(duration) + 1, timing);
    divider(timingRow);
    interpolate = new QCheckBox("Interpolate"); interpolate->setObjectName("animationInterpolate"); timingRow->addWidget(interpolate);
    timingRow->addStretch();
    auto zoom = new QSlider(Qt::Horizontal); zoom->setRange(32, 112); zoom->setValue(72); zoom->setMaximumWidth(100);
    zoom->setObjectName("timelineZoom");
    zoom->setToolTip("Timeline thumbnail size");
    auto zoomIcon = new QLabel; zoomIcon->setPixmap(ui::lineIcon("zoom-in").pixmap(ui::IconSize, ui::IconSize));
    zoomIcon->setToolTip(zoom->toolTip()); timingRow->addWidget(zoomIcon);
    timingRow->addWidget(zoom);
    auto timingScroll = new QScrollArea;
    scrollRow(timingRow, timingScroll);
    layout->addWidget(timingScroll);
    connect(zoom, &QSlider::valueChanged, this, [this](int size) {
        model->setThumbnailSize(size); view->setIconSize({size, size});
        view->setGridSize(FrameDelegate::cardSize(size, view->font()));
        view->setMinimumHeight(view->gridSize().height() + ui::ScrollBarWidth);
    });
    auto onionSettings = new QToolButton;
    transport->onion = onionSettings;
    onionSettings->setAccessibleName("Onion skin");
    onionSettings->setProperty("novaIcon", "layers");
    onionSettings->setIcon(ui::lineIcon("layers"));
    onionSettings->setIconSize({ui::IconSize, ui::IconSize});
    onionSettings->setToolButtonStyle(Qt::ToolButtonTextOnly);
    onionSettings->setText("Onion skin"); onionSettings->setObjectName("onionSettings");
    onionSettings->setToolTip("Onion skin: show adjacent frames while drawing");
    auto onionBody = new QWidget;
    auto onionForm = new QFormLayout(onionBody);
    onionForm->setContentsMargins(ui::PanelPadding, ui::PanelPadding, ui::PanelPadding, ui::PanelPadding);
    onionForm->setHorizontalSpacing(ui::SpaceXL); onionForm->setVerticalSpacing(ui::SpaceL);
    auto onion = new QCheckBox("Show adjacent frames"); onion->setObjectName("onionEnabled"); onionForm->addRow(onion);
    auto previous = new QSpinBox; previous->setRange(0, 8); previous->setValue(1); previous->setObjectName("onionPrevious"); onionForm->addRow("Previous frames", ui::sliderField(previous, "Onion skin previous frames"));
    auto next = new QSpinBox; next->setRange(0, 8); next->setValue(1); next->setObjectName("onionNext"); onionForm->addRow("Next frames", ui::sliderField(next, "Onion skin next frames"));
    auto opacity = new QSpinBox; opacity->setRange(1, 100); opacity->setValue(25); opacity->setSuffix("%"); opacity->setObjectName("onionOpacity");
    auto opacityField = ui::sliderField(opacity, "Onion skin opacity");
    onionForm->addRow("Opacity", opacityField);
    auto tint = new QCheckBox("Tint adjacent frames"); tint->setChecked(true); onionForm->addRow(tint);
    const auto syncOnionControls = [=](bool enabled) {
        for (QWidget *control : std::initializer_list<QWidget *>{previous->parentWidget(), next->parentWidget(), opacityField, tint}) {
            control->setEnabled(enabled);
            if (auto label = onionForm->labelForField(control))
                label->setEnabled(enabled);
        }
    };
    connect(onion, &QCheckBox::toggled, this, syncOnionControls);
    syncOnionControls(onion->isChecked());
    ui::settingsMenu(onionSettings, onionBody);
    previous->setToolTip("Onion skin: earlier frames shown"); next->setToolTip("Onion skin: later frames shown");
    opacity->setToolTip("Onion skin opacity");
    tint->setObjectName("onionTint");
    auto updateOnion = [=, this] { emit onionChanged(onion->isChecked(), previous->value(), next->value(), opacity->value(), tint->isChecked()); };
    connect(onion, &QCheckBox::toggled, this, updateOnion); connect(previous, &QSpinBox::valueChanged, this, updateOnion);
    connect(next, &QSpinBox::valueChanged, this, updateOnion); connect(opacity, &QSpinBox::valueChanged, this, updateOnion); connect(tint, &QCheckBox::toggled, this, updateOnion);
    controls->insertWidget(controls->count() - 2, onionSettings);
    auto frameRule = new QFrame; frameRule->setProperty("role", "vrule");
    frameRule->setFixedSize(1, ui::IconSize);
    controls->insertSpacing(controls->indexOf(onionSettings), ui::SpaceS);
    controls->insertWidget(controls->indexOf(onionSettings), frameRule);
    controls->insertSpacing(controls->indexOf(onionSettings), ui::SpaceS);
    auto scope = new QToolButton; scope->setText("Process frames…"); scope->setObjectName("processAnimationFrames");
    // An icon beside the text, like the other frame commands on this row.
    scope->setProperty("novaIcon", "effects"); scope->setIcon(ui::lineIcon("effects"));
    scope->setIconSize({ui::IconSize, ui::IconSize}); scope->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    controls->insertWidget(controls->count() - 1, scope);
    scope->setToolTip(scope->text());
    scope->setAccessibleName(scope->text());
    transport->extraButtons = {scope, properties};
    scrollRow(controls, transport);
    connect(scope, &QToolButton::clicked, this, [this] { emit scopeOperationRequested(); });
    connect(onion, &QCheckBox::toggled, this, [onionSettings, transport](bool on) {
        onionSettings->setText(on ? "Onion skin: on" : "Onion skin");
        onionSettings->setAccessibleName(onionSettings->text());
        onionSettings->setToolTip(on ? "Onion skin is on. Configure adjacent frames." : "Onion skin: show adjacent frames while drawing");
        transport->fit();
    });
    connect(defaultTime, &QSpinBox::valueChanged, this, [this](int ticks) { if (!syncing && document) { auto state = document->animationState(); state.defaultTicks = ticks; apply(state, "Default Frame Timing"); } });
    connect(interpolate, &QCheckBox::toggled, this, [this](bool on) { if (!syncing && document) { auto state = document->animationState(); state.interpolate = on; apply(state, "Animation Interpolation"); } });
    connect(duration, &QSpinBox::valueChanged, this, [this](int ticks) {
        if (syncing || !document || ticks < 0) return;
        auto state = document->animationState();
        for (const auto &index : view->selectionModel()->selectedIndexes()) state.entries[size_t(index.row())].ticks = ticks;
        apply(state, "Playback Entry Timing");
    });
    connect(sources, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (syncing || !document || index < 0) return;
        emit beforeContextChange(); playback.stop(); QString error;
        if (!session->frameSelect(document, sources->itemData(index).toUuid(), &error)) emit failure(error);
    });
    connect(&playback, &PlaybackController::displayed, this, [this](const QImage &, int entry) { model->setCursor(entry); view->scrollTo(model->index(entry)); });
    connect(&playback, &PlaybackController::stopped, this, [this] { model->setCursor(-1); });
    connect(&playback, &PlaybackController::statusChanged, this, [this, play] { play->setText(playback.playing() ? "Pause" : "Play");
        play->setToolTip(play->text());
        play->setProperty("novaIcon", playback.playing() ? "pause" : "play");
        play->setIcon(ui::lineIcon(play->property("novaIcon").toString())); });
}
void TimelinePanel::setDocument(std::shared_ptr<Document> doc) {
    if (document == doc && (!doc || syncedSerial == doc->changeSerial())) return;
    syncing = true;
    document = std::move(doc); playback.setDocument(document);
    const auto selectedRows = view->selectionModel()->selectedIndexes();
    const int current = view->currentIndex().row();
    const bool structure = model->sync(document); sources->clear();
    if (document) {
        const auto state = document->animationState();
        for (const auto &frame : state.frames) sources->addItem(frame.name, frame.id);
        sources->setCurrentIndex(sources->findData(document->activeFrame()));
        defaultTime->setValue(state.defaultTicks); interpolate->setChecked(state.interpolate);
        int selectedRow = current >= 0 && current < model->rowCount() && model->frameAt(current) == document->activeFrame() ? current : -1;
        if (selectedRow < 0) for (int i = 0; i < model->rowCount(); ++i) if (model->frameAt(i) == document->activeFrame()) { selectedRow = i; break; }
        // A Ctrl-click changes the current index before Qt toggles its selection.
        // Re-selecting that same index during frameSelect would toggle it straight back off.
        if (selectedRow >= 0 && view->currentIndex().row() != selectedRow) {
            view->setCurrentIndex(model->index(selectedRow));
            if (!structure) for (const auto &index : selectedRows) if (index.row() < model->rowCount()) view->selectionModel()->select(model->index(index.row()), QItemSelectionModel::Select);
        }
        qint64 total = 0;
        for (const auto &entry : state.entries)
            total += entry.ticks ? entry.ticks : state.defaultTicks;
        sequenceTime->setText("Total " + animationDurationText(total));
        sequenceTime->setToolTip(QString("%1 playback entries · %2 ticks at 20 ticks per second\n"
                                         "Preview speed does not change the exported duration.")
                                     .arg(state.entries.size()).arg(total));
        syncedSerial = document->changeSerial();
    } else
        sequenceTime->clear();
    updateTiming();
    setEnabled(document && document->animated()); syncing = false;
}
void TimelinePanel::updateTiming() {
    QScopedValueRollback guard(syncing, true);
    const auto rows = view->selectionModel()->selectedIndexes();
    duration->setEnabled(!rows.empty());
    if (rows.empty()) {
        timing->clear();
        duration->clear();
        return;
    }
    const int first = model->entryTicks(rows.front().row());
    bool mixed = false;
    qint64 total = 0;
    for (const auto &row : rows) {
        const int ticks = model->entryTicks(row.row());
        mixed |= ticks != first;
        total += ticks ? ticks : defaultTime->value();
    }
    // A distinct sentinel lets the user apply the default (zero) to a mixed selection.
    duration->setMinimum(mixed ? -1 : 0);
    duration->setSpecialValueText(mixed ? "Mixed" : "Default");
    duration->setValue(mixed ? -1 : first);
    duration->setToolTip("Set the duration of every selected playback entry. Enter 0 to use the default.");
    timing->setText(rows.size() == 1 ? animationDurationText(total)
                                    : QString("%1 selected · %2").arg(rows.size()).arg(animationDurationText(total)));
    timing->setToolTip(QString("%1 ticks at 20 ticks per second").arg(total));
}
void TimelinePanel::apply(AnimationState state, const QString &label) {
    emit beforeContextChange(); playback.stop(); QString error;
    if (!session->animationEdit(document, state, label, &error)) emit failure(error);
}
void TimelinePanel::frameCommand(FrameCommand command) {
    if (!document) return;
    emit beforeContextChange(); playback.stop(); QString error;
    if (!session->frameEdit(document, command, {}, -1, {}, &error)) emit failure(error);
}
void TimelinePanel::selected(const QModelIndex &index) {
    if (syncing || !document || !index.isValid()) return;
    const int row = index.row();
    emit beforeContextChange(); playback.stop(); QString error;
    if (!session->frameSelect(document, model->frameAt(row), &error)) emit failure(error);
    updateTiming();
}
void TimelinePanel::navigate(int delta, bool absolute) {
    if (!document || !model->rowCount()) return;
    int index = absolute ? (delta < 0 ? model->rowCount() - 1 : 0) : std::clamp(view->currentIndex().row() + delta, 0, model->rowCount() - 1);
    view->setCurrentIndex(model->index(index)); selected(model->index(index)); view->scrollTo(model->index(index));
}
void TimelinePanel::moveEntry(int from, int to) {
    if (!document) return;
    auto state = document->animationState();
    if (from < 0 || to < 0 || from >= int(state.entries.size()) || to >= int(state.entries.size()) || from == to) return;
    auto entry = state.entries[size_t(from)]; state.entries.erase(state.entries.begin() + from);
    state.entries.insert(state.entries.begin() + to, entry); apply(state, "Reorder Playback Entries");
    view->setCurrentIndex(model->index(to));
}
void TimelinePanel::duplicateEntry() {
    if (!document || !view->currentIndex().isValid()) return;
    auto state = document->animationState(); const int index = view->currentIndex().row();
    state.entries.insert(state.entries.begin() + index + 1, state.entries[size_t(index)]); apply(state, "Repeat Playback Entry");
}
void TimelinePanel::removeEntries() {
    if (!document) return;
    auto state = document->animationState(); auto indices = view->selectionModel()->selectedIndexes();
    std::sort(indices.begin(), indices.end(), [](const auto &a, const auto &b) { return a.row() > b.row(); });
    for (const auto &index : indices) state.entries.erase(state.entries.begin() + index.row());
    apply(state, "Remove Playback Entries");
}
std::vector<QUuid> TimelinePanel::selectedFrames() const {
    std::vector<QUuid> result;
    for (const auto &index : view->selectionModel()->selectedIndexes()) {
        auto id = model->frameAt(index.row());
        if (std::find(result.begin(), result.end(), id) == result.end()) result.push_back(id);
    }
    return result;
}
void TimelinePanel::contextMenu(QPoint point) {
    if (!document) return;
    QMenu menu;
    menu.addAction("Add blank source", this, [this] { frameCommand(FrameCommand::Add); });
    menu.addAction("Duplicate source", this, [this] { frameCommand(FrameCommand::Duplicate); });
    menu.addAction("Delete source and its references", this, [this] { frameCommand(FrameCommand::Delete); });
    menu.addAction("Rename source…", this, [this] {
        bool ok; auto text = QInputDialog::getText(this, "Frame label", "Name", QLineEdit::Normal, sources->currentText(), &ok);
        if (ok) { QString error; if (!session->frameEdit(document, FrameCommand::Rename, {}, -1, text, &error)) emit failure(error); }
    });
    for (int delta : {-1, 1}) menu.addAction(delta < 0 ? "Move source left" : "Move source right", this, [this, delta] {
        QString error; const int position = sources->currentIndex() + delta;
        if (!session->frameEdit(document, FrameCommand::Move, {}, position, {}, &error)) emit failure(error);
    });
    menu.addAction("Copy source frame", this, [this] {
        for (const auto &frame : document->animationState().frames) if (frame.id == document->activeFrame()) clipboard = frame;
    });
    auto paste = menu.addAction("Paste independent source frame", this, [this] {
        auto state = document->animationState(); auto frame = *clipboard; frame.id = QUuid::createUuid();
        const auto active = frame.activeLayer;
        for (auto &layer : frame.layers) { auto previous = layer.id; layer.id = QUuid::createUuid(); if (previous == active) frame.activeLayer = layer.id; }
        state.active = frame.id; state.entries.push_back({frame.id, 0}); state.frames.push_back(frame);
        apply(state, "Paste Source Frame");
    }); paste->setEnabled(clipboard.has_value());
    menu.addSeparator(); menu.addAction("Repeat entry", this, &TimelinePanel::duplicateEntry);
    menu.addAction("Remove selected entries", this, &TimelinePanel::removeEntries);
    menu.addAction("Move entry left", this, [this] { int row = view->currentIndex().row(); moveEntry(row, row - 1); });
    menu.addAction("Move entry right", this, [this] { int row = view->currentIndex().row(); moveEntry(row, row + 1); });
    menu.addAction("Append reverse sequence (ping-pong)", this, [this] {
        auto state = document->animationState(); const auto count = state.entries.size();
        if (count > 2) for (qsizetype i = qsizetype(count) - 2; i > 0; --i) state.entries.push_back(state.entries[size_t(i)]);
        apply(state, "Build Explicit Ping-Pong Sequence");
    });
    menu.exec(view->viewport()->mapToGlobal(point));
}
void TimelinePanel::hideEvent(QHideEvent *event) { playback.stop(); QWidget::hideEvent(event); }
QJsonObject TimelinePanel::viewSettings() const {
    QJsonObject result;
    for (auto name : {"onionEnabled", "onionTint", "animationLoop"}) result[name] = findChild<QCheckBox *>(name)->isChecked();
    for (auto name : {"onionPrevious", "onionNext", "onionOpacity"}) result[name] = findChild<QSpinBox *>(name)->value();
    result["timelineZoom"] = findChild<QSlider *>("timelineZoom")->value();
    result["animationSpeed"] = findChild<QComboBox *>("animationSpeed")->currentIndex();
    return result;
}
void TimelinePanel::setViewSettings(const QJsonObject &settings) {
    for (auto name : {"onionEnabled", "onionTint", "animationLoop"}) if (settings[name].isBool()) findChild<QCheckBox *>(name)->setChecked(settings[name].toBool());
    for (auto name : {"onionPrevious", "onionNext", "onionOpacity"}) if (settings[name].isDouble()) findChild<QSpinBox *>(name)->setValue(settings[name].toInt());
    if (settings["timelineZoom"].isDouble()) findChild<QSlider *>("timelineZoom")->setValue(settings["timelineZoom"].toInt());
    if (settings["animationSpeed"].isDouble()) findChild<QComboBox *>("animationSpeed")->setCurrentIndex(qBound(0, settings["animationSpeed"].toInt(), 4));
}
} // namespace nova
