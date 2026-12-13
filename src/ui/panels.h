// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "palette.h"
#include "session.h"
#include "tools.h"
#include <QWidget>
#include <functional>

class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSpinBox;
class QStackedLayout;
class QSlider;
class QToolButton;
namespace nova {
class SwatchGrid;
// Unified colour panel: FG/BG, HSV/HSL/RGB/hex/alpha, recent colours and the
// persistent palette library (create/rename/delete/import/export/extract/sort).
class ColorPanel : public QWidget {
    Q_OBJECT
    ToolState *state;
    PaletteStore *store;
    QToolButton *fg, *bg;
    QComboBox *model, *paletteBox;
    QSpinBox *channel[3], *rgb[3], *alpha;
    QSlider *slider[3];
    QLineEdit *hex;
    SwatchGrid *recent, *grid;
    QToolButton *saveRecent;
    QLabel *recentHint, *paletteHint;
    bool updating = false;
    void pull();
    void push(QRgb c);
    void rebuildPalettes(const QString &select = {});
    void rebuildRecent();
    Palette *editable();
    bool persist(PaletteStore &next, QString selected = {});
    void replaceActive(Palette palette);

  public:
    ColorPanel(ToolState *state, PaletteStore *store, QWidget *parent = nullptr);
    std::function<QImage()> currentImage;                  // for "Extract from image"
    std::function<void(const QString &palette)> mapImage;  // "Map image to palette"
    std::function<void(QRgb from, QRgb to)> replaceInImage; // "Replace colour in image"
    QString activePaletteName() const;
    std::vector<QRgb> activePalette() const;
    QString activePaletteText() const;
    void selectPalette(const QString &name);
    bool createPalette(const QString &name, const std::vector<QRgb> &colors);
};
class HistoryPanel : public QWidget {
    DocumentSession *session;
    std::shared_ptr<Document> document;
    QListWidget *list;
    QLabel *position;
    QStackedLayout *pages;
    QPushButton *goToSaved;
    bool updating = false;
    // What the list last showed: refresh() is a no-op while none of it changed.
    struct Shown {
        QUuid instance;
        quint64 serial = 0;
        int count = -1, cursor = -1;
        int saved = -1;
        bool original = false;
        bool operator==(const Shown &) const = default;
    };
    Shown shown;

  public:
    explicit HistoryPanel(DocumentSession *session, QWidget *parent = nullptr);
    void setDocument(const std::shared_ptr<Document> &doc);
    void refresh();
};
} // namespace nova
