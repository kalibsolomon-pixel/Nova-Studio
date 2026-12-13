// SPDX-License-Identifier: GPL-3.0-or-later
#include "panels.h"
#include "theme.h"
#include <QClipboard>
#include <QColorDialog>
#include <QComboBox>
#include <QFileDialog>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QSlider>
#include <QSpinBox>
#include <QStackedLayout>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>

namespace nova {
namespace {
QString hexColour(QRgb c) {
    return qAlpha(c) == 255 ? QColor::fromRgba(c).name(QColor::HexRgb).toUpper() : ops::colorName(c);
}
// A colour-channel slider: its track previews the colours the channel reaches, and the
// handle carries the current colour, as in dedicated paint tools.
class ChannelSlider : public QSlider {
    QGradientStops stops;
    QColor handle;

  public:
    ChannelSlider() : QSlider(Qt::Horizontal) {}
    void setTrack(QGradientStops s, QColor c) {
        stops = std::move(s);
        handle = c;
        update();
    }

  protected:
    void paintEvent(QPaintEvent *) override {
        const auto &t = ui::current();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const qreal radius = 7;
        const QRectF track(radius, height() / 2.0 - 3, width() - 2 * radius, 6);
        QLinearGradient fill(track.topLeft(), track.topRight());
        fill.setStops(stops.isEmpty() ? QGradientStops{{0, t.raised}, {1, t.raised}} : stops);
        p.setPen(QPen(t.borderStrong, 1));
        p.setBrush(fill);
        p.drawRoundedRect(track, 3, 3);
        const qreal span = std::max(1, maximum() - minimum());
        const QPointF centre(track.left() + (value() - minimum()) / span * track.width(), height() / 2.0);
        p.setPen(QPen(QColor(0, 0, 0, 110), 1));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(centre, radius, radius);
        p.setPen(QPen(Qt::white, 2));
        p.setBrush(handle.isValid() ? handle : t.accent);
        p.drawEllipse(centre, radius - 1.5, radius - 1.5);
        if (hasFocus()) {
            p.setPen(QPen(t.accent, 1.5));
            p.setBrush(Qt::NoBrush);
            p.drawEllipse(centre, radius + 1.5, radius + 1.5);
        }
    }
};
} // namespace
// Each colour is a real list item so keyboard navigation and assistive technology
// use the same grid as the pointer. The surrounding Colours dock owns scrolling.
class SwatchGrid : public QListWidget {
    static constexpr int Cell = 21;
    class SwatchDelegate : public QStyledItemDelegate {
      public:
        using QStyledItemDelegate::QStyledItemDelegate;
        QSize sizeHint(const QStyleOptionViewItem &, const QModelIndex &) const override { return {Cell, Cell}; }
        void paint(QPainter *p, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
            const auto &t = ui::current();
            const QRect r = option.rect.adjusted(1, 1, -1, -1);
            p->save();
            p->fillRect(r, t.checkerDark);
            p->fillRect(r.adjusted(0, 0, -r.width() / 2, -r.height() / 2), t.checkerLight);
            p->fillRect(r.adjusted(r.width() / 2, r.height() / 2, 0, 0), t.checkerLight);
            p->fillRect(r, index.data(Qt::UserRole).value<QColor>());
            QColor rim = t.text;
            rim.setAlpha(45);
            const bool active = option.state.testFlag(QStyle::State_HasFocus);
            const bool hover = option.state.testFlag(QStyle::State_MouseOver);
            p->setPen(active || hover ? Qt::white : rim);
            p->drawRect(r.adjusted(0, 0, -1, -1));
            if (active || hover) {
                p->setPen(Qt::black);
                p->drawRect(r.adjusted(1, 1, -2, -2));
            }
            if (active)
                p->fillRect(r.left() + 3, r.bottom() - 4, r.width() - 6, 2, Qt::white);
            p->restore();
        }
    };
    void fitRows() {
        const int columns = std::max(1, viewport()->width() / Cell);
        const int height = ((count() + columns - 1) / columns) * Cell;
        if (minimumHeight() != height)
            setFixedHeight(height);
    }
    void resizeEvent(QResizeEvent *event) override {
        QListWidget::resizeEvent(event);
        fitRows();
    }
    void revealCurrent() {
        if (currentRow() < 0)
            return;
        for (auto parent = parentWidget(); parent; parent = parent->parentWidget())
            if (auto scroll = qobject_cast<QScrollArea *>(parent)) {
                const auto center = viewport()->mapTo(scroll->widget(), visualItemRect(currentItem()).center());
                scroll->ensureVisible(center.x(), center.y(), Cell, Cell);
                break;
            }
    }
    void focusInEvent(QFocusEvent *event) override {
        QListWidget::focusInEvent(event);
        if (count() && currentRow() < 0)
            setCurrentRow(0);
        revealCurrent();
    }
    bool event(QEvent *event) override {
        if (event->type() == QEvent::ShortcutOverride && currentRow() >= 0 &&
            static_cast<QKeyEvent *>(event)->matches(QKeySequence::Copy)) {
            event->accept();
            return true;
        }
        return QListWidget::event(event);
    }
    void keyPressEvent(QKeyEvent *event) override {
        if (currentRow() >= 0 && event->matches(QKeySequence::Copy)) {
            QGuiApplication::clipboard()->setText(hexColour(colors[size_t(currentRow())]));
            return;
        }
        if (currentRow() >= 0 && (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter ||
                                   event->key() == Qt::Key_Space)) {
            picked(currentRow(), event->modifiers().testFlag(Qt::ShiftModifier));
            return;
        }
        QListWidget::keyPressEvent(event);
        revealCurrent();
    }
    void mousePressEvent(QMouseEvent *event) override {
        const int i = indexAt(event->position().toPoint()).row();
        if (i < 0 || (event->button() != Qt::LeftButton && event->button() != Qt::RightButton))
            return;
        setCurrentRow(i);
        if (event->button() == Qt::RightButton && editable && (event->modifiers() & Qt::ControlModifier))
            removeAt(i);
        else
            picked(i, event->button() == Qt::RightButton);
    }
    void mouseDoubleClickEvent(QMouseEvent *event) override {
        const int i = indexAt(event->position().toPoint()).row();
        if (i >= 0 && editable && event->button() == Qt::LeftButton)
            edit(i);
    }

