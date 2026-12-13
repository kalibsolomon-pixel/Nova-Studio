// SPDX-License-Identifier: GPL-3.0-or-later
#include "layers.h"
#include "theme.h"
#include <QtWidgets>
namespace nova {
namespace {
constexpr int PreviewSize = 22;
enum LayerRole { PixelKey = Qt::UserRole + 1, Opacity };

QIcon layerPreview(const QImage &pixels, qreal scale) {
    const auto &t = ui::current();
    const int side = qRound(PreviewSize * scale);
    QPixmap pixmap(side, side);
    pixmap.setDevicePixelRatio(scale);
    pixmap.fill(t.borderStrong);
    QPainter painter(&pixmap);
    const QRect inner(1, 1, PreviewSize - 2, PreviewSize - 2);
    painter.setBrushOrigin(inner.topLeft());
    painter.fillRect(inner, ui::checkerBrush(4));
    auto size = pixels.size().scaled(inner.size(), Qt::KeepAspectRatio).expandedTo({1, 1});
    QRect target(QPoint(), size);
    target.moveCenter(inner.center());
    painter.drawImage(target, pixels);
    painter.end();
    // Keep the actual pixel colours when the row is selected.
    QIcon icon(pixmap);
    icon.addPixmap(pixmap, QIcon::Selected);
    return icon;
}

class LayerDelegate : public QStyledItemDelegate {
  public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void initStyleOption(QStyleOptionViewItem *opt, const QModelIndex &index) const override {
        QStyledItemDelegate::initStyleOption(opt, index);
        const int opacity = index.data(Opacity).toInt();
        if (opacity < 255)
            opt->text += QString("  ·  %1%").arg(qRound(opacity * 100.0 / 255));
        if (opt->checkState == Qt::Unchecked)
            opt->palette.setColor(QPalette::Text, ui::current().muted);
    }
};

// Keep the drag inside the layer stack. Qt handles selection and the system
// drag threshold. Only releasing over a valid gap commits a document edit.
class LayerList : public QListWidget {
    QPersistentModelIndex source;
    QPoint pointer;
    QTimer scroll;

    int gapAt(QPoint pos) const {
        if (!viewport()->rect().contains(pos))
            return -1;
        auto index = indexAt(pos);
        if (!index.isValid())
            return count();
        return index.row() + (pos.y() > visualRect(index).center().y());
    }
    void cancel() {
        if (!scroll.isActive())
            return;
        source = QModelIndex();
        scroll.stop();
        viewport()->unsetCursor();
        viewport()->update();
    }

  public:
    std::function<void(int)> moveRequested;
    LayerList() {
        setDragEnabled(true);
        scroll.setInterval(120);
        connect(&scroll, &QTimer::timeout, this, [this] {
            if (!source.isValid()) {
                cancel();
                return;
            }
            if (viewport()->rect().contains(pointer)) {
                auto bar = verticalScrollBar();
                if (pointer.y() < ui::SpaceXL)
                    bar->setValue(bar->value() - 1);
                else if (pointer.y() >= viewport()->height() - ui::SpaceXL)
                    bar->setValue(bar->value() + 1);
            }
        });
        // QListWidget also resets its model during base class destruction,
        // after our members have gone away. Limit the callback to their lifetime.
        connect(model(), &QAbstractItemModel::modelAboutToBeReset, &scroll, [this] { cancel(); });
    }

