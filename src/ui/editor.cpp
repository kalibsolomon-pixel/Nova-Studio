// SPDX-License-Identifier: GPL-3.0-or-later
// Window integration for the Phase 2-C3 editor: tool box, context options,
// colour/history docks, editing menus, clipboard, command palette and canvas
// context menu. Every action reaches pixels through DocumentSession commands.
#include "batchdialog.h"
#include "opdialog.h"
#include "panels.h"
#include "theme.h"
#include "window.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QtWidgets>

namespace nova {
void Window::configureCanvas(Canvas *canvas) {
    canvas->session = &session;
    canvas->transformLayers = [this] { return layersPanel->selectedLayers(); };
    canvas->error = [this](const QString &message) { statusBar()->showMessage(message, 5000); };
    canvas->contextMenu = [this](QPoint global) { canvasMenu(global); };
    ui::afterEvents(canvas, {QEvent::Wheel}, [this, canvas] {
        if (zoomLabel && current() == canvas)
            zoomLabel->setText(QString("%1%").arg(qRound(canvas->zoom * 100)));
    });
}
QMenu *Window::operationMenu(const QString &title, const QString &category) {
    auto menu = menuBar()->addMenu(title);
    menu->setObjectName("menu-" + category);
    for (const auto &info : ops::registry())
        if (info.category == category) {
            auto a = menu->addAction(info.name + "…");
            a->setObjectName("op-" + info.id);
            a->setStatusTip(info.description);
            connect(a, &QAction::triggered, this, [this, id = info.id] { openOperation({id}); });
        }
    return menu;
}
void Window::openOperation(const QStringList &ids, const QJsonObject &params) {
    auto canvas = current();
    if (!canvas) {
        statusBar()->showMessage("Open a texture first", 4000);
        return;
    }
    if (canvas->document->animated() && !ids.isEmpty() && ops::find(ids[0]) && ops::find(ids[0])->changesSize) {
        processAnimationFrames(ids[0]);
        return;
    }
    canvas->commitFloating();
    OperationDialog dialog(&session, canvas->document, canvas, &presets, colorPanel->activePalette(), ids,
                           [this] { return colorPanel->activePaletteText(); }, this);
    dialog.setSelectedLayers(layersPanel->selectedLayers(), layersPanel->selectedLayers().size()>1);
    if (!params.isEmpty()) {
        dialog.parameters()->setParams(params);
        emit dialog.parameters()->edited();
    }
    if (!project.isEmpty() && !collection.files.isEmpty())
        dialog.offerBatch();
    const auto action = dialog.exec();
    if (action == QDialog::Accepted)
        rememberEffect({dialog.parameters()->operation(), dialog.parameters()->params()});
    canvas->clearExternalPreview();
    refresh();
    if (action == OperationDialog::UseInBatch)
        batchDialog({dialog.parameters()->operation(), dialog.parameters()->params()});
}
void Window::rememberEffect(const ops::Spec &spec) {
    const auto op = ops::find(spec.id);
    if (!op)
        return;
    lastEffect = spec;
    if (auto a = findChild<QAction *>("repeatEffect")) {
        a->setText("Repeat " + op->name);
        a->setEnabled(true);
    }
    if (auto a = findChild<QAction *>("reopenEffect")) {
        a->setText(op->name + " Again…");
        a->setEnabled(true);
    }
}
void Window::repeatEffect() {
    const auto op = ops::find(lastEffect.id);
    if (!op)
        return;
    // Generators choose an output (new layer or replace) in their dialog; ask again.
    if (op->generator) {
        openOperation({lastEffect.id}, lastEffect.params);
        return;
    }
    documentOperation(lastEffect);
    statusBar()->showMessage("Applied " + op->name + " again", 3000);
}
void Window::documentOperation(const ops::Spec &spec) {
    auto canvas = current();
    if (!canvas)
        return;
    if (canvas->document->animated() && ops::find(spec.id) && ops::find(spec.id)->changesSize) {
        processAnimationFrames(spec.id);
        return;
    }
    canvas->commitFloating();
    QString error;
    if (!session.apply(canvas->document, canvas->document->activeLayer(), spec, &error))
        statusBar()->showMessage(error, 6000);
    refresh();
}
void Window::layerOperation(const ops::Spec &spec) { documentOperation(spec); }
void Window::copySelection(bool cut) {
    auto canvas = current();
    if (!canvas)
        return;
    canvas->commitFloating();
    auto doc = canvas->document;
    const auto pixels = doc->selectedPixels(doc->activeLayer());
    if (pixels.isNull())
        return;
    const QRect bounds = doc->hasSelection() ? ops::maskBounds(doc->selection()) : pixels.rect();
    if (bounds.isEmpty()) {
        statusBar()->showMessage("The selection contains no pixels to copy", 4000);
        return;
    }
    clip.image = pixels.copy(bounds);
    clip.origin = bounds.topLeft();
    // System clipboard receives PNG data with alpha; the internal copy keeps the origin.
    auto mime = new QMimeData;
    QByteArray png;
    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    clip.image.save(&buffer, "PNG");
    mime->setData("image/png", png);
    mime->setImageData(clip.image);
    QApplication::clipboard()->setMimeData(mime);
    clip.key = QApplication::clipboard()->image().cacheKey();
    if (cut) {
        QString error;
        if (!session.clear(doc, doc->activeLayer(), &error))
            statusBar()->showMessage(error, 5000);
    }
    statusBar()->showMessage(QString("%1 %2×%3 pixels").arg(cut ? "Cut" : "Copied").arg(clip.image.width()).arg(clip.image.height()), 3000);
}
void Window::paste(bool asLayer) {
    auto canvas = current();
    if (!canvas)
        return;
    canvas->commitFloating();
    QImage image = clip.image;
    QPoint origin = clip.origin;
    const auto mime = QApplication::clipboard()->mimeData();
    if (mime && mime->hasFormat("image/png")) {
        QImage system;
        system.loadFromData(mime->data("image/png"), "PNG");
        if (!system.isNull() && (clip.image.isNull() || system.convertToFormat(QImage::Format_RGBA8888) !=
                                                            clip.image.convertToFormat(QImage::Format_RGBA8888))) {
            image = system; // copied elsewhere: place at the top-left
            origin = {};
        }
    } else if (mime && mime->hasImage() && clip.image.isNull()) {
        image = qvariant_cast<QImage>(mime->imageData());
        origin = {};
    }
    if (image.isNull()) {
        statusBar()->showMessage("The clipboard has no image", 3000);
        return;
    }
    image = image.convertToFormat(QImage::Format_RGBA8888);
    auto doc = canvas->document;
    if (image.width() > doc->image.width() || image.height() > doc->image.height())
        statusBar()->showMessage("Pasted image is larger than the canvas; pixels outside are clipped on commit", 6000);
    origin.setX(std::clamp(origin.x(), 0, std::max(0, doc->image.width() - image.width())));
    origin.setY(std::clamp(origin.y(), 0, std::max(0, doc->image.height() - image.height())));
    if (asLayer) {
        QImage placed(doc->image.size(), QImage::Format_RGBA8888);
        placed.fill(Qt::transparent);
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                if (placed.rect().contains(origin + QPoint(x, y)))
                    placed.setPixel(origin + QPoint(x, y), image.pixel(x, y));
        QString error;
        if (!session.addLayer(doc, "Pasted", placed, {}, &error))
            statusBar()->showMessage(error, 5000);
        return;
    }
    toolState.setTool(Tool::Move);
    canvas->beginFloating(image, origin, {}, "Paste");
    statusBar()->showMessage("Drag or use arrow keys to place · Enter applies · Esc cancels", 6000);
}
void Window::duplicateSelection() {
    auto canvas = current();
    if (!canvas)
        return;
    canvas->commitFloating();
    auto doc = canvas->document;
    if (doc->hasSelection() && ops::maskEmpty(doc->selection())) {
        statusBar()->showMessage("The selection contains no pixels to duplicate", 4000);
        return;
    }
    QString error;
    if (!session.addLayer(doc, "Selection copy", doc->selectedPixels(doc->activeLayer()), {}, &error))
        statusBar()->showMessage(error, 5000);
}
void Window::batchDialog(const ops::Spec &initial) {
    if (project.isEmpty()) {
        statusBar()->showMessage("Open a resource pack to batch process its textures", 5000);
        return;
    }
    BatchContext context;
    context.root = project;
    context.files = collection.files;
    context.selected = nav.selected.endsWith(".png", Qt::CaseInsensitive) ? nav.selected : QString();
    context.directory = nav.directory;
    if (const auto op = ops::find(initial.id); op && current()) {
        const auto relative = QDir(project).relativeFilePath(current()->document->path);
        if (collection.records.contains(relative))
            context.directory = QFileInfo(relative).path();
        context.selected.clear();
    } else if (!nav.selected.isEmpty() && collection.directories.contains(nav.selected)) {
        context.directory = nav.selected;
    }
    context.query = nav.query;
    context.presets = &presets;
    context.palette = colorPanel->activePalette();
    context.paletteText = [this] { return colorPanel->activePaletteText(); };
    context.openDocuments = [this] {
        QStringList open;
        for (const auto &doc : session.all())
            if (doc->modified() || doc->exportModified())
                open << QFileInfo(doc->path).absoluteFilePath();
        return open;
    };
    BatchDialog dialog(context, this);
    if (const auto op = ops::find(initial.id))
        dialog.setPipeline({op->name, {initial}});
    connect(&dialog, &BatchDialog::finished, this, [this](const batch::Report &report) {
        statusBar()->showMessage(QString("Batch finished: %1 done, %2 failed").arg(report.done).arg(report.failed), 8000);
    });
    dialog.exec();
}
void Window::canvasMenu(QPoint global) {
    QMenu menu(this);
    for (const char *name : std::initializer_list<const char *>{"editUndo", "editRedo", nullptr, "editCut", "editCopy", "editPaste", "editPasteLayer",
                             nullptr, "selectAll", "selectNone", "selectInvert", nullptr, "editFill", "editClear",
                             "imageCropSelection", nullptr, "tool-transform"}) {
        if (!name) {
            menu.addSeparator();
            continue;
        }
        if (auto a = findChild<QAction *>(name))
            menu.addAction(a);
    }
    if (baseline.entry) { // baseline projects: put the current override back to vanilla
        updateBaselineActions();
        menu.addSeparator();
        menu.addAction(findChild<QAction *>("resetToVanillaCommand"));
    }
    menu.exec(global);
}
void Window::updateLayouts() {
    if (!layoutsMenu)
        return;
    layoutsMenu->clear();
    auto save = layoutsMenu->addAction("Save Layout As…");
    save->setObjectName("saveLayoutCommand");
    connect(save, &QAction::triggered, this, [this] {
        bool ok = false;
        const auto name = QInputDialog::getText(this, "Save workspace layout", "Layout name", QLineEdit::Normal, "My layout", &ok).trimmed();
        if (!ok || name.isEmpty())
            return;
        preferences.layouts.insert(name.left(64), currentLayout());
        persist();
        updateLayouts();
    });
    if (!preferences.layouts.isEmpty())
        layoutsMenu->addSeparator();
    for (auto it = preferences.layouts.begin(); it != preferences.layouts.end(); ++it) {
        auto sub = layoutsMenu->addMenu(it.key());
        sub->addAction("Apply", this, [this, name = it.key()] {
            if (!applyLayout(preferences.layouts.value(name)))
                statusBar()->showMessage("Layout could not be restored", 4000);
            keepOnScreen();
        });
        sub->addAction("Delete", this, [this, name = it.key()] {
            preferences.layouts.remove(name);
            persist();
            updateLayouts();
        });
    }
    layoutsMenu->addSeparator();
    layoutsMenu->addAction("Restore Default Layout", this, &Window::resetWorkspace);
}
void Window::editorRefresh() {
    auto canvas = current();
    if (historyPanel)
        historyPanel->setDocument(canvas ? canvas->document : nullptr);
    const bool open = canvas != nullptr;
    const bool selection = open && canvas->document->hasSelection();
    for (const char *name : {"editCut", "editCopy", "editClear", "selectNone", "selectInvert", "imageCropSelection",
                             "editDuplicateSelection"})
        if (auto a = findChild<QAction *>(name))
            a->setEnabled(selection || (open && (QString(name) == "editCopy" || QString(name) == "editCut")));
    for (const char *menuName : {"menu-Adjust", "menu-Filters", "menu-Transform", "menu-Image", "menu-Shading", "menu-Generate"})
        if (auto m = findChild<QMenu *>(menuName))
            m->setEnabled(open);
}
void Window::buildEditor(QMenu *view) {
    QElapsedTimer stage;
    stage.start();
    const auto dir = QFileInfo(settings.fileName()).absolutePath();
    palettes = PaletteStore(dir + "/palettes.json");
    presets = PresetStore(dir + "/presets.json");
    QString paletteError, presetError;
    palettes.load(&paletteError);
    presets.load(&presetError);
    if (!paletteError.isEmpty() || !presetError.isEmpty())
        statusBar()->showMessage((paletteError + " " + presetError).trimmed(), 8000);
    // Restore tool settings (colours, brushes, matching options).
    toolState.recent = preferences.recentColors;
    if (!preferences.toolState.isEmpty()) {
        const auto o = QJsonDocument::fromJson(preferences.toolState).object();
        if (o.value("schema").toInt() == 1) {
            toolState.foreground = ops::parseColor(o.value("foreground").toString("#FF828DFF"));
            toolState.background = ops::parseColor(o.value("background").toString("#FFFFFFFF"));
            toolState.tolerance = std::clamp(o.value("tolerance").toInt(), 0, 255);
            toolState.smoothShape = o.value("smooth_shapes").toBool(false);
            toolState.symmetry = ops::Symmetry(std::clamp(o.value("symmetry").toInt(), 0, 4));
            const auto brushes = o.value("brushes").toObject();
            for (const auto &info : toolInfos())
                if (brushes.contains(info.id))
                    toolState.applyBrushPreset(info.tool, brushes.value(info.id).toObject());
            toolState.symmetry = ops::Symmetry(std::clamp(o.value("symmetry").toInt(), 0, 4));
            toolState.smoothing = 0;
            // Later option values; each keeps its default when absent.
            toolState.lockAlpha = o.value("lock_alpha").toBool(false);
            toolState.paletteLock = o.value("palette_lock").toBool(false);
            toolState.wrap = o.value("wrap").toBool(false);
            toolState.pixelPerfect = o.value("pixel_perfect").toBool(false);
            toolState.metric = ops::Distance(std::clamp(o.value("metric").toInt(0), 0, int(ops::distanceNames().size()) - 1));
            toolState.includeAlpha = o.value("include_alpha").toBool(true);
            toolState.replaceTolerance = std::clamp(o.value("replace_tolerance").toInt(32), 0, 255);
            toolState.fillOpacity = std::clamp(o.value("fill_opacity").toInt(255), 0, 255);
            toolState.shape = ops::ShapeKind(std::clamp(o.value("shape").toInt(0), 0, int(ops::ShapeKind::Star)));
            toolState.filled = o.value("shape_filled").toBool(false);
            toolState.thickness = std::clamp(o.value("shape_thickness").toInt(1), 1, 64);
            if (const auto type = o.value("gradient_type").toString(); type == "Linear" || type == "Radial" || type == "Reflected")
                toolState.gradientType = type;
            toolState.gradientSteps = std::clamp(o.value("gradient_steps").toInt(0), 0, 64);
            toolState.gradientDither = o.value("gradient_dither").toBool(false);
        }
    }
    metrics.record("editor_settings_libraries", stage);
    stage.restart();
    toolBox = new ToolBox(&toolState, this);
    addToolBar(Qt::LeftToolBarArea, toolBox);
    connect(toolBox, &ToolBox::colorsRequested, this, [this] {
        colorsDock->show();
        colorsDock->raise();
    });
    // The active tool's hint stays in the status bar (temporary messages cover it briefly).
    auto toolHint = ui::hint({});
    toolHint->setObjectName("statusToolHint");
    // A wrapping label with an ignored width can reserve dozens of lines while
    // the window is being sized. The status bar should always stay one row tall.
    toolHint->setWordWrap(false);
    toolHint->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    statusBar()->addWidget(toolHint, 1);
    // The startup message can arrive before the status bar is shown, when Qt
    // doesn't yet see the hint as a visible widget to hide.
    connect(statusBar(), &QStatusBar::messageChanged, toolHint,
            [toolHint](const QString &message) { toolHint->setVisible(message.isEmpty()); });
    auto showToolHint = [toolHint](Tool t) {
        const auto &info = toolInfo(t);
        toolHint->setText(QString("%1 (%2) · %3").arg(info.name, info.shortcut, info.tip));
        toolHint->setToolTip(toolHint->text());
    };
    showToolHint(toolState.tool);
    connect(&toolState, &ToolState::toolChanged, toolHint, showToolHint);
    metrics.record("editor_toolbox", stage);
    stage.restart();
    addToolBarBreak(Qt::TopToolBarArea);
    toolOptions = new ToolOptionsBar(&toolState, this);
    connect(&toolState,&ToolState::shapeSettingsRequested,this,&Window::shapeParameters);
    layersPanel->transformSelected=[this]{openOperation({"offset","flip","rotate","scale_content","replace_color"});};
    addToolBar(Qt::TopToolBarArea, toolOptions);
    connect(toolOptions, &ToolOptionsBar::saveBrushPreset, this, [this] {
        bool ok = false;
        const auto name = QInputDialog::getText(this, "Save brush preset", "Preset name", QLineEdit::Normal,
                                                toolInfo(toolState.tool).name + " preset", &ok).trimmed();
        if (!ok || name.isEmpty())
            return;
        presets.put({"brush", name, {}, toolState.brushPreset(toolState.tool)});
        QString error;
        if (!presets.save(&error))
            statusBar()->showMessage(error, 6000);
    });
    connect(toolOptions, &ToolOptionsBar::loadBrushPreset, this, [this](const QString &name) {
        if (name.isEmpty()) {
            toolOptions->setProperty("brushPresetNames", presets.names("brush"));
            return;
        }
        if (auto p = presets.find("brush", name))
            toolState.applyBrushPreset(toolState.tool, p->data);
    });
    metrics.record("editor_options", stage);
    stage.restart();
    colorPanel = new ColorPanel(&toolState, &palettes);
    colorPanel->selectPalette(preferences.activePalette);
    colorPanel->currentImage = [this] { return current() ? current()->document->image : QImage(); };
    colorPanel->mapImage = [this](const QString &palette) {
        if (current())
            openOperation({"palette_map"});
        (void)palette;
    };
    colorPanel->replaceInImage = [this](QRgb from, QRgb to) {
        if (current())
            documentOperation({"replace_color", {{"from", ops::colorName(from)}, {"to", ops::colorName(to)},
                                                 {"tolerance", toolState.tolerance}, {"preserve_shading", false}}});
    };
    colorsDock = new QDockWidget("Colours", this);
    colorsDock->setObjectName("colors");
    auto colorScroll = new QScrollArea;
    colorScroll->setWidgetResizable(true);
    colorScroll->setFrameShape(QFrame::NoFrame);
    colorScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff); // content follows the dock width
    colorScroll->setWidget(colorPanel);
    ui::addScrollFade(colorScroll);
    colorsDock->setWidget(colorScroll);
    addDockWidget(Qt::RightDockWidgetArea, colorsDock);
    historyPanel = new HistoryPanel(&session);
    historyDock = new QDockWidget("History", this);
    historyDock->setObjectName("history");
    historyDock->setWidget(historyPanel);
    addDockWidget(Qt::RightDockWidgetArea, historyDock);
    // Right column: Colours | Inspector tabs above Layers | History tabs.
    tabifyDockWidget(inspectorDock, colorsDock);
    tabifyDockWidget(layersDock, historyDock);
    colorsDock->raise();
    layersDock->raise();
    connect(&toolState, &ToolState::changed, this, [this] {
        if (current())
            current()->update();
    });
    metrics.record("editor_docks", stage);
    stage.restart();
    // ---------------------------------------------------------------- Edit
    auto edit = menuBar()->addMenu("&Edit");
    edit->setObjectName("menu-Edit");
    auto add = [this](QMenu *menu, const QString &text, const char *name, const QString &shortcut, auto fn) {
        auto a = menu->addAction(text);
        a->setObjectName(name);
        if (!shortcut.isEmpty())
            a->setShortcut(QKeySequence(shortcut));
        connect(a, &QAction::triggered, this, fn);
        return a;
    };
    edit->addAction(findChild<QAction *>("editUndo"));
    edit->addAction(findChild<QAction *>("editRedo"));
    edit->addSeparator();
    add(edit, "Cut", "editCut", "Ctrl+X", [this] { copySelection(true); });
    add(edit, "Copy", "editCopy", "Ctrl+C", [this] { copySelection(false); });
    add(edit, "Paste", "editPaste", "Ctrl+V", [this] { paste(false); });
    add(edit, "Paste as New Layer", "editPasteLayer", "Ctrl+Shift+V", [this] { paste(true); });
    add(edit, "Duplicate Selection to Layer", "editDuplicateSelection", "Ctrl+J", [this] { duplicateSelection(); });
    edit->addSeparator();
    add(edit, "Fill with Foreground", "editFill", "Alt+Backspace", [this] {
        layerOperation({"fill", {{"color", ops::colorName(toolState.foreground)}}});
    });
    add(edit, "Clear", "editClear", "Delete", [this] {
        if (auto c = current()) {
            QString error;
            if (!session.clear(c->document, c->document->activeLayer(), &error))
                statusBar()->showMessage(error, 4000);
        }
    });
    add(edit, "Define Brush Stamp from Selection", "defineStamp", {}, [this] {
        auto c = current();
        if (!c)
            return;
        const auto doc = c->document;
        const auto pixels = doc->selectedPixels(doc->activeLayer());
        const QRect b = doc->hasSelection() ? ops::maskBounds(doc->selection()) : ops::alphaBounds(pixels, 0);
        if (b.isEmpty() || b.width() > ops::Brush::MaxSize || b.height() > ops::Brush::MaxSize) {
            statusBar()->showMessage("Select 1–256 visible pixels to use as a stamp", 5000);
            return;
        }
        for (auto t : {Tool::Pencil, Tool::Brush, Tool::Eraser}) {
            auto &brush = toolState.brush(t);
            brush.stamp = pixels.copy(b);
        }
        auto &brush = toolState.brush(Tool::Brush);
        brush.shape = ops::BrushShape::Custom;
        brush.sourceColors = true;
        toolState.setTool(Tool::Brush);
        toolState.touch();
        statusBar()->showMessage(QString("Brush stamp defined (%1×%2); choose “Custom stamp” on any brush").arg(b.width()).arg(b.height()), 6000);
    });
    // Every tool, grouped as on the tool strip, so the palette can find them.
    auto toolMenu = edit->addMenu("&Tool");
    toolMenu->setObjectName("toolMenu");
    QString lastGroup;
    for (const auto &info : toolInfos()) {
        if (!lastGroup.isEmpty() && lastGroup != info.group)
            toolMenu->addSeparator();
        lastGroup = info.group;
        toolMenu->addAction(toolBox->actionFor(info.tool));
    }
    edit->addSeparator();
    add(edit,"Original Stamp Library…","stampLibrary",{},[this]{stampLibrary();});
    add(edit,"Numeric Shape / Presets…","numericShape",{},[this]{shapeParameters();});
    edit->addSeparator();
    add(edit, "Swap Colours", "swapColors", "X", [this] { toolState.swapColors(); });
    add(edit, "Default Colours", "defaultColors", "D", [this] { toolState.resetColors(); });
    // [ and ] change the active tool's main size: brush size (in steps that grow with the
    // brush), shape outline thickness, or the colour tolerance of fills and colour selections.
    auto resize = [this](int direction) {
        const Tool t = toolState.tool;
        QString shown;
        if (t == Tool::Shape) {
            toolState.thickness = std::clamp(toolState.thickness + direction, 1, 64);
            shown = QString("Outline thickness %1 px").arg(toolState.thickness);
        } else if (t == Tool::Fill || t == Tool::MagicWand || t == Tool::ColorRange) {
            toolState.tolerance = std::clamp(toolState.tolerance + 8 * direction, 0, 255);
            shown = QString("Tolerance %1").arg(toolState.tolerance);
        } else {
            auto &b = toolState.brush(t);
            const int step = std::max(1, (direction > 0 ? b.size : b.size - 1) / 8);
            b.size = std::clamp(b.size + direction * step, 1, ops::Brush::MaxSize);
            shown = QString("Brush size %1 px").arg(b.size);
        }
        toolState.touch();
        statusBar()->showMessage(shown, 1500);
    };
    add(edit, "Decrease Brush Size", "brushSmaller", "[", [resize] { resize(-1); })
        ->setStatusTip("Smaller brush, thinner shape outline, or lower fill/selection tolerance");
    add(edit, "Increase Brush Size", "brushLarger", "]", [resize] { resize(1); })
        ->setStatusTip("Larger brush, thicker shape outline, or higher fill/selection tolerance");
    // 1–9 and 0 set the active tool's opacity to 10–100%, as in other painting tools.
    auto opacityMenu = edit->addMenu("Tool &Opacity");
    opacityMenu->setObjectName("toolOpacityMenu");
    for (int k = 1; k <= 10; ++k) {
        auto a = add(opacityMenu, QString("%1%").arg(k * 10), QString("toolOpacity%1").arg(k * 10).toLatin1().constData(),
                     QString::number(k % 10), [this, k] {
                         const int value = k == 10 ? 255 : (k * 255 + 5) / 10;
                         const Tool t = toolState.tool;
                         if (t == Tool::Fill || t == Tool::Gradient)
                             toolState.fillOpacity = value;
                         else if (t == Tool::Shape)
                             toolState.shapeOpacity = value;
                         else if (isPaintTool(t) || t == Tool::Line)
                             toolState.brush(t).opacity = value;
                         else
                             return;
                         toolState.touch();
                         statusBar()->showMessage(QString("%1 opacity %2%").arg(toolInfo(t).name).arg(k * 10), 1500);
                     });
        // Digits act only in the document area, so they still type into fields and lists.
        a->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        tabs->addAction(a);
    }
    for (auto shortcutAction : edit->actions())
        if (shortcutAction->shortcut().count() && shortcutAction->shortcut()[0].keyboardModifiers() == Qt::NoModifier)
            shortcutAction->setShortcutContext(Qt::WindowShortcut);
    // Pixel-destroying keys act only while the document area has focus, so
    // Delete in the asset tree, layer list or a panel never clears pixels.
    for (const char *name : {"editClear", "editFill"})
        if (auto a = findChild<QAction *>(name)) {
            a->setShortcutContext(Qt::WidgetWithChildrenShortcut);
            tabs->addAction(a);
        }
    // ---------------------------------------------------------------- Select
    auto select = menuBar()->addMenu("&Select");
    select->setObjectName("menu-Select");
    auto selection = [this](DocumentSession::SelectionCommand c) {
        if (auto canvas = current()) {
            canvas->commitFloating();
            session.selection(canvas->document, c);
        }
    };
    add(select, "Select All", "selectAll", "Ctrl+A", [=] { selection(DocumentSession::SelectionCommand::All); });
    add(select, "Deselect", "selectNone", "Ctrl+D", [=] { selection(DocumentSession::SelectionCommand::None); });
    add(select, "Invert Selection", "selectInvert", "Ctrl+Shift+I", [=] { selection(DocumentSession::SelectionCommand::Invert); });
    select->addSeparator();
    for (auto t : {Tool::RectSelect, Tool::EllipseSelect, Tool::Lasso, Tool::PolygonLasso, Tool::MagicWand, Tool::ColorRange})
        select->addAction(toolBox->actionFor(t));
    // ---------------------------------------------------------------- Image
    auto image = menuBar()->addMenu("&Image");
    image->setObjectName("menu-Image");
    add(image, "Flip Image Horizontally", "imageFlipH", {}, [this] { documentOperation({"image_flip", {}}); });
    add(image, "Flip Image Vertically", "imageFlipV", {}, [this] { documentOperation({"image_flip", {{"direction", "Vertical"}}}); });
    add(image, "Rotate 90° Clockwise", "imageRotateCW", {}, [this] { documentOperation({"image_rotate", {}}); });
    add(image, "Rotate 180°", "imageRotate180", {}, [this] { documentOperation({"image_rotate", {{"turns", "180°"}}}); });
    add(image, "Rotate 90° Counter-clockwise", "imageRotateCCW", {}, [this] {
        documentOperation({"image_rotate", {{"turns", "90° counter-clockwise"}}});
    });
    image->addSeparator();
    add(image, "Resize Image…", "imageResize", "Ctrl+Alt+I", [this] { openOperation({"resize_image"}); });
    add(image, "Resize Canvas…", "imageCanvas", "Ctrl+Alt+C", [this] { openOperation({"resize_canvas"}); });
    add(image, "Crop to Selection", "imageCropSelection", {}, [this] {
        if (auto c = current(); c && c->document->hasSelection()) {
            const auto b = ops::maskBounds(c->document->selection());
            documentOperation({"crop", {{"x", b.x()}, {"y", b.y()}, {"width", b.width()}, {"height", b.height()}}});
        }
    });
    add(image, "Crop…", "imageCrop", {}, [this] { openOperation({"crop"}); });
    add(image, "Trim Transparent Borders", "imageTrim", {}, [this] { documentOperation({"trim", {}}); });
    add(image, "Flatten Image", "imageFlatten", {}, [this] {
        if (auto c = current()) {
            QString error;
            if (!session.flatten(c->document, &error))
                statusBar()->showMessage(error, 4000);
        }
    });
    image->addSeparator();
    add(image, "Tile Preview && Seam Check…", "imageTilePreview", {}, [this] {
        if (current())
            showTilePreview(this, current()->document->image);
    });
    // ---------------------------------------------------------------- Layer
    // Layer commands (formerly only panel buttons) followed by layer transforms.
    auto transform = menuBar()->addMenu("&Layer");
    transform->setObjectName("menu-Transform");
    layersPanel->populateMenu(transform, layersDock);
    add(transform, "Flip Layer Horizontally", "layerFlipH", {}, [this] { layerOperation({"flip", {}}); });
    add(transform, "Flip Layer Vertically", "layerFlipV", {}, [this] { layerOperation({"flip", {{"direction", "Vertical"}}}); });
    add(transform, "Rotate Layer 90° Clockwise", "layerRotate90", {}, [this] { layerOperation({"rotate", {{"angle", 90.0}}}); });
    add(transform, "Rotate Layer 180°", "layerRotate180", {}, [this] { layerOperation({"rotate", {{"angle", 180.0}}}); });
    add(transform, "Rotate Layer…", "layerRotate", {}, [this] { openOperation({"rotate"}); });
    add(transform, "Scale Content…", "layerScale", {}, [this] { openOperation({"scale_content"}); });
    add(transform, "Offset / Wrap…", "layerOffset", {}, [this] { openOperation({"offset"}); });
    add(transform, "Centre Content", "layerCentre", {}, [this] { layerOperation({"align_content", {}}); });
    add(transform, "Align Content…", "layerAlign", {}, [this] { openOperation({"align_content"}); });
    transform->addSeparator();
    transform->addAction(toolBox->actionFor(Tool::Move));
    transform->addAction(toolBox->actionFor(Tool::Transform));
    transform->addSeparator();
    add(transform, "Merge Layer Down", "layerMergeDown", "Ctrl+E", [this] {
        if (auto c = current()) {
            QString error;
            if (!session.mergeDown(c->document, c->document->activeLayer(), &error))
                statusBar()->showMessage(error, 4000);
        }
    });
    if (auto flatten = findChild<QAction *>("imageFlatten"))
        transform->addAction(flatten);
    // ---------------------------------------------------------------- operation menus
    auto adjust = operationMenu("&Adjust", "Adjust");
    auto filters = operationMenu("&Filters", "Filters");
    auto shading = operationMenu("&Shading", "Shading");
    shading->addSeparator();
    for (const auto &preset : ops::builtInPresets())
        if (preset.operation == "directional_shading") {
            auto a = shading->addAction(preset.name + " preset…");
            a->setObjectName("shadingPreset-" + preset.name);
            connect(a, &QAction::triggered, this, [this, preset] {
                openOperation({"directional_shading"}, preset.params);
            });
        }
    auto generate = operationMenu("&Generate", "Generate");
    // Batch processing lives in the Resources menu (organizeMenus places it).
    auto batchAction = new QAction("Batch Process Textures…", this);
    batchAction->setObjectName("batchProcessorCommand");
    batchAction->setShortcut(QKeySequence("Ctrl+Alt+B"));
    addAction(batchAction);
    connect(batchAction, &QAction::triggered, this, [this] { batchDialog(); });
    generate->addSeparator();
    add(generate, "All Generators…", "generatorBrowser", {}, [this] {
        QStringList ids;
        for (const auto &info : ops::registry())
            if (info.generator)
                ids.append(info.id);
        openOperation(ids);
    });
    // One Effects menu groups the four operation families (menu bar and fx button).
    effectsMenu = menuBar()->addMenu("Effe&cts");
    effectsMenu->setObjectName("menu-Effects");
    auto repeat = add(effectsMenu, "Repeat Last Effect", "repeatEffect", "Ctrl+F", [this] { repeatEffect(); });
    repeat->setStatusTip("Apply the last effect again with the same settings");
    repeat->setEnabled(false);
    auto reopen = add(effectsMenu, "Last Effect Again…", "reopenEffect", "Ctrl+Alt+F",
                      [this] { openOperation({lastEffect.id}, lastEffect.params); });
    reopen->setStatusTip("Open the last effect with its settings to adjust them");
    reopen->setEnabled(false);
    effectsMenu->addSeparator();
    for (auto m : {adjust, filters, shading, generate}) {
        menuBar()->removeAction(m->menuAction());
        effectsMenu->addMenu(m);
    }
    toolBox->effectsButton->setMenu(effectsMenu);
    Q_UNUSED(view); // panel toggles are arranged by buildWorkspaceMenu()
    metrics.record("editor_menus_icons", stage);
}
} // namespace nova