  public:
    std::vector<QRgb> colors;
    std::function<void(int, bool)> picked;
    std::function<void(int)> edit, removeAt;
    bool editable = false;

    SwatchGrid() {
        setViewMode(QListView::IconMode);
        setMovement(QListView::Static);
        setResizeMode(QListView::Adjust);
        setGridSize({Cell, Cell});
        setSpacing(0);
        setFrameShape(QFrame::NoFrame);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setUniformItemSizes(true);
        setMouseTracking(true);
        setItemDelegate(new SwatchDelegate(this));
        setAccessibleDescription("Arrow keys move. Enter sets foreground. Shift+Enter sets background. Ctrl+C copies hex.");
    }
    void setColors(const std::vector<QRgb> &values, bool canEdit = false) {
        if (colors == values && editable == canEdit)
            return;
        int previous = currentRow();
        if (previous >= 0) {
            const auto found = std::find(values.begin(), values.end(), colors[size_t(previous)]);
            if (found != values.end())
                previous = int(found - values.begin());
        }
        colors = values;
        editable = canEdit;
        clear();
        for (const auto color : colors) {
            auto item = new QListWidgetItem(this);
            item->setData(Qt::UserRole, QColor::fromRgba(color));
            const auto name = hexColour(color);
            item->setData(Qt::AccessibleTextRole, name);
            item->setToolTip(name + " · Ctrl+C copies hex\nClick or Enter for foreground · Right-click or Shift+Enter for background" +
                             (editable ? "\nDouble-click to edit · Ctrl+right-click to remove" : ""));
        }
        setCurrentRow(std::min(previous, count() - 1));
        fitRows();
    }
};

namespace {
QIcon swatchIcon(QRgb c, int size = 30) {
    QPixmap pm(size, size);
    QPainter p(&pm);
    p.fillRect(pm.rect(), ui::current().checkerDark);
    p.fillRect(QRect(0, 0, size / 2, size / 2), ui::current().checkerLight);
    p.fillRect(QRect(size / 2, size / 2, size / 2, size / 2), ui::current().checkerLight);
    p.fillRect(pm.rect(), QColor::fromRgba(c));
    p.setPen(Qt::black);
    p.drawRect(pm.rect().adjusted(0, 0, -1, -1));
    return QIcon(pm);
}
} // namespace

ColorPanel::ColorPanel(ToolState *s, PaletteStore *p, QWidget *parent) : QWidget(parent), state(s), store(p) {
    setObjectName("colorPanel");
    auto v = new QVBoxLayout(this);
    v->setContentsMargins(ui::SpaceXL, ui::SpaceL, ui::SpaceXL, ui::SpaceL);
    v->setSpacing(ui::SpaceM);
    auto top = new QHBoxLayout;
    fg = new QToolButton;
    fg->setObjectName("foregroundSwatch");
    fg->setAccessibleName("Choose foreground colour");
    fg->setIconSize({30, 30});
    fg->setToolTip("Foreground colour (click to choose)");
    bg = new QToolButton;
    bg->setObjectName("backgroundSwatch");
    bg->setAccessibleName("Choose background colour");
    bg->setIconSize({22, 22});
    bg->setToolTip("Background colour (click to choose)");
    auto swap = ui::iconButton("swap-colors", "Swap colours (X)");
    auto reset = ui::iconButton("reset-colors", "Default black/white (D)");
    top->addWidget(fg);
    top->addWidget(bg);
    top->addWidget(swap);
    top->addWidget(reset);
    top->addStretch();
    auto copyHex = new QPushButton("Copy hex");
    copyHex->setObjectName("copyForegroundHex");
    copyHex->setToolTip("Copy the foreground colour, including transparency");
    top->addWidget(copyHex);
    auto copied = new QTimer(copyHex);
    copied->setSingleShot(true);
    connect(copyHex, &QPushButton::clicked, this, [this, copyHex, copied] {
        QGuiApplication::clipboard()->setText(hexColour(state->foreground));
        copyHex->setText("Copied");
        copied->start(1500);
    });
    connect(copied, &QTimer::timeout, copyHex, [copyHex] { copyHex->setText("Copy hex"); });
    v->addLayout(top);
    // Hex shares its row with the slider model, as in other colour pickers; the field keeps
    // room for the longest code (#AARRGGBB), so the palette below stays in view.
    auto hexRow = new QHBoxLayout;
    hexRow->setSpacing(ui::SpaceL);
    auto hexLabel = new QLabel("Hex");
    hexLabel->setProperty("role", "hint");
    hexRow->addWidget(hexLabel);
    hex = new QLineEdit;
    hex->setObjectName("colorHex");
    hex->setAccessibleName("Foreground hex colour");
    hex->setToolTip("Hexadecimal colour: #RRGGBB or #AARRGGBB");
    hex->setMinimumWidth(hex->fontMetrics().horizontalAdvance("#AARRGGBB") + 2 * ui::SpaceL + 2 * ui::SpaceS);
    hexRow->addWidget(hex, 1);
    model = new QComboBox;
    model->addItems({"HSV", "HSL"});
    model->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    model->setMinimumContentsLength(4);
    model->setToolTip("Hue/saturation model for the sliders (encoded sRGB)");
    model->setAccessibleName("Colour slider model");
    hexRow->addWidget(model);
    v->addLayout(hexRow);
    auto hexError = new QLabel("Use #RRGGBB or #AARRGGBB. Colour unchanged.");
    hexError->setObjectName("colourHexError");
    hexError->setProperty("role", "warning");
    hexError->setWordWrap(true);
    hexError->hide();
    v->addWidget(hexError);
    auto grid2 = new QGridLayout;
    grid2->setHorizontalSpacing(4);
    grid2->setVerticalSpacing(2);
    const char *names[3] = {"H", "S", "V"};
    for (int i = 0; i < 3; ++i) {
        auto l = new QLabel(names[i]);
        l->setObjectName(QString("channelLabel%1").arg(i));
        l->setProperty("role", "hint");
        slider[i] = new ChannelSlider;
        channel[i] = new QSpinBox;
        static const QString descriptions[] = {"Hue", "Saturation", "Value"};
        slider[i]->setAccessibleName(descriptions[i]);
        channel[i]->setAccessibleName(descriptions[i]);
        channel[i]->setButtonSymbols(QAbstractSpinBox::NoButtons); // compact value field; wheel and keys step
        slider[i]->setRange(0, i == 0 ? 359 : 100);
        channel[i]->setRange(0, i == 0 ? 359 : 100);
        grid2->addWidget(l, i, 0);
        grid2->addWidget(slider[i], i, 1);
        grid2->addWidget(channel[i], i, 2);
        connect(slider[i], &QSlider::valueChanged, channel[i], &QSpinBox::setValue);
        connect(channel[i], &QSpinBox::valueChanged, slider[i], &QSlider::setValue);
        connect(channel[i], &QSpinBox::valueChanged, this, [this] {
            if (updating)
                return;
            const double h = channel[0]->value(), a = channel[1]->value() / 100.0, b = channel[2]->value() / 100.0;
            push(model->currentIndex() == 0 ? ops::fromHsv({h, a, b}, alpha->value())
                                            : ops::fromHsl({h, a, b}, alpha->value()));
        });
    }
    // R G / B A as a two-by-two grid, so no field is squeezed at common dock widths.
    auto rgbRow = new QGridLayout;
    rgbRow->setHorizontalSpacing(ui::SpaceS);
    rgbRow->setVerticalSpacing(ui::SpaceS);
    rgbRow->setColumnStretch(1, 1);
    rgbRow->setColumnStretch(3, 1);
    rgbRow->setColumnMinimumWidth(2, ui::SpaceL + 10);
    auto channelLabel = [](const char *text) {
        auto l = new QLabel(text);
        l->setProperty("role", "hint");
        return l;
    };
    const char *rgbNames[3] = {"R", "G", "B"};
    const char *rgbDescriptions[3] = {"Red", "Green", "Blue"};
    for (int i = 0; i < 3; ++i) {
        rgb[i] = new QSpinBox;
        rgb[i]->setAccessibleName(rgbDescriptions[i]);
        rgb[i]->setRange(0, 255);
        rgb[i]->setButtonSymbols(QAbstractSpinBox::NoButtons);
        rgb[i]->setObjectName(QString("rgb%1").arg(rgbNames[i]));
        rgbRow->addWidget(channelLabel(rgbNames[i]), i / 2, (i % 2) * 2);
        rgbRow->addWidget(rgb[i], i / 2, (i % 2) * 2 + 1);
        connect(rgb[i], &QSpinBox::valueChanged, this, [this] {
            if (!updating)
                push(qRgba(rgb[0]->value(), rgb[1]->value(), rgb[2]->value(), alpha->value()));
        });
    }
    alpha = new QSpinBox;
    alpha->setAccessibleName("Alpha");
    alpha->setRange(0, 255);
    alpha->setButtonSymbols(QAbstractSpinBox::NoButtons);
    alpha->setObjectName("rgbA");
    rgbRow->addWidget(channelLabel("A"), 1, 2);
    rgbRow->addWidget(alpha, 1, 3);
    connect(alpha, &QSpinBox::valueChanged, this, [this](int a) {
        if (!updating)
            push(qRgba(qRed(state->foreground), qGreen(state->foreground), qBlue(state->foreground), a));
    });
    grid2->addLayout(rgbRow, 3, 0, 1, 3);
    v->addLayout(grid2);
    v->addSpacing(ui::SpaceS);
    auto recentHeader = new QHBoxLayout;
    recentHeader->addWidget(ui::sectionTitle("Recent"), 1);
    saveRecent = new QToolButton;
    saveRecent->setObjectName("saveRecentPalette");
    saveRecent->setText("Save as palette…");
    saveRecent->setToolTip("Create a palette from recent colours, newest first");
    recentHeader->addWidget(saveRecent);
    v->addLayout(recentHeader);
    recent = new SwatchGrid;
    recent->setObjectName("recentSwatches");
    recent->setAccessibleName("Recent colours");
    recentHint = ui::hint("Paint colours appear here.");
    v->addWidget(recentHint);
    v->addWidget(recent);
    v->addSpacing(ui::SpaceS);
    v->addWidget(ui::sectionTitle("Palette"));
    auto pRow = new QHBoxLayout;
    paletteBox = new QComboBox;
    paletteBox->setObjectName("paletteSelector");
    paletteBox->setAccessibleName("Active palette");
    // Long palette names elide instead of widening the panel past its dock.
    paletteBox->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    paletteBox->setMinimumContentsLength(8);
    paletteBox->setToolTip("Active palette (also used by palette lock and Map to Palette)");
    auto menuButton = new QToolButton;
    menuButton->setProperty("novaIcon", "menu");
    menuButton->setIcon(ui::lineIcon("menu"));
    menuButton->setObjectName("paletteMenu");
    menuButton->setAccessibleName("Palette commands");
    menuButton->setToolTip("Palette commands");
    menuButton->setPopupMode(QToolButton::InstantPopup);
    auto menu = new QMenu(menuButton);
    menuButton->setMenu(menu);
    pRow->addWidget(paletteBox, 1);
    pRow->addWidget(menuButton);
    v->addLayout(pRow);
    grid = new SwatchGrid;
    grid->setObjectName("paletteSwatches");
    grid->setAccessibleName("Palette colours");
    paletteHint = ui::hint("Use the palette menu to add a colour.");
    v->addWidget(paletteHint);
    v->addWidget(grid);
    v->addStretch();

    connect(fg, &QToolButton::clicked, this, [this] {
        auto c = QColorDialog::getColor(QColor::fromRgba(state->foreground), this, "Foreground", QColorDialog::ShowAlphaChannel);
        if (c.isValid())
            state->setForeground(c.rgba());
    });
    connect(bg, &QToolButton::clicked, this, [this] {
        auto c = QColorDialog::getColor(QColor::fromRgba(state->background), this, "Background", QColorDialog::ShowAlphaChannel);
        if (c.isValid())
            state->setBackground(c.rgba());
    });
    connect(swap, &QToolButton::clicked, state, &ToolState::swapColors);
    connect(reset, &QToolButton::clicked, state, &ToolState::resetColors);
    connect(model, &QComboBox::currentIndexChanged, this, [this] {
        findChild<QLabel *>("channelLabel2")->setText(model->currentIndex() == 0 ? "V" : "L");
        const auto name = model->currentIndex() == 0 ? "Value" : "Lightness";
        slider[2]->setAccessibleName(name);
        channel[2]->setAccessibleName(name);
        pull();
    });
    connect(hex, &QLineEdit::textEdited, hexError, &QWidget::hide);
    connect(state, &ToolState::colorsChanged, hexError, &QWidget::hide);
    // Closing a window with this field focused can emit editingFinished while
    // QWidget hides its children, after the window's ToolState has been destroyed.
    connect(hex, &QLineEdit::editingFinished, state, [this, hexError] {
        bool ok = false;
        auto text = hex->text().trimmed();
        if (!text.startsWith('#'))
            text.prepend('#');
        const QRgb c = ops::parseColor(text, &ok);
        if (ok)
            state->setForeground(c);
        hex->setText(hexColour(state->foreground));
        hexError->setVisible(!ok);
        if (!ok && hex->hasFocus())
            hex->selectAll();
    });
    connect(state, &ToolState::colorsChanged, this, [this] {
        pull();
        rebuildRecent();
    });
    connect(paletteBox, &QComboBox::currentIndexChanged, this, [this] {
        const auto colors = activePalette();
        grid->setColors(colors, editable() != nullptr);
        grid->setVisible(!colors.empty());
        paletteHint->setVisible(colors.empty());
        state->palette = colors;
        state->touch();
    });
    for (auto swatches : {grid, recent})
        swatches->picked = [this, swatches](int i, bool background) {
            const QRgb c = swatches->colors[size_t(i)];
            if (background)
                state->setBackground(c);
            else
                state->setForeground(c);
        };
    grid->edit = [this](int i) {
        auto p = editable();
        if (!p)
            return;
        auto updated = *p;
        auto c = QColorDialog::getColor(QColor::fromRgba(updated.colors[size_t(i)]), this, "Edit palette colour",
                                        QColorDialog::ShowAlphaChannel);
        if (c.isValid()) {
            updated.colors[size_t(i)] = c.rgba();
            replaceActive(std::move(updated));
        }
    };
    grid->removeAt = [this](int i) {
        if (auto p = editable()) {
            auto updated = *p;
            updated.colors.erase(updated.colors.begin() + i);
            replaceActive(std::move(updated));
        }
    };
    auto requireEditable = [this]() -> Palette * {
        auto p = editable();
        if (!p)
            QMessageBox::information(this, "Built-in palette",
                                     "Built-in palettes are read-only. Duplicate it with “New palette from current” first.");
        return p;
    };
    menu->addAction("New empty palette…", this, [this] {
        bool ok = false;
        auto name = QInputDialog::getText(this, "New palette", "Name", QLineEdit::Normal, "My palette", &ok);
        if (ok)
            createPalette(name, {});
    });
    menu->addAction("New palette from current", this, [this] {
        createPalette(activePaletteName() + " copy", activePalette());
    });
    connect(saveRecent, &QToolButton::clicked, this, [this] {
        const auto colors = recent->colors;
        if (colors.empty())
            return;
        bool ok = false;
        const auto name = QInputDialog::getText(this, "Save recent colours", "Palette name",
                                                QLineEdit::Normal, store->uniqueName("Recent colours"), &ok);
        if (ok && !name.trimmed().isEmpty())
            createPalette(name, colors);
    });
    menu->addAction("Rename…", this, [this, requireEditable] {
        if (auto p = requireEditable()) {
            bool ok = false;
            auto name = QInputDialog::getText(this, "Rename palette", "Name", QLineEdit::Normal, p->name, &ok).trimmed();
            if (ok && !name.isEmpty() && name != p->name) {
                replaceActive({store->uniqueName(name), p->colors});
            }
        }
    });
    menu->addAction("Delete", this, [this, requireEditable] {
        if (auto p = requireEditable())
            if (QMessageBox::question(this, "Delete palette", "Delete “" + p->name + "”?") == QMessageBox::Yes) {
                const auto name = p->name;
                auto next = *store;
                std::erase_if(next.palettes, [&](const Palette &x) { return x.name == name; });
                persist(next);
            }
    });
    menu->addSeparator();
    menu->addAction("Add foreground colour", this, [this, requireEditable] {
        if (auto p = requireEditable(); p && int(p->colors.size()) < Palette::MaxColors) {
            auto updated = *p;
            updated.colors.push_back(state->foreground);
            replaceActive(std::move(updated));
        }
    });
    menu->addAction("Extract from image…", this, [this] {
        if (!currentImage)
            return;
        const auto image = currentImage();
        if (image.isNull())
            return;
        bool ok = false;
        const int n = QInputDialog::getInt(this, "Extract palette", "Maximum colours", 16, 2, 256, 1, &ok);
        if (ok)
            createPalette("Extracted", ops::extractPalette(image, n));
    });
    auto sort = menu->addMenu("Sort");
    for (auto [label, mode] : {std::pair{"By hue", PaletteSort::Hue}, {"By luminance", PaletteSort::Luminance},
                               {"By saturation", PaletteSort::Saturation}})
        sort->addAction(label, this, [this, requireEditable, mode] {
            if (auto p = requireEditable()) {
                auto updated = *p;
                sortPalette(updated, mode);
                replaceActive(std::move(updated));
            }
        });
    menu->addAction("Remove duplicates", this, [this, requireEditable] {
        if (auto p = requireEditable()) {
            auto updated = *p;
            removeDuplicateColors(updated);
            replaceActive(std::move(updated));
        }
    });
    menu->addSeparator();
    menu->addAction("Reload palettes from disk", this, [this] {
        QString error;
        if (store->load(&error))
            rebuildPalettes();
        else
            QMessageBox::warning(this, "Palette library", error);
    })->setObjectName("reloadPalettes");
    menu->addAction("Import…", this, [this] {
        const auto path = QFileDialog::getOpenFileName(this, "Import palette", {}, paletteFileFilter());
        if (path.isEmpty())
            return;
        Palette imported;
        QString error;
        if (!importPalette(path, &imported, &error)) {
            QMessageBox::warning(this, "Import failed", error);
            return;
        }
        createPalette(imported.name, imported.colors);
    });
    menu->addAction("Export…", this, [this] {
        const auto path = QFileDialog::getSaveFileName(this, "Export palette", activePaletteName() + ".gpl", paletteFileFilter());
        if (path.isEmpty())
            return;
        Palette out{activePaletteName(), activePalette()};
        QString error;
        if (!exportPalette(path, out, &error))
            QMessageBox::warning(this, "Export failed", error);
    });
    menu->addSeparator();
    menu->addAction("Map image to palette…", this, [this] {
        if (mapImage)
            mapImage(activePaletteText());
    });
    menu->addAction("Replace background colour with foreground in image", this, [this] {
        if (replaceInImage)
            replaceInImage(state->background, state->foreground);
    });
    rebuildPalettes();
    pull();
    rebuildRecent();
}
Palette *ColorPanel::editable() { return store->find(paletteBox->currentData().toString()); }
void ColorPanel::replaceActive(Palette palette) {
    auto next = *store;
    if (auto active = next.find(activePaletteName())) {
        *active = std::move(palette);
        persist(next, active->name);
    }
}
bool ColorPanel::persist(PaletteStore &next, QString selected) {
    QString error;
    if (!next.save(&error)) {
        QMessageBox::warning(this, "Palette library", "Palettes could not be saved. " + error +
                             "\n\nIf another window changed them, choose Reload palettes from disk and try again.");
        return false;
    }
    *store = std::move(next);
    rebuildPalettes(selected);
    return true;
}
QString ColorPanel::activePaletteName() const { return paletteBox->currentData().toString(); }
std::vector<QRgb> ColorPanel::activePalette() const {
    for (const auto &p : store->all())
        if (p.name == activePaletteName())
            return p.colors;
    return {};
}
QString ColorPanel::activePaletteText() const {
    QStringList parts;
    for (auto c : activePalette())
        parts.append(ops::colorName(c));
    return parts.join(',');
}
void ColorPanel::selectPalette(const QString &name) {
    const int i = paletteBox->findData(name);
    if (i >= 0)
        paletteBox->setCurrentIndex(i);
}
bool ColorPanel::createPalette(const QString &name, const std::vector<QRgb> &colors) {
    Palette p;
    p.name = store->uniqueName(name);
    p.colors = colors;
    if (int(p.colors.size()) > Palette::MaxColors)
        p.colors.resize(Palette::MaxColors);
    auto next = *store;
    next.palettes.push_back(p);
    return persist(next, p.name);
}
void ColorPanel::rebuildPalettes(const QString &select) {
    const auto keep = select.isEmpty() ? activePaletteName() : select;
    QSignalBlocker block(paletteBox);
    paletteBox->clear();
    for (const auto &p : store->all())
        paletteBox->addItem(QString("%1%2 (%3)").arg(p.builtIn ? "◆ " : "").arg(p.name).arg(p.colors.size()), p.name);
    const int i = paletteBox->findData(keep);
    paletteBox->setCurrentIndex(i >= 0 ? i : 0);
    block.unblock();
    emit paletteBox->currentIndexChanged(paletteBox->currentIndex());
}
void ColorPanel::rebuildRecent() {
    std::vector<QRgb> colors;
    for (const auto &name : state->recent.mid(0, 16))
        colors.push_back(ops::parseColor(name));
    recent->setColors(colors);
    recent->setVisible(!colors.empty());
    saveRecent->setVisible(!colors.empty());
    recentHint->setVisible(colors.empty());
}
void ColorPanel::pull() {
    updating = true;
    const QRgb c = state->foreground;
    fg->setIcon(swatchIcon(c, 30));
    bg->setIcon(swatchIcon(state->background, 22));
    if (!hex->hasFocus())
        hex->setText(hexColour(c));
    // Keep the hue when the colour is grey so dragging saturation is stable.
    if (model->currentIndex() == 0) {
        const auto h = ops::toHsv(c);
        if (h.s > 0)
            channel[0]->setValue(int(std::lround(h.h)) % 360);
        channel[1]->setValue(int(std::lround(h.s * 100)));
        channel[2]->setValue(int(std::lround(h.v * 100)));
    } else {
        const auto h = ops::toHsl(c);
        if (h.s > 0)
            channel[0]->setValue(int(std::lround(h.h)) % 360);
        channel[1]->setValue(int(std::lround(h.s * 100)));
        channel[2]->setValue(int(std::lround(h.l * 100)));
    }
    rgb[0]->setValue(qRed(c));
    rgb[1]->setValue(qGreen(c));
    rgb[2]->setValue(qBlue(c));
    alpha->setValue(qAlpha(c));
    updating = false;
    // Channel tracks: hue sweeps the spectrum; the others run from 0 to 100% of the current colour.
    const bool hsv = model->currentIndex() == 0;
    const double h = channel[0]->value() / 360.0, a = channel[1]->value() / 100.0, b = channel[2]->value() / 100.0;
    const auto colour = [hsv](double hue, double sat, double level) {
        return hsv ? QColor::fromHsvF(float(hue), float(sat), float(level))
                   : QColor::fromHslF(float(hue), float(sat), float(level));
    };
    QGradientStops hue, saturation, level;
    for (int i = 0; i <= 6; ++i)
        hue.append({i / 6.0, colour(std::min(i / 6.0, 0.9999), 1, hsv ? 1 : 0.5)});
    saturation = {{0, colour(h, 0, b)}, {1, colour(h, 1, b)}};
    level = hsv ? QGradientStops{{0, colour(h, a, 0)}, {1, colour(h, a, 1)}}
                : QGradientStops{{0, colour(h, a, 0)}, {0.5, colour(h, a, 0.5)}, {1, colour(h, a, 1)}};
    const QColor current = QColor::fromRgb(qRed(c), qGreen(c), qBlue(c));
    const QGradientStops tracks[3] = {hue, saturation, level};
    for (int i = 0; i < 3; ++i)
        if (auto track = dynamic_cast<ChannelSlider *>(slider[i]))
            track->setTrack(tracks[i], current);
}
void ColorPanel::push(QRgb c) {
    state->foreground = c;
    emit state->colorsChanged();
    state->touch();
}

namespace {
class HistoryDelegate : public QStyledItemDelegate {
    QListWidget *list;