  protected:
    void startDrag(Qt::DropActions) override {
        if (selectedItems().size() == 1 && currentItem() && currentItem()->isSelected() && count() > 1) {
            source = currentIndex();
            viewport()->setCursor(Qt::ClosedHandCursor);
            scroll.start();
        }
    }
    void mouseMoveEvent(QMouseEvent *event) override {
        if (!source.isValid())
            QListWidget::mouseMoveEvent(event);
        if (source.isValid()) {
            pointer = event->pos();
            viewport()->update();
        }
    }
    void mouseReleaseEvent(QMouseEvent *event) override {
        if (!source.isValid()) {
            QListWidget::mouseReleaseEvent(event);
            return;
        }
        const int row = source.row(), gap = gapAt(event->pos());
        cancel();
        if (event->button() == Qt::LeftButton && currentRow() == row && gap >= 0 && gap != row && gap != row + 1)
            moveRequested(gap > row ? gap - 1 : gap);
    }
    void keyPressEvent(QKeyEvent *event) override {
        if (source.isValid() && event->key() == Qt::Key_Escape)
            cancel();
        else
            QListWidget::keyPressEvent(event);
    }
    void focusOutEvent(QFocusEvent *event) override {
        cancel();
        QListWidget::focusOutEvent(event);
    }
    void paintEvent(QPaintEvent *event) override {
        QListWidget::paintEvent(event);
        if (!source.isValid())
            return;
        const int gap = gapAt(pointer);
        if (gap < 0 || gap == source.row() || gap == source.row() + 1)
            return;
        const int y = gap == count() ? visualItemRect(item(gap - 1)).bottom() : visualItemRect(item(gap)).top();
        QPainter painter(viewport());
        painter.fillRect(0, std::max(0, y - 1), viewport()->width(), 2, ui::current().accent);
    }
};
} // namespace

LayersPanel::LayersPanel(DocumentSession *s, QWidget *parent) : QWidget(parent), session(s) {
    auto layout = new QVBoxLayout(this);
    layout->setContentsMargins(ui::SpaceL, ui::SpaceM, ui::SpaceL, ui::SpaceM);
    layout->setSpacing(ui::SpaceM);
    // Opacity first, as in most layer panels: it applies to the active layer.
    auto row = new QHBoxLayout;
    row->setSpacing(ui::SpaceM);
    auto opacityLabel = new QLabel("Opacity");
    opacityLabel->setObjectName("layerOpacityLabel");
    opacityLabel->setProperty("role", "hint");
    row->addWidget(opacityLabel);
    opacitySlider = new QSlider(Qt::Horizontal);
    opacitySlider->setObjectName("layerOpacitySlider");
    opacitySlider->setRange(0, 255);
    opacitySlider->setAccessibleName("Layer opacity");
    row->addWidget(opacitySlider, 1);
    opacity = new QSpinBox;
    opacity->setObjectName("layerOpacity");
    opacity->setRange(0, 255);
    opacity->setAccessibleName("Layer opacity value");
    opacity->setToolTip("Active layer opacity (0–255)");
    opacity->setKeyboardTracking(false);
    opacity->setFixedWidth(64);
    row->addWidget(opacity);
    opacityLabel->setBuddy(opacity);
    layout->addLayout(row);
    auto layerList = new LayerList;
    layerList->moveRequested = [this](int row) {
        // The document numbers layers from the bottom, opposite to the panel.
        run(LayerCommand::Move, list->count() - 1 - row);
    };
    list = layerList;
    list->setObjectName("layerList");
    list->setAccessibleName("Layers");
    list->setIconSize({PreviewSize, PreviewSize});
    list->setItemDelegate(new LayerDelegate(list));
    ui::afterEvents(list, {QEvent::PaletteChange, QEvent::DevicePixelRatioChange}, [this] {
        QSignalBlocker blocked(list);
        for (int i = 0; i < list->count(); ++i)
            list->item(i)->setData(PixelKey, {});
        refresh();
    });
    list->setMinimumHeight(2 * ui::RowHeight); // short docks keep the command strip visible
    list->setSelectionMode(QAbstractItemView::ExtendedSelection);
    list->setEditTriggers(QAbstractItemView::EditKeyPressed);
    list->setToolTip("Drag a layer to reorder it. Click the eye to show or hide it. F2 renames.\n"
                     "Ctrl/Shift-click selects several layers for Transform.");
    layout->addWidget(list, 1);
    empty = ui::emptyState("Open a texture to see its layers", nullptr, "layers");
    empty->setObjectName("layersEmpty");
    layout->addWidget(empty, 1);
    // Compact command strip under the list.
    auto commands = new QWidget;
    commands->setObjectName("layerCommands");
    auto buttons = new QHBoxLayout(commands);
    buttons->setContentsMargins(0, 0, 0, 0);
    buttons->setSpacing(ui::SpaceXS);
    auto button = [&](const QString &icon, const QString &tip, const QString &name) {
        auto b = new QPushButton;
        b->setObjectName(name);
        b->setProperty("role", "icon");
        b->setProperty("novaIcon", icon);
        b->setIcon(ui::lineIcon(icon));
        b->setIconSize({ui::IconSize, ui::IconSize});
        b->setToolTip(tip);
        b->setAccessibleName(tip.section(" (", 0, 0));
        buttons->addWidget(b);
        return b;
    };
    // Groups read left to right: create and name, order, transform; delete stands apart
    // at the far edge so the destructive command is never next to a frequent one.
    const auto divider = [&] {
        buttons->addSpacing(ui::SpaceXS);
        auto rule = new QFrame;
        rule->setProperty("role", "vrule");
        rule->setFixedSize(1, ui::IconSize);
        buttons->addWidget(rule);
        buttons->addSpacing(ui::SpaceXS);
    };
    add = button("add", "New layer (Ctrl+Shift+N)", "addLayer");
    duplicate = button("duplicate", "Duplicate layer", "duplicateLayer");
    rename = button("rename", "Rename layer (F2 in the list)", "renameLayer");
    divider();
    up = button("up", "Raise layer (Ctrl+])", "raiseLayer");
    down = button("down", "Lower layer (Ctrl+[)", "lowerLayer");
    divider();
    transform = button("transform", "Transform selected layers… (move, flip, rotate, scale or recolour as one step)",
                       "transformSelectedLayers");
    buttons->addStretch();
    remove = button("delete", "Delete layer", "deleteLayer");
    layout->addWidget(commands);
    connect(transform, &QPushButton::clicked, this, [this] { if (transformSelected) transformSelected(); });
    connect(add, &QPushButton::clicked, this, &LayersPanel::addLayer);
    connect(duplicate, &QPushButton::clicked, this, &LayersPanel::duplicateLayer);
    connect(remove, &QPushButton::clicked, this, &LayersPanel::deleteLayer);
    connect(rename, &QPushButton::clicked, this, &LayersPanel::renameLayer);
    connect(up, &QPushButton::clicked, this, &LayersPanel::raiseLayer);
    connect(down, &QPushButton::clicked, this, &LayersPanel::lowerLayer);
    connect(opacity, &QSpinBox::valueChanged, this, [this](int value) {
        { QSignalBlocker block(opacitySlider); opacitySlider->setValue(value); }
        run(LayerCommand::Opacity, value);
    });
    // The slider previews its position and commits one opacity edit on release.
    connect(opacitySlider, &QSlider::sliderMoved, this, [this](int value) {
        QSignalBlocker block(opacity);
        opacity->setValue(value);
    });
    auto commitSlider = [this] {
        if (!document || opacitySlider->isSliderDown())
            return;
        for (const auto &layer : document->layers())
            if (layer.id == document->activeLayer() && layer.opacity != opacitySlider->value())
                run(LayerCommand::Opacity, opacitySlider->value());
    };
    connect(opacitySlider, &QSlider::sliderReleased, this, commitSlider);
    connect(opacitySlider, &QSlider::actionTriggered, this, [this, commitSlider](int action) {
        if (action != QAbstractSlider::SliderMove) // keyboard / page steps commit immediately
            QTimer::singleShot(0, this, commitSlider);
    });
    connect(list, &QListWidget::currentItemChanged, this, [this](QListWidgetItem *item) {
        if (!item || !document)
            return;
        QString error;
        session->edit(document, {LayerCommand::Select, QUuid(item->data(Qt::UserRole).toString())},
                      &error);
    });
    connect(list, &QListWidget::itemChanged, this, [this](QListWidgetItem *item) {
        if (!document || !item)
            return;
        const auto id = QUuid(item->data(Qt::UserRole).toString());
        for (const auto &layer : document->layers())
            if (layer.id == id) {
                LayerEdit edit{LayerCommand::Visibility, id, {}, item->checkState() == Qt::Checked};
                if (layer.name != item->text())
                    edit = {LayerCommand::Rename, id, item->text()};
                QString error;
                if (!session->edit(document, edit, &error)) {
                    setToolTip(error);
                    refresh();
                }
                break;
            }
    });
    connect(session, &DocumentSession::changed, this, [this](QUuid id) {
        if (document && id == document->id() && !document->strokeOpen())
            refresh();
    });
    setDocument({});
}
void LayersPanel::updateCommands() {
    for (const auto &[action, button] : commandButtons)
        action->setEnabled(button->isEnabledTo(this));
}

void LayersPanel::populateMenu(QMenu *menu, QDockWidget *dock) {
    // The main menu, popup and Search all use the same actions. Each command
    // follows its corresponding panel button, even while the dock is hidden.
    const auto command = [this, menu](QPushButton *button, const char *name, const QString &text,
                                      const QString &key, auto runCommand) {
        auto action = new QAction(text, this);
        menu->addAction(action);
        action->setObjectName(name);
        if (!key.isEmpty())
            action->setShortcut(QKeySequence(key));
        connect(action, &QAction::triggered, this, runCommand);
        commandButtons.emplaceBack(action, button);
        return action;
    };
    auto create = command(add, "layerAdd", "New Layer", "Ctrl+Shift+N", &LayersPanel::addLayer);
    auto copy = command(duplicate, "layerDuplicate", "Duplicate Layer", {}, &LayersPanel::duplicateLayer);
    auto erase = command(remove, "layerDelete", "Delete Layer", {}, &LayersPanel::deleteLayer);
    auto edit = command(rename, "layerRename", "Rename Layer", {}, [this, dock] {
        dock->show();
        dock->raise();
        renameLayer();
    });
    auto raise = command(up, "layerRaise", "Raise Layer", "Ctrl+]", &LayersPanel::raiseLayer);
    auto lower = command(down, "layerLower", "Lower Layer", "Ctrl+[", &LayersPanel::lowerLayer);
    auto first = command(up, "layerToTop", "Move Layer to Top", "Ctrl+Shift+]", [this] {
        run(LayerCommand::Move, list->count() - 1);
    });
    auto last = command(down, "layerToBottom", "Move Layer to Bottom", "Ctrl+Shift+[", [this] {
        run(LayerCommand::Move, 0);
    });
    menu->addSeparator();
    auto apply = command(transform, "layerTransformSelected", "Transform Selected Layers…", {}, [this] {
        if (transformSelected)
            transformSelected();
    });
    updateCommands();
    const QList<QAction *> actions{create, copy, edit, nullptr, first, raise, lower, last, nullptr, apply, nullptr, erase};
    list->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(list, &QListWidget::customContextMenuRequested, this, [this, actions](QPoint pos) {
        auto item = list->itemAt(pos);
        if (!document || !item)
            return;
        list->setCurrentItem(item, item->isSelected() ? QItemSelectionModel::NoUpdate
                                                     : QItemSelectionModel::ClearAndSelect);
        QMenu menu(list);
        menu.setObjectName("layerContextMenu");
        for (auto action : actions) {
            if (action)
                menu.addAction(action);
            else
                menu.addSeparator();
        }
        // Never leave a menu targeting a different layer after a document change.
        connect(session, &DocumentSession::changed, &menu, &QMenu::close);
        connect(session, &DocumentSession::closed, &menu, &QMenu::close);
        menu.exec(list->viewport()->mapToGlobal(pos));
    });
}
void LayersPanel::addLayer() {
    if (document)
        run(LayerCommand::Add, 0, "Layer " + QString::number(document->layers().size() + 1));
}
void LayersPanel::duplicateLayer() { run(LayerCommand::Duplicate); }
void LayersPanel::deleteLayer() { run(LayerCommand::Delete); }
void LayersPanel::renameLayer() {
    if (document && list->currentItem()) {
        list->setFocus();
        list->editItem(list->currentItem());
    }
}
void LayersPanel::raiseLayer() {
    if (document && list->currentRow() > 0)
        run(LayerCommand::Move, int(document->layers().size()) - list->currentRow());
}
void LayersPanel::lowerLayer() {
    if (document && list->currentRow() >= 0 && list->currentRow() < list->count() - 1)
        run(LayerCommand::Move, int(document->layers().size()) - list->currentRow() - 2);
}
void LayersPanel::refreshIcons() {
    for (auto b : findChildren<QPushButton *>())
        if (b->property("novaIcon").isValid())
            b->setIcon(ui::lineIcon(b->property("novaIcon").toString()));
}
void LayersPanel::run(LayerCommand command, int value, const QString &name) {
    if (!document)
        return;
    QString error;
    if (!session->edit(document, {command, document->activeLayer(), name, value}, &error)) {
        setToolTip(error);
        QToolTip::showText(mapToGlobal(rect().center()), error, this);
    }
}
void LayersPanel::setDocument(const std::shared_ptr<Document> &doc) {
    if(document!=doc) { QSignalBlocker blocked(list); list->clear(); }
    document = doc;
    refresh();
}
void LayersPanel::refresh() {
    QSignalBlocker blocked(list), blockedOpacity(opacity), blockedSlider(opacitySlider);
    const bool open = bool(document);
    for (QWidget *w : std::initializer_list<QWidget *>{list, opacity, opacitySlider, add, remove, duplicate, rename, up, down, transform})
        w->setEnabled(open);
    list->setVisible(open);
    empty->setVisible(!open);
    // Without a document the opacity row and commands have nothing to act on: hide them
    // rather than show 0 and a strip of disabled icons.
    for (auto w : std::initializer_list<QWidget *>{opacity, opacitySlider, findChild<QLabel *>("layerOpacityLabel"),
                                                   findChild<QWidget *>("layerCommands")})
        if (w)
            w->setVisible(open);
    if (!document) {
        list->clear();
        updateCommands();
        return;
    }
    const auto &layers = document->layers();
    auto selectedIds = selectedLayers();
    bool rebuild = list->count() != int(layers.size());
    if (!rebuild)
        for (int row = 0; row < list->count(); ++row)
            if (QUuid(list->item(row)->data(Qt::UserRole).toString()) !=
                layers[layers.size() - 1 - row].id)
                rebuild = true;
    if (rebuild) {
        // Preserve a multi-selection across moves, but follow the active layer
        // after add, duplicate, delete and undo instead of targeting the old row.
        if (!selectedIds.contains(document->activeLayer()))
            selectedIds.clear();
        list->clear();
    }
    int selected = -1;
    for (int row = 0; row < int(layers.size()); ++row) {
        const auto &layer = layers[layers.size() - 1 - row];
        auto item = rebuild ? new QListWidgetItem(list) : list->item(row);
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable |
                       Qt::ItemIsEditable | Qt::ItemIsDragEnabled);
        item->setData(Qt::UserRole, layer.id.toString());
        if (item->data(PixelKey).toLongLong() != layer.pixels.cacheKey()) {
            item->setIcon(layerPreview(layer.pixels, list->devicePixelRatioF()));
            item->setData(PixelKey, layer.pixels.cacheKey());
        }
        item->setData(Opacity, layer.opacity);
        if (item->text() != layer.name)
            item->setText(layer.name);
        item->setCheckState(layer.visible ? Qt::Checked : Qt::Unchecked);
        const auto detail = QString("%1 · %2% opacity").arg(layer.visible ? "Visible" : "Hidden")
                                .arg(qRound(layer.opacity * 100.0 / 255));
        item->setData(Qt::AccessibleDescriptionRole, detail);
        item->setToolTip(Qt::convertFromPlainText(layer.name + "\n" + detail +
                           (layer.visible ? "" : "\nShow this layer before drawing.")));
        if (layer.id == document->activeLayer()) {
            selected = row;
            opacity->setValue(layer.opacity);
            opacitySlider->setValue(layer.opacity);
        }
        item->setSelected(selectedIds.contains(layer.id) || (selectedIds.isEmpty() && layer.id==document->activeLayer()));
    }
    list->setCurrentRow(selected, QItemSelectionModel::NoUpdate);
    remove->setEnabled(layers.size() > 1);
    add->setEnabled(layers.size() < Document::LayerLimit);
    duplicate->setEnabled(layers.size() < Document::LayerLimit);
    up->setEnabled(selected > 0);
    down->setEnabled(selected >= 0 && selected < list->count() - 1);
    updateCommands();
}
QVector<QUuid> LayersPanel::selectedLayers() const {
    QVector<QUuid> out;
    for(auto item:list->selectedItems())out<<QUuid(item->data(Qt::UserRole).toString());
    return out;
}
} // namespace nova