  public:
    explicit HistoryDelegate(QListWidget *view) : QStyledItemDelegate(view), list(view) {}
    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &) const override {
        return {1, std::max(ui::RowHeight, option.fontMetrics.height() + ui::SpaceL)};
    }
    void paint(QPainter *p, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        QStyleOptionViewItem row(option);
        initStyleOption(&row, index);
        const auto title = row.text;
        row.text.clear();
        list->style()->drawControl(QStyle::CE_ItemViewItem, &row, p, list);
        const auto &t = ui::current();
        const bool selected = row.state.testFlag(QStyle::State_Selected);
        const bool future = index.row() > list->currentRow();
        const auto ink = selected ? t.selectionText : future ? t.disabled : t.text;
        const auto quiet = selected ? t.selectionText : future ? t.disabled : t.muted;
        auto area = row.rect.adjusted(ui::SpaceL, 0, -ui::SpaceL, 0);
        p->save();
        if (selected)
            p->fillRect(QRect(row.rect.topLeft(), QSize(ui::SpaceXS, row.rect.height())), t.accent);
        p->setFont(ui::font(ui::Type::Caption));
        p->setPen(quiet);
        const int digits = std::max(2, int(QString::number(list->count() - 1).size()));
        const int gutter = p->fontMetrics().horizontalAdvance(QString(digits, '0'));
        p->drawText(area.left(), area.top(), gutter, area.height(), Qt::AlignVCenter | Qt::AlignRight,
                    QString::number(index.row()));
        area.setLeft(area.left() + gutter + ui::SpaceXL);
        const auto marker = index.data(Qt::UserRole).toString();
        if (!marker.isEmpty()) {
            p->setPen(selected ? t.selectionText : t.success);
            p->drawText(area, Qt::AlignVCenter | Qt::AlignRight, marker);
            area.setRight(area.right() - p->fontMetrics().horizontalAdvance(marker) - ui::SpaceL);
        }
        p->setFont(row.font);
        p->setPen(ink);
        p->drawText(area, Qt::AlignVCenter | Qt::AlignLeft, row.fontMetrics.elidedText(title, Qt::ElideRight, area.width()));
        p->restore();
    }
};
} // namespace
HistoryPanel::HistoryPanel(DocumentSession *s, QWidget *parent) : QWidget(parent), session(s) {
    // Keep the dock's size hints stable when switching between a texture and Welcome.
    pages = new QStackedLayout(this);
    pages->addWidget(ui::emptyState("Open a texture to see its history"));
    auto history = new QWidget;
    pages->addWidget(history);
    auto v = new QVBoxLayout(history);
    v->setContentsMargins(ui::SpaceM, ui::SpaceM, ui::SpaceM, ui::SpaceM);
    v->setSpacing(ui::SpaceS);
    auto header = new QHBoxLayout;
    position = ui::hint({});
    position->setObjectName("historyPosition");
    position->setWordWrap(false);
    header->addWidget(position, 1);
    goToSaved = new QPushButton;
    goToSaved->setObjectName("historyGoToSaved");
    header->addWidget(goToSaved);
    v->addLayout(header);
    list = new QListWidget;
    list->setObjectName("historyList");
    list->setAccessibleName("Edit history");
    list->setItemDelegate(new HistoryDelegate(list));
    list->setUniformItemSizes(true);
    list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list->setToolTip("Click a step to undo or redo to it");
    v->addWidget(list, 1);
    connect(goToSaved, &QPushButton::clicked, this, [this] {
        if (!document || document->strokeOpen())
            return;
        if (const auto step = document->savedHistoryCursor())
            session->jump(document, *step);
    });
    connect(list, &QListWidget::currentRowChanged, this, [this](int row) {
        if (updating || !document || row < 0)
            return;
        session->jump(document, row); // row 0 = original, row n = after n steps
    });
    refresh();
}
void HistoryPanel::setDocument(const std::shared_ptr<Document> &doc) {
    document = doc;
    refresh();
}
void HistoryPanel::refresh() {
    Shown now;
    if (document) {
        now = {document->instanceId(), document->changeSerial(), document->historyOperations(),
               document->historyCursor(), document->savedHistoryCursor().value_or(-1),
               !document->revision().exists && !document->editableRevision().exists};
        // Edits that are not history steps (an open stroke) still bump the serial; the rows
        // only depend on the history, so an identical snapshot needs no work at all.
        if (now == shown && list->count() == now.count + 1)
            return;
    }
    updating = true;
    pages->setCurrentIndex(document ? 1 : 0);
    QStringList labels;
    if (document) {
        position->setText(QString("Step %1 of %2").arg(now.cursor).arg(now.count));
        goToSaved->setText(now.original && now.saved >= 0 ? "Go to original" : "Go to saved");
        goToSaved->setEnabled(now.saved >= 0 && now.saved != now.cursor);
        goToSaved->setToolTip(now.saved < 0 ? "No saved step is available in this history."
                                : now.saved == now.cursor ? "You’re already at this step."
                                : QString("Go to step %1. Later edits stay available in Redo.").arg(now.saved));
        labels.append("Start of history");
        labels += document->historyLabels();
    }
    while (list->count() > labels.size())
        delete list->takeItem(list->count() - 1);
    for (int i = 0; i < labels.size(); ++i) {
        const QString marker = i == now.saved ? (now.original ? "Original" : "Saved") : "";
        if (i == list->count())
            list->addItem(labels[i]);
        else if (list->item(i)->text() == labels[i] && i != shown.saved && i != now.saved)
            continue;
        auto item = list->item(i);
        item->setText(labels[i]);
        item->setData(Qt::UserRole, marker);
        auto description = QString("Step %1 · %2").arg(i).arg(labels[i]);
        if (!marker.isEmpty())
            description += " · " + marker;
        item->setData(Qt::AccessibleTextRole, description);
        item->setToolTip(description);
    }
    if (document && list->currentRow() != now.cursor)
        list->setCurrentRow(now.cursor);
    if (now.cursor != shown.cursor || now.count != shown.count)
        list->viewport()->update();
    shown = now;
    updating = false;
}
} // namespace nova
