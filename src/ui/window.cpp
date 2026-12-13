// SPDX-License-Identifier: GPL-3.0-or-later
#include "window.h"
#include "changeset.h"
#include "workspace_layout.h"
#include "service.h"
#include "agent_tasks.h"
#include "branding.h"
#include "fabric_testing.h"
#include "modelpanel.h"
#include "panels.h"
#include "project.h"
#include "projectdialogs.h"
#include "resourcetools.h"
#include "search.h"
#include "animation_export.h"
#include "theme.h"
#include "timeline.h"
#include <QFutureWatcher>
#include <QtConcurrent>
#include <QtWidgets>
#include <algorithm>
namespace nova {
namespace {
// Walk the filtered view in display order. Only visit the branches between
// two hits, so a broad search doesn't build another list of every file.
QModelIndex adjacentMatch(const QAbstractItemModel *model, QModelIndex current = {}, int step = 1) {
    if (step < 0 || !model->rowCount(current)) {
        while (current.isValid()) {
            const auto sibling = current.siblingAtRow(current.row() + step);
            if (sibling.isValid()) {
                current = sibling;
                break;
            }
            current = current.parent();
        }
    }
    while (const auto count = model->rowCount(current))
        current = model->index(step > 0 ? 0 : count - 1, 0, current);
    return current;
}

QAction *linkTextureAction(QMenu &menu, const QString &path, const Index &pack) {
    if (!pack.records.contains(path) || mc::Location::fromAsset(path, "textures").isEmpty())
        return nullptr;
    auto action = menu.addAction("Create Set from Texture…");
    action->setObjectName("linkSelectedTexture");
    action->setStatusTip("Create a block or item model and its definition using this texture.");
    return action;
}

void addPathActions(QMenu &menu, QStatusBar *status, const QString &path, bool folder = false) {
    auto copy = [&](const QString &label, const QString &value) {
        auto action = menu.addAction(label, status, [status, value] {
            QApplication::clipboard()->setText(value);
            status->showMessage("Copied " + value, 3000);
        });
        action->setStatusTip(value);
        return action;
    };
    const bool absolute = QDir::isAbsolutePath(path);
    copy(absolute ? "Copy full path" : "Copy relative path", path);
    if (!folder && !absolute) {
        const auto id = minecraftIdFor(path);
        if (!id.isEmpty())
            copy("Copy Minecraft ID", id)->setObjectName("copyMinecraftId");
    }
}

// Long asset names shorten their stem and keep the whole extension chain, so siblings
// such as "material_a.png" and "material_a.png.mcmeta" stay distinguishable.
class AssetNameDelegate : public QStyledItemDelegate {
  public:
    using QStyledItemDelegate::QStyledItemDelegate;

  protected:
    void initStyleOption(QStyleOptionViewItem *option, const QModelIndex &index) const override {
        QStyledItemDelegate::initStyleOption(option, index);
        // Asset thumbnails retain their document colours when selected.
        if (!option->icon.isNull())
            option->icon.addPixmap(option->icon.pixmap(option->decorationSize, QIcon::Normal), QIcon::Selected);
        const auto &metrics = option->fontMetrics;
        const int room = option->rect.width() - option->decorationSize.width() - 4 * ui::SpaceS;
        if (room <= 0 || metrics.horizontalAdvance(option->text) <= room)
            return;
        const int dot = option->text.indexOf('.', 1);
        if (dot < 0)
            return;
        const auto suffix = option->text.mid(dot);
        const int stemRoom = room - metrics.horizontalAdvance(suffix);
        if (stemRoom < 3 * metrics.horizontalAdvance(QChar(0x2026)))
            return; // too narrow: the view's own elision takes over
        option->text = metrics.elidedText(option->text.left(dot), Qt::ElideRight, stemRoom) + suffix;
    }
};
class ModelTab : public QWidget {
  public:
    explicit ModelTab(std::shared_ptr<mc::ModelEdit> document) : doc(std::move(document)) {
        setObjectName("modelDocumentTab");
        auto layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
    }
    std::shared_ptr<mc::ModelEdit> doc;
    int face = -1;
};

class EditorTabs : public QTabWidget {
    QScrollArea *welcome;
    QLabel *logo = nullptr;
    QVBoxLayout *welcomeLayout = nullptr;
    QBoxLayout *welcomeActions = nullptr;
    QBoxLayout *welcomeKeys = nullptr;
    QWidget *recentSection = nullptr;
    QMenu *recentMenu = nullptr;
    QListWidget *recentPacks = nullptr;
    QPushButton *gettingStarted = nullptr;
    bool recentRefreshQueued = false;
    void rebuildRecent() {
        recentRefreshQueued = false;
        recentPacks->clear();
        for (auto action : recentMenu->actions()) {
            const auto path = action->property("recentPackPath").toString();
            if (!path.isEmpty() && recentPacks->count() < 4)
                addRecentPack(recentPacks, path);
        }
        const int count = recentPacks->count();
        recentSection->setVisible(count > 0);
        gettingStarted->setVisible(count == 0);
        recentPacks->setFixedHeight(count * (2 * recentPacks->fontMetrics().lineSpacing() + 2 * ui::SpaceL + 2 * ui::SpaceXS));
    }
    void resizeEvent(QResizeEvent *event) override {
        QTabWidget::resizeEvent(event);
        welcome->setGeometry(rect());
        if (logo)
            logo->setVisible(welcome->height() >= 320);
        // Narrow centre areas stack the actions instead of scrolling sideways.
        const bool narrow = welcome->width() < 400;
        welcomeActions->setDirection(narrow ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
        welcomeKeys->setDirection(welcome->width() < 600 ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
        // Shortcut hints are secondary: very narrow areas drop them rather than scroll.
        welcomeKeys->parentWidget()->setVisible(welcome->width() >= 320);
        const int margin = narrow ? ui::SpaceL : ui::Space3XL;
        welcomeLayout->setContentsMargins(margin, margin, margin, margin);
        if (recentSection)
            recentSection->setFixedWidth(std::min(520, std::max(1, welcome->width() - 2 * margin - ui::ScrollBarWidth)));
    }
    // Quiet, theme-aware close buttons replace the style's red close glyph.
    void tabInserted(int index) override {
        QTabWidget::tabInserted(index);
        auto close = ui::iconButton("close", "Close document (Ctrl+W)");
        close->setObjectName("documentTabClose");
        close->setIconSize({14, 14});
        close->setFixedSize(20, 20);
        close->setFocusPolicy(Qt::NoFocus);
        auto previous = tabBar()->tabButton(index, QTabBar::RightSide);
        tabBar()->setTabButton(index, QTabBar::RightSide, close);
        if (previous)
            previous->deleteLater();
        connect(close, &QToolButton::clicked, this, [this, close] {
            for (int i = 0; i < count(); ++i)
                if (tabBar()->tabButton(i, QTabBar::RightSide) == close)
                    emit tabCloseRequested(i);
        });
        if (titlesChanged)
            titlesChanged();
    }
    void tabRemoved(int index) override {
        QTabWidget::tabRemoved(index);
        if (titlesChanged)
            titlesChanged();
    }
    bool eventFilter(QObject *object, QEvent *event) override {
        if (object == recentMenu && (event->type() == QEvent::ActionAdded || event->type() == QEvent::ActionRemoved ||
                                     event->type() == QEvent::ActionChanged) && !recentRefreshQueued) {
            recentRefreshQueued = true;
            QTimer::singleShot(0, this, [this] { rebuildRecent(); });
        }
        // Middle-click closes a document tab, as in browsers and most editors.
        if (object == tabBar() && event->type() == QEvent::MouseButtonRelease) {
            auto mouse = static_cast<QMouseEvent *>(event);
            if (mouse->button() == Qt::MiddleButton) {
                const int i = tabBar()->tabAt(mouse->position().toPoint());
                if (i >= 0)
                    emit tabCloseRequested(i);
                return true;
            }
        }
        return QTabWidget::eventFilter(object, event);
    }

  public:
    std::function<void()> titlesChanged;
    EditorTabs(QAction *create, QAction *open, QAction *manage, QMenu *recent) {
        tabBar()->setObjectName("documentTabs");
        tabBar()->installEventFilter(this);
        tabBar()->setElideMode(Qt::ElideMiddle);
        tabBar()->setExpanding(false);
        welcome = new QScrollArea(this);
        welcome->setObjectName("welcomeActions");
        welcome->setFrameShape(QFrame::NoFrame);
        welcome->setWidgetResizable(true);
        welcome->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        auto body = new QWidget;
        welcome->setWidget(body);
        auto layout = welcomeLayout = new QVBoxLayout(body);
        layout->setContentsMargins(ui::Space3XL, ui::Space3XL, ui::Space3XL, ui::Space3XL);
        layout->setSpacing(0);
        layout->addStretch(3);
        logo = new QLabel;
        logo->setObjectName("welcomeLogo");
        logo->setPixmap(logoIcon().pixmap(QSize(72, 72), devicePixelRatioF()));
        logo->setAlignment(Qt::AlignCenter);
        logo->setAccessibleName("Nova Studio logo");
        layout->addWidget(logo);
        layout->addSpacing(ui::Space2XL);
        auto title = new QLabel("Nova Studio");
        title->setObjectName("welcomeTitle");
        title->setProperty("role", "display");
        title->setAlignment(Qt::AlignCenter);
        title->setWordWrap(true);
        layout->addWidget(title);
        layout->addSpacing(ui::SpaceS);
        auto caption = new QLabel("Create and edit Minecraft Java Edition resource packs");
        caption->setProperty("role", "hint");
        caption->setAlignment(Qt::AlignCenter);
        caption->setWordWrap(true);
        layout->addWidget(caption);
        layout->addSpacing(ui::Space3XL);
        auto actions = welcomeActions = new QBoxLayout(QBoxLayout::LeftToRight);
        actions->setSpacing(ui::SpaceL);
        actions->addStretch();
        for (auto action : {create, open}) {
            auto button = new QPushButton(action == create ? "Create pack…" : "Open pack…");
            button->setToolTip(action->text());
            button->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
            button->setMinimumWidth(136);
            button->setObjectName(action == create ? "welcomeCreate" : "welcomeOpen");
            if (action == create)
                ui::setPrimary(button);
            actions->addWidget(button, 0, Qt::AlignHCenter);
            connect(button, &QPushButton::clicked, action, &QAction::trigger);
        }
        actions->addStretch();
        layout->addLayout(actions);
        layout->addSpacing(ui::Space3XL);
        recentSection = new QWidget;
        recentSection->setMaximumWidth(520);
        recentSection->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        auto recentLayout = new QVBoxLayout(recentSection);
        recentLayout->setContentsMargins(0, 0, 0, 0);
        recentLayout->setSpacing(ui::SpaceS);
        auto recentHeader = new QHBoxLayout;
        auto recentTitle = new QLabel("Recent packs");
        recentTitle->setFont(ui::font(ui::Type::Strong));
        recentHeader->addWidget(recentTitle);
        recentHeader->addStretch();
        auto allRecent = new QPushButton("View all…");
        allRecent->setProperty("role", "link");
        allRecent->setToolTip("Open, locate or remove recent packs");
        connect(allRecent, &QPushButton::clicked, manage, &QAction::trigger);
        allRecent->setObjectName("welcomeRecent");
        recentHeader->addWidget(allRecent);
        recentLayout->addLayout(recentHeader);
        recentPacks = recentPackList();
        recentPacks->setObjectName("welcomeRecentPacks");
        recentPacks->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        recentLayout->addWidget(recentPacks);
        layout->addWidget(recentSection, 0, Qt::AlignHCenter);
        gettingStarted = new QPushButton("Getting started");
        gettingStarted->setObjectName("welcomeGettingStarted");
        gettingStarted->setProperty("role", "link");
        gettingStarted->setToolTip("Learn how to create, edit and check a pack (F1)");
        layout->addWidget(gettingStarted, 0, Qt::AlignHCenter);
        recentMenu = recent;
        recent->installEventFilter(this);
        connect(recentPacks, &QListWidget::itemActivated, this, [this](QListWidgetItem *item) {
            for (auto action : recentMenu->actions())
                if (action->property("recentPackPath") == item->data(Qt::UserRole)) {
                    action->trigger();
                    break;
                }
        });
        rebuildRecent();
        layout->addSpacing(ui::Space2XL);
        // Shortcut hints as keycaps, matching the command palette.
        auto keys = new QWidget;
        keys->setObjectName("welcomeShortcuts");
        keys->setMaximumWidth(640);
        // Each hint is one group; narrow areas stack the groups instead of scrolling.
        auto keyRow = welcomeKeys = new QBoxLayout(QBoxLayout::LeftToRight, keys);
        keyRow->setContentsMargins(0, 0, 0, 0);
        keyRow->setSpacing(ui::Space3XL);
        const std::pair<QStringList, const char *> hints[] = {
            {{"Ctrl", "N"}, "New pack"}, {{"Ctrl", "Shift", "O"}, "Open pack"}, {{"Ctrl", "K"}, "Search"}};
        for (const auto &[combo, what] : hints) {
            auto group = new QWidget;
            auto groupRow = new QHBoxLayout(group);
            groupRow->setContentsMargins(0, 0, 0, 0);
            groupRow->setSpacing(ui::SpaceS);
            for (const auto &key : combo) {
                auto cap = new QLabel(key);
                cap->setProperty("role", "keycap");
                groupRow->addWidget(cap);
            }
            auto label = new QLabel(what);
            label->setProperty("role", "hint");
            groupRow->addSpacing(ui::SpaceS);
            groupRow->addWidget(label);
            keyRow->addWidget(group, 0, Qt::AlignHCenter);
        }
        layout->addWidget(keys, 0, Qt::AlignHCenter);
        layout->addStretch(4);
        connect(this, &QTabWidget::currentChanged, this,
                [this] { welcome->setVisible(count() == 0); });
    }
};
// Only duplicate filenames need context. Trim shared folders at both ends,
// so two matching texture paths in different namespaces just show the namespace.
QStringList distinctFolders(const QStringList &paths) {
    if (paths.isEmpty())
        return {};
    QList<QStringList> folders;
    for (const auto &path : paths)
        folders.append(QFileInfo(path).path().split('/'));
    for (bool front : {true, false}) {
        const auto end = [front](const QStringList &parts) -> const QString & {
            return front ? parts.first() : parts.last();
        };
        while (std::all_of(folders.cbegin(), folders.cend(), [&](const QStringList &parts) {
            return parts.size() > 1 && end(parts) == end(folders.first());
        })) {
            for (auto &parts : folders)
                parts.removeAt(front ? 0 : parts.size() - 1);
        }
    }
    QStringList result;
    for (const auto &parts : std::as_const(folders))
        result << parts.join('/');
    return result;
}
QString documentTabText(QWidget *page, const QString &path, bool dirty) {
    auto title = QFileInfo(path).fileName();
    const auto folder = page->property("tabFolder").toString();
    if (!folder.isEmpty())
        title += " · " + folder;
    return title.replace('&', "&&") + (dirty ? "  ●" : "");
}
} // namespace

Window::Window(QString p, QString output, QElapsedTimer time)
    : project(p.isEmpty() ? QString() : QDir(p).absolutePath()), telemetry(std::move(output)),
      started(time) {
    ui::prepareApplication();
    QElapsedTimer setup;
    setup.start();
    metrics.samples["application_init"].append(qApp->property("applicationInitMs").toDouble());
    fresh = qApp->arguments().contains("--fresh-layout");
    settings = Settings(qApp->property("settingsFile").toString());
    preferences = settings.load();
    recovery = std::make_unique<RecoveryStore>(QFileInfo(settings.fileName()).absolutePath() +
                                               "/recovery");
    ioPool.setMaxThreadCount(1);
    metrics.record("settings_load", setup);
    setup.restart();
    dark = preferences.dark;
    nav.grid = preferences.gridMode;
    if (!fresh && preferences.projectPath == project) {
        nav.directory = preferences.directory;
        nav.selected = preferences.selected;
        nav.query = preferences.query;
    }
    thumbSize = preferences.thumbnailSize;
    setWindowTitle("Nova Studio");
    setWindowIcon(applicationIcon());
    if (!project.isEmpty()) {
        auto detected = Project::inspect(project);
        setWindowTitle("Nova Studio · " + detected.name +
                       (detected.kind == Project::Kind::ResourcePack ? " · Resource Pack"
                                                                     : " · Folder / needs review"));
    }
    setObjectName("novaWorkspace");
    connect(&session, &DocumentSession::changed, this, [this](QUuid id) {
        // A brush drag reports every pointer event. The first event of a stroke (and any event
        // that is not an open stroke on the current document: finish, undo, auto-split commit)
        // refreshes everything; the events in between only need the canvas and cube texture.
        auto active = current();
        if (active && active->document->id() == id && active->document->strokeOpen() &&
            strokeRefreshDocument == id) {
            cube->setDocument(active->document);
            active->update();
        } else {
            strokeRefreshDocument = active && active->document->id() == id && active->document->strokeOpen()
                                        ? id
                                        : QUuid{};
            refresh();
        }
        for (int i = 0; i < tabs->count(); ++i) {
            auto canvas = dynamic_cast<Canvas *>(tabs->widget(i));
            if (!canvas)
                continue;
            const auto &doc = canvas->document;
            if (canvas == current() || doc->id() != id)
                continue;
            tabs->setTabText(i, documentTabText(canvas, doc->path, tabDirty(canvas)));
            canvas->update();
        }
    });
    connect(&session, &DocumentSession::closed, this, [this] { updateUnsavedStatus(); });
    resize(1280, 820);
    setMinimumSize(800, 550);
    setDockNestingEnabled(true);
    setDockOptions(AnimatedDocks | AllowNestedDocks | AllowTabbedDocks);
    setAnimated(false);
    // One application bar: identity, document commands, project location and
    // workspace controls (filled by buildAppBar() once every action exists).
    appBar = addToolBar("Application Bar");
    appBar->setObjectName("commands");
    appBar->setMovable(false);
    appBar->setIconSize({ui::IconSize, ui::IconSize});
    auto brand = new QWidget;
    auto brandLayout = new QHBoxLayout(brand);
    brandLayout->setContentsMargins(6, 0, 10, 0);
    brandLayout->setSpacing(6);
    auto logo = new QLabel;
    logo->setObjectName("toolbarLogo");
    logo->setPixmap(logoIcon().pixmap(QSize(22, 22), devicePixelRatioF()));
    logo->setAccessibleName("Nova Studio logo");
    brandLayout->addWidget(logo);
    auto brandName = new QLabel("Nova Studio");
    brandName->setProperty("role", "strong");
    brandLayout->addWidget(brandName);
    appBar->addWidget(brand);
    // Undo / Redo exist once: the application bar and Edit menu share them.
    auto undoAction = new QAction("Undo", this);
    undoAction->setObjectName("editUndo");
    // Explicit Ctrl+Z: the Windows standard binding also includes Alt+Backspace,
    // which Nova assigns to Fill with Foreground.
    undoAction->setShortcut(QKeySequence("Ctrl+Z"));
    undoAction->setToolTip("Undo (Ctrl+Z)");
    undoAction->setProperty("novaIcon", "undo");
    connect(undoAction, &QAction::triggered, this, [this] { action("undo"); });
    auto redoAction = new QAction("Redo", this);
    redoAction->setObjectName("editRedo");
    redoAction->setShortcuts({QKeySequence("Ctrl+Y"), QKeySequence("Ctrl+Shift+Z")});
    redoAction->setToolTip("Redo (Ctrl+Y)");
    redoAction->setProperty("novaIcon", "redo");
    connect(redoAction, &QAction::triggered, this, [this] { action("redo"); });
    addAction(undoAction);
    addAction(redoAction);
    auto file = menuBar()->addMenu("&File");
    file->setObjectName("menu-File");
    auto newPack = file->addAction("New Resource Pack…", QKeySequence("Ctrl+N"));
    newPack->setObjectName("newProjectCommand");
    connect(newPack, &QAction::triggered, this, [this] {
        const auto pack = newProjectDialog(this);
        if (pack.path.isEmpty())
            return;
        if (pack.open) {
            pathText->setText(pack.path);
            emit pathText->returnPressed();
        }
        if (!pack.open || project != QDir(pack.path).canonicalPath())
            statusBar()->showMessage("Created pack in " + QDir::toNativeSeparators(pack.path), 8000);
    });
    auto openPack = file->addAction("Open Resource Pack…");
    connect(openPack, &QAction::triggered, this, [this] {
        auto path = QFileDialog::getExistingDirectory(this, "Open Resource Pack", project);
        if (!path.isEmpty()) {
            pathText->setText(path);
            emit pathText->returnPressed();
        }
    });
    auto propertiesAction = file->addAction("Project Properties…");
    propertiesAction->setObjectName("projectPropertiesCommand");
    connect(propertiesAction, &QAction::triggered, this, [this] {
        if (!project.isEmpty())
            projectPropertiesDialog(this, project);
    });
    auto closeProject = file->addAction("Close Project");
    auto exportPack = file->addAction("Export Minecraft Pack…");
    exportPack->setObjectName("exportPackCommand");
    connect(exportPack, &QAction::triggered, this, [this] {
        if (project.isEmpty())
            return;
        for (const auto &doc : session.all())
            if (doc->minecraftOutputPending()) {
                QMessageBox::information(
                    this, "Update textures first",
                    "Save the modified documents first (File › Save All), then export the pack.");
                return;
            }
        const auto target = QFileDialog::getSaveFileName(
            this, "Export Minecraft pack to a new folder", project + "-minecraft");
        if (target.isEmpty())
            return;
        QProgressDialog progress("Exporting Minecraft pack…", QString(), 0, 0, this);
        progress.setWindowModality(Qt::WindowModal);
        progress.setMinimumDuration(200);
        QFutureWatcher<QString> watcher;
        QEventLoop loop;
        connect(&watcher, &QFutureWatcherBase::finished, &loop, &QEventLoop::quit);
        const auto root = project;
        watcher.setFuture(QtConcurrent::run(&ioPool, [root, target] {
            QString error;
            Project::exportMinecraft(root, target, &error);
            return error;
        }));
        if (!watcher.isFinished())
            loop.exec();
        progress.close();
        if (!watcher.result().isEmpty())
            QMessageBox::warning(this, "Pack export failed", watcher.result());
        else
            statusBar()->showMessage("Minecraft pack exported without editor metadata", 6000);
    });
    closeProject->setObjectName("closeProjectCommand");
    connect(closeProject, &QAction::triggered, this, [this] {
        if (modelPanel && !modelPanel->confirmClose())
            return;
        for (int i = 0; i < tabs->count(); ++i)
            if (!confirmClose(dynamic_cast<Canvas *>(tabs->widget(i))))
                return;
        modelPanel->discardModelRecovery();
        while (tabs->count()) {
            auto page = dynamic_cast<Canvas *>(tabs->widget(0));
            if (page) {
                recovery->remove(page->document->id());
                session.close(page->document);
            }
            removeDocumentTab(0);
        }
        if (indexCancel)
            indexCancel->store(true);
        ++indexGeneration;
        indexBusy = false;
        monitor.stop();
        indexDebounce->stop();
        reconciliationTimer->stop();
        pendingChanges.clear();
        fullRescan = invalidateFallback = false;
        if (mcpService)
            mcpService->projectChanged();
        endAgentSessionForProjectChange();
        project.clear();
        closedTabs.clear();
        updateClosedTabs();
        if (resourceTools)
            resourceTools->projectChanged();
        if (changesets)
            changesets->clear();
        if (fabricTest)
            fabricTest->projectChanged();
        clearComparisons();
        if (auto related = findChild<QDialog *>("relatedAssetsDialog"))
            related->close();
        session.setProject({});
        if(modelCancel)modelCancel->store(true);
        ++modelGeneration;
        modelLibrary=std::make_shared<mc::Library>();
        modelPanel->setLibrary(modelLibrary,{});
        pathText->clear();
        collection = {};
        ++collectionSerial;
        resetBaselineState();
        beforeAssetSearch.reset();
        nav = Navigation{.reverse = nav.reverse};
        model->setIndex(collection, {});
        search->clear();
        categories->setCurrentIndex(0);
        setMode(false);
        cube->setDocument({});
        refresh();
        setWindowTitle("Nova Studio · No project");
    });
    openPack->setShortcut(QKeySequence("Ctrl+Shift+O"));
    openPack->setObjectName("openProjectCommand");
    auto openPng = file->addAction("Open Texture…", QKeySequence("Ctrl+O"));
    openPng->setObjectName("openTextureCommand");
    connect(openPng, &QAction::triggered, this, [this] {
        auto path =
            QFileDialog::getOpenFileName(this, "Open PNG texture", project, "PNG images (*.png)");
        if (!path.isEmpty())
            openTexture(path);
    });
    auto openModel=file->addAction("Open Model / Item Definition…");
    openModel->setObjectName("openMinecraftModel");
    connect(openModel,&QAction::triggered,this,[this]{
        auto path=QFileDialog::getOpenFileName(this,"Inspect pack model, blockstate or item definition",project,"Minecraft JSON (*.json)");
        if(path.isEmpty())return;
        const auto asset=QDir(project).relativeFilePath(path);
        if(mc::Location::fromAsset(asset,"models").isEmpty()&&mc::Location::fromAsset(asset,"items").isEmpty()&&mc::Location::fromAsset(asset,"blockstates").isEmpty()){statusBar()->showMessage("Choose JSON under this pack's assets/<namespace>/models, blockstates or items folder",8000);return;}
        openModelAsset(asset);
    });
    for (auto pair : {std::pair{"Save", "Ctrl+S"}, {"Save As…", "Ctrl+Shift+S"}}) {
        auto a = file->addAction(pair.first, QKeySequence(pair.second));
        a->setObjectName(QString(pair.first).startsWith("Save As") ? "saveAsCommand"
                                                                   : "saveCommand");
        connect(a, &QAction::triggered, this,
                [this, name = QString(pair.first)] { action(name == "Save" ? "save" : "saveAs"); });
    }
    // Save All is new; it takes a free shortcut (Ctrl+Alt+S stays Save Workspace).
    auto saveAllAction = file->addAction("Save All", QKeySequence("Ctrl+Alt+Shift+S"));
    saveAllAction->setObjectName("saveAllCommand");
    saveAllAction->setStatusTip("Save every unsaved document of this project to the pack");
    connect(saveAllAction, &QAction::triggered, this, [this] { saveAll(); });
    auto saveEditable = file->addAction("Save Editable Document");
    saveEditable->setObjectName("saveNativeCommand");
    connect(saveEditable, &QAction::triggered, this, [this] { action("saveNative"); });
    auto updatePng = file->addAction("Update Minecraft PNG", QKeySequence("Ctrl+Alt+E"));
    updatePng->setObjectName("exportPngCommand");
    connect(updatePng, &QAction::triggered, this, [this] { action("exportPng"); });
    recentMenu = file->addMenu("Recent Projects");
    manageRecentAction = new QAction("Manage Recent Packs…", this);
    manageRecentAction->setObjectName("manageRecentPacks");
    connect(manageRecentAction, &QAction::triggered, this, [this] { manageRecent(); });
    updateRecent();
    auto review = file->addAction("Review External Change…");
    review->setObjectName("reviewConflictCommand");
    connect(review, &QAction::triggered, this, &Window::conflictDialog);
    auto closeTab = file->addAction("Close Document");
    closeTab->setObjectName("closeDocumentCommand");
    closeTab->setEnabled(false);
    closeTab->setShortcuts({QKeySequence("Ctrl+W"), QKeySequence("Ctrl+F4")});
    connect(closeTab, &QAction::triggered, this, [this] {
        if (tabs->currentWidget())
            emit tabs->tabCloseRequested(tabs->currentIndex());
    });
    reopenTabAction = file->addAction("Reopen Closed Tab");
    reopenTabAction->setObjectName("reopenClosedTab");
    reopenTabAction->setShortcut(QKeySequence("Ctrl+Shift+T"));
    reopenTabAction->setEnabled(false);
    connect(reopenTabAction, &QAction::triggered, this, &Window::reopenClosedTab);
    auto quit = file->addAction("Exit");
    quit->setObjectName("exitCommand");
    quit->setShortcut(QKeySequence("Alt+F4"));
    connect(quit, &QAction::triggered, this, &QWidget::close);
    // Final File order: project · document · save/export · pack · exit.
    for (auto a : file->actions()) {
        file->removeAction(a);
        if (a->isSeparator())
            delete a;
    }
    for (QAction *a : std::initializer_list<QAction *>{
             newPack, openPack, recentMenu->menuAction(), closeProject, nullptr, openPng, openModel, nullptr,
             findChild<QAction *>("saveCommand"), findChild<QAction *>("saveAsCommand"), saveAllAction, saveEditable,
             updatePng, closeTab, reopenTabAction, nullptr, exportPack, propertiesAction, review, nullptr, quit})
        if (a)
            file->addAction(a);
        else
            file->addSeparator();
    findChild<QAction *>("saveCommand")->setProperty("novaIcon", "save");
    findChild<QAction *>("saveCommand")->setToolTip("Save to the pack (Ctrl+S)");
    openPack->setProperty("novaIcon", "open");
    auto view = menuBar()->addMenu("&View");
    view->setObjectName("menu-View");
    auto saveLayout = new QAction("Save Workspace", this);
    saveLayout->setObjectName("saveWorkspaceCommand");
    saveLayout->setShortcut(QKeySequence("Ctrl+Alt+S"));
    auto reset = new QAction("Reset Workspace", this);
    reset->setObjectName("resetWorkspaceCommand");
    connect(reset, &QAction::triggered, this, &Window::resetWorkspace);
    connect(saveLayout, &QAction::triggered, this, [this] { persist(); });
    auto theme = new QAction("Dark Theme", this);
    themeAction = theme;
    theme->setObjectName("darkThemeCommand");
    theme->setCheckable(true);
    theme->setChecked(dark);
    connect(theme, &QAction::toggled, this, [this](bool value) {
        dark = value;
        applyTheme();
    });
    auto accentGroup = new QActionGroup(this);
    for (auto name : {"violet", "blue"}) {
        auto a = new QAction(QString(name) == "violet" ? "Violet Accent" : "Blue Accent", this);
        a->setObjectName(QString("accent-") + name);
        a->setCheckable(true);
        accentGroup->addAction(a);
        a->setChecked(preferences.accent == name);
        connect(a, &QAction::triggered, this, [this, name] {
            preferences.accent = name;
            applyTheme();
        });
    }
    panelsMenu = new QMenu("&Panels", this);
    panelsMenu->setObjectName("panelsMenu");
    pathText = ui::pathField(project);
    pathText->setMinimumWidth(120);
    pathText->setMaximumWidth(560);
    pathText->setObjectName("projectPath");
    pathText->setAccessibleName("Resource pack folder");
    pathText->setPlaceholderText("Resource pack folder…");
    pathText->setToolTip("Resource pack folder · type a path and press Enter, or use Open Resource Pack (Ctrl+Shift+O)");
    auto open = new QAction("Go", this);
    open->setObjectName("openTypedProject");
    open->setProperty("novaIcon", "go");
    open->setIcon(ui::lineIcon("go"));
    open->setToolTip("Open the folder typed in the project field");
    connect(open, &QAction::triggered, pathText, &QLineEdit::returnPressed);
    connect(pathText, &QLineEdit::returnPressed, this, [this] {
        if (!QFileInfo(pathText->text()).isDir()) {
            statusBar()->showMessage("Project directory does not exist");
            return;
        }
        if (modelPanel && !modelPanel->confirmClose()) {
            pathText->setText(project);
            return;
        }
        for (int i = 0; i < tabs->count(); ++i)
            if (!confirmClose(dynamic_cast<Canvas *>(tabs->widget(i)))) {
                pathText->setText(project);
                return;
            }
        persist();
        modelPanel->discardModelRecovery();
        project = QDir(pathText->text()).canonicalPath();
        closedTabs.clear();
        updateClosedTabs();
        if (resourceTools)
            resourceTools->projectChanged();
        if (fabricTest)
            fabricTest->projectChanged();
        if (mcpService)
            mcpService->projectChanged();
        endAgentSessionForProjectChange();
        if (changesets)
            changesets->clear();
        auto detected = Project::inspect(project);
        setWindowTitle("Nova Studio · " + detected.name +
                       (detected.kind == Project::Kind::ResourcePack ? " · Resource Pack"
                                                                     : " · Folder / needs review"));
        preferences.recentProjects.removeAll(project);
        preferences.recentProjects.prepend(project);
        updateRecent();
        while (tabs->count()) {
            if (auto page = dynamic_cast<Canvas *>(tabs->widget(0))) {
                recovery->remove(page->document->id());
                session.close(page->document);
            }
            removeDocumentTab(0);
        }
        cube->setDocument({});
        beforeAssetSearch.reset();
        nav = Navigation{.grid = nav.grid, .reverse = nav.reverse};
        indexProject();
        search->clear();
        categories->setCurrentIndex(0);
    });
    auto editorTabs = new EditorTabs(newPack, openPack, manageRecentAction, recentMenu);
    tabs = editorTabs;
    editorTabs->titlesChanged = [this, closeTab] {
        closeTab->setEnabled(tabs->count() > 0);
        updateClosedTabs();
        // Recompute on open/close only. Painting a stroke updates just its own badge.
        QHash<QString, QList<int>> groups;
        for (int i = 0; i < tabs->count(); ++i)
            groups[QFileInfo(tabPath(tabs->widget(i))).fileName()].append(i);
        for (const auto &indices : std::as_const(groups)) {
            QStringList paths;
            for (int i : indices)
                paths << tabPath(tabs->widget(i));
            const auto folders = paths.size() > 1 ? distinctFolders(paths) : QStringList{QString()};
            for (int j = 0; j < indices.size(); ++j) {
                auto page = tabs->widget(indices[j]);
                page->setProperty("tabFolder", folders[j]);
                tabs->setTabText(indices[j], documentTabText(page, paths[j], tabDirty(page)));
            }
        }
    };
    tabs->setObjectName("editorTabs");
    tabs->setDocumentMode(true);
    tabs->setTabsClosable(true);
    tabs->setMovable(true);
    setCentralWidget(tabs);
    auto bar = tabs->tabBar();
    bar->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(bar, &QTabBar::customContextMenuRequested, this, [this, bar](QPoint pos) {
        const QPointer<QWidget> page = tabs->widget(bar->tabAt(pos));
        const auto absolute = tabPath(page);
        if (absolute.isEmpty())
            return;
        const auto path = project.isEmpty() ? absolute : QDir(project).relativeFilePath(absolute);
        const bool indexed = model->hasFile(path);
        QMenu menu(this);
        auto reveal = menu.addAction("Reveal in Assets");
        reveal->setObjectName("revealTabInAssets");
        reveal->setEnabled(indexed);
        auto related = menu.addAction("Related Assets…");
        related->setEnabled(indexed);
        auto linkTexture = linkTextureAction(menu, path, collection);
        menu.addSeparator();
        addPathActions(menu, statusBar(), indexed ? path : absolute);
        menu.addSeparator();
        auto close = menu.addAction("Close Tab");
        const auto saved = [this](QWidget *candidate) {
            if (!candidate || tabDirty(candidate))
                return false;
            if (auto canvas = dynamic_cast<Canvas *>(candidate))
                return !canvas->document->strokeOpen();
            auto modelTab = dynamic_cast<ModelTab *>(candidate);
            return modelTab && !modelPanel->authoringModel(modelTab->doc->assetPath());
        };
        // Snapshot the pages, not indices. A file may open or change while the menu is up.
        QList<QPointer<QWidget>> others, right;
        const int anchor = tabs->indexOf(page);
        for (int i = tabs->count() - 1; i >= 0; --i) {
            auto candidate = tabs->widget(i);
            if (i == anchor || !saved(candidate))
                continue;
            others.append(candidate);
            if (i > anchor)
                right.append(candidate);
        }
        auto closeOthers = menu.addAction(QString("Close Other Saved Tabs (%1)").arg(others.size()));
        auto closeRight = menu.addAction(QString("Close Saved Tabs to the Right (%1)").arg(right.size()));
        closeOthers->setEnabled(!others.isEmpty());
        closeRight->setEnabled(!right.isEmpty());
        menu.addSeparator();
        menu.addAction(reopenTabAction);
        const auto chosen = menu.exec(bar->mapToGlobal(pos));
        if (!chosen || !page || tabs->indexOf(page) < 0 || tabPath(page) != absolute)
            return;
        if (chosen == close)
            emit tabs->tabCloseRequested(tabs->indexOf(page));
        else if (chosen == closeOthers || chosen == closeRight) {
            const auto &targets = chosen == closeRight ? right : others;
            if (targets.contains(tabs->currentWidget()))
                tabs->setCurrentWidget(page);
            // Close from the right so successive Reopen commands restore tab order.
            for (const auto &target : targets) {
                const int i = tabs->indexOf(target);
                if (i < 0 || !saved(target) || (chosen == closeRight && i <= tabs->indexOf(page)))
                    continue;
                emit tabs->tabCloseRequested(i);
                if (target && tabs->indexOf(target) >= 0)
                    break;
            }
        } else if (chosen == related && model->hasFile(path))
            showRelatedAssets(path);
        else if (chosen == linkTexture && collection.records.contains(path))
            createResourceAsset(path);
        else if (chosen == reveal && model->hasFile(path)) {
            search->clear();
            categories->setCurrentIndex(0);
            nav.selected = path;
            setDirectory(QFileInfo(path).path());
            assetsDock->show();
            assetsDock->raise();
            auto view = static_cast<QAbstractItemView *>(browser->currentWidget());
            view->scrollTo(view->currentIndex());
            view->setFocus();
        }
    });
    connect(tabs, &QTabWidget::currentChanged, this, [this] {
        QElapsedTimer selection;
        selection.start();
        refresh();
        metrics.record("document_tab_selection", selection);
    });
    connect(tabs, &QTabWidget::tabCloseRequested, this, [this](int i) {
        if (auto page = dynamic_cast<ModelTab *>(tabs->widget(i))) {
            const auto asset = page->doc->assetPath();
            if (!modelPanel->closeModel(page->doc))
                return;
            rememberClosedTab(i);
            removeDocumentTab(i);
            model->applyIndex(browserIndex(), {asset});
            setDirectory(nav.directory);
            refresh();
            return;
        }
        auto canvas = dynamic_cast<Canvas *>(tabs->widget(i));
        if (!canvas || !confirmClose(canvas))
            return;
        rememberClosedTab(i);
        recovery->remove(canvas->document->id());
        const bool provisional = !canvas->document->revision().exists;
        const auto path = QDir(project).relativeFilePath(canvas->document->path);
        baselineDocs.remove(canvas->document->id());
        session.close(canvas->document);
        if (provisional) {
            if (changesets)
                changesets->discardedDraft(path, canvas->document->instanceId());
            model->applyIndex(browserIndex(), {path});
            setDirectory(nav.directory);
        }
        clearComparisons(path);
        tabs->removeTab(i);
        delete canvas;
        refresh();
    });
    QElapsedTimer thumbnailInitialization;
    thumbnailInitialization.start();
    model = new AssetModel(this);
    // Baseline rows: muted (vanilla, not in the project) and accent (project override), read at paint time.
    model->setOriginForeground([](int origin) {
        const auto &tokens = ui::current();
        return QVariant::fromValue(origin == AssetModel::BaselineRow ? tokens.muted : tokens.accent);
    });
    metrics.record("thumbnail_service_init", thumbnailInitialization);
    proxy = new QSortFilterProxyModel(this);
    proxy->setSourceModel(model);
    proxy->setFilterRole(Qt::UserRole);
    proxy->setFilterCaseSensitivity(Qt::CaseInsensitive);
    proxy->setRecursiveFilteringEnabled(true);
    tree = new QTreeView;
    tree->setObjectName("assetTree");
    tree->setAccessibleName("Project assets");
    tree->setModel(proxy);
    tree->setHeaderHidden(true);
    tree->setUniformRowHeights(true);
    tree->setIconSize({18, 18});
    tree->setIndentation(14); // deep packs keep room for file names
    tree->setTextElideMode(Qt::ElideMiddle);
    tree->setItemDelegate(new AssetNameDelegate(tree)); // "animat….png.mcmeta" keeps its extensions
    tree->setEditTriggers(QAbstractItemView::NoEditTriggers);
    tree->setSelectionMode(QAbstractItemView::SingleSelection);
    grid = new QListView;
    grid->setObjectName("assetGrid");
    grid->setAccessibleName("Asset thumbnails");
    grid->setModel(proxy);
    grid->setViewMode(QListView::IconMode);
    grid->setResizeMode(QListView::Adjust);
    grid->setMovement(QListView::Static);
    grid->setUniformItemSizes(true);
    grid->setIconSize({thumbSize, thumbSize});
    grid->setGridSize({thumbSize + 28, thumbSize + 42});
    grid->setWordWrap(false);
    grid->setEditTriggers(QAbstractItemView::NoEditTriggers);
    grid->setLayoutMode(QListView::Batched);
    grid->setBatchSize(100);
    browser = new QStackedWidget;
    browser->addWidget(tree);
    browser->addWidget(grid);
    auto assetWidget = new QWidget;
    auto av = new QVBoxLayout(assetWidget);
    av->setContentsMargins(ui::SpaceL, ui::SpaceM, ui::SpaceL, ui::SpaceM);
    av->setSpacing(ui::SpaceM);
    auto modes = new QHBoxLayout;
    modes->setSpacing(0);
    for (auto name : {"Tree", "Grid"}) {
        auto b = new QPushButton(name);
        b->setObjectName(QString("assetMode") + name);
        b->setProperty("role", "segment");
        b->setCheckable(true);
        b->setAutoExclusive(true);
        b->setChecked((QString(name) == "Grid") == nav.grid);
        b->setToolTip(QString(name) == "Grid" ? "Thumbnail grid of the current folder" : "Folder tree");
        b->setProperty("novaIcon", QString(name).toLower());
        b->setIconSize({14, 14});
        modes->addWidget(b);
        connect(b, &QPushButton::clicked, this,
                [this, g = QString(name) == "Grid"] { setMode(g); });
    }
    modes->addStretch();
    av->addLayout(modes);
    categories = new QComboBox;
    categories->setObjectName("assetCategory");
    categories->setAccessibleName("Asset category");
    categories->addItem("Physical folders");
    categories->addItems({"Blocks", "Items", "Entities", "GUI", "Particles", "Environment",
                          "Models", "Blockstates", "Fonts", "Sounds", "Animations",
                          "Other assets"});
    categories->setToolTip("Browse by physical folder or by Minecraft asset category");
    connect(categories, &QComboBox::currentTextChanged, this, [this](const QString &category) {
        model->setCategory(category == "Physical folders" ? QString() : category);
        setDirectory(category == "Physical folders" ? QFileInfo(nav.selected).path() : QString());
    });
    search = new QLineEdit;
    search->setObjectName("assetSearch");
    search->setAccessibleName("Search project assets");
    search->setClearButtonEnabled(true);
    search->setPlaceholderText("Search assets…");
    search->setToolTip("Find a filename, path or Minecraft ID in the current category. Up and Down move between matches. "
                       "Enter opens the selection. Esc clears the filter.");
    search->addAction(ui::lineIcon("search"), QLineEdit::LeadingPosition)->setProperty("novaIcon", "search");
    av->addWidget(search);
    av->addWidget(categories);
    connect(search, &QLineEdit::textChanged, this, [this](const QString &query) {
        // A filter can make Qt move the current row. Keep the user's actual selection
        // so clearing the filter returns to the same folder and file.
        QSignalBlocker a(tree->selectionModel()), b(grid->selectionModel());
        const QString normalized = QDir::fromNativeSeparators(query.trimmed());
        if (!normalized.isEmpty() && nav.query.isEmpty())
            beforeAssetSearch = nav;
        if (normalized.isEmpty() && beforeAssetSearch) {
            nav.selected = beforeAssetSearch->selected;
            nav.directory = beforeAssetSearch->directory;
            beforeAssetSearch.reset();
        }
        nav.query = normalized;
        if (!nav.query.isEmpty() && model->hasDirectory(nav.selected))
            nav.selected.clear();
        const AssetQuery filter(nav.query, project);
        if (filter.prefix.isEmpty())
            proxy->setFilterFixedString(filter.term);
        else
            proxy->setFilterRegularExpression(QRegularExpression(
                "^" + QRegularExpression::escape(filter.prefix) + ".*" + QRegularExpression::escape(filter.term),
                QRegularExpression::CaseInsensitiveOption));
        setDirectory(nav.directory);
    });
    auto clearSearch = new QShortcut(QKeySequence(Qt::Key_Escape), search);
    clearSearch->setContext(Qt::WidgetShortcut);
    connect(clearSearch, &QShortcut::activated, search, &QLineEdit::clear);
    connect(search, &QLineEdit::returnPressed, this, [this] {
        if (nav.query.isEmpty())
            return;
        auto view = static_cast<QAbstractItemView *>(browser->currentWidget());
        const auto match = view->currentIndex();
        if (match.isValid()) {
            view->setFocus();
            syncSelection(match);
            openAsset(match);
        }
    });
    auto crumbs = new QHBoxLayout;
    crumbs->setSpacing(ui::SpaceS);
    assetParent = ui::iconButton("parent", "Go up one level or choose a parent folder from the menu", "assetParent");
    assetParent->setAccessibleName("Parent folder");
    assetParent->setPopupMode(QToolButton::MenuButtonPopup);
    auto parents = new QMenu(assetParent);
    parents->setObjectName("assetParents");
    assetParent->setMenu(parents);
    crumbs->addWidget(assetParent);
    breadcrumb = new QLabel;
    breadcrumb->setObjectName("assetBreadcrumb");
    breadcrumb->setTextFormat(Qt::PlainText);
    breadcrumb->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    crumbs->addWidget(breadcrumb, 1);
    previousAssetMatch = ui::iconButton("previous", "Previous match (Up)", "previousAssetMatch");
    nextAssetMatch = ui::iconButton("next", "Next match (Down)", "nextAssetMatch");
    for (auto button : {previousAssetMatch, nextAssetMatch}) {
        const int step = button == previousAssetMatch ? -1 : 1;
        crumbs->addWidget(button);
        auto key = new QShortcut(QKeySequence(step < 0 ? Qt::Key_Up : Qt::Key_Down), search);
        key->setContext(Qt::WidgetShortcut);
        connect(key, &QShortcut::activated, button, &QToolButton::click);
        connect(button, &QToolButton::clicked, this, [this, step] {
            if (nav.query.isEmpty())
                return;
            auto match = adjacentMatch(proxy, tree->currentIndex(), step);
            if (!match.isValid())
                return;
            nav.selected = match.data(Qt::UserRole).toString();
            setDirectory(match.parent().data(Qt::UserRole).toString());
            search->setFocus();
        });
    }
    auto sort = new QPushButton("A–Z");
    sort->setObjectName("assetSort");
    sort->setProperty("role", "segment");
    sort->setToolTip("Sort order");
    sort->setAccessibleName("Sort order");
    modes->addWidget(sort);
    av->addLayout(crumbs);
    treeEmpty = ui::emptyState({}, nullptr, "folder");
    treeEmpty->setObjectName("assetsEmptyState");
    gridEmpty = ui::emptyState({}, nullptr, "folder");
    gridEmpty->setObjectName("assetGridEmptyState");
    for (auto empty : {treeEmpty, gridEmpty})
        empty->setAttribute(Qt::WA_TransparentForMouseEvents);
    (new QVBoxLayout(tree->viewport()))->addWidget(treeEmpty);
    (new QVBoxLayout(grid->viewport()))->addWidget(gridEmpty);
    connect(proxy, &QAbstractItemModel::modelReset, this, &Window::updateAssetEmptyStates);
    const auto goUp = [this](const QModelIndex &child) {
        if (!child.isValid())
            return;
        beforeAssetSearch.reset();
        nav.selected = child.data(Qt::UserRole).toString();
        setDirectory(child.parent().data(Qt::UserRole).toString());
    };
    connect(assetParent, &QToolButton::clicked, this, [this, goUp] { goUp(grid->rootIndex()); });
    connect(parents, &QMenu::aboutToShow, this, [this, parents, goUp] {
        parents->clear();
        for (auto child = grid->rootIndex(); child.isValid(); child = child.parent()) {
            auto name = child.parent().isValid() ? child.parent().data().toString() : QString("Project");
            auto target = parents->addAction(ui::lineIcon("folder"), name.replace('&', "&&"));
            target->setData(child.parent().data(Qt::UserRole));
            target->setToolTip(target->data().toString());
            // Retain the child to select it in the destination, even after a sort.
            connect(target, &QAction::triggered, this, [goUp, index = QPersistentModelIndex(child)] {
                goUp(index);
            });
        }
    });
    connect(sort, &QPushButton::clicked, this, [this, sort] {
        nav.reverse = !nav.reverse;
        proxy->sort(0, nav.reverse ? Qt::DescendingOrder : Qt::AscendingOrder);
        sort->setText(nav.reverse ? "Z–A" : "A–Z");
    });
    auto slider = new QSlider(Qt::Horizontal);
    slider->setRange(48, 128);
    slider->setValue(thumbSize);
    slider->setObjectName("thumbnailSize");
    slider->setAccessibleName("Thumbnail size");
    slider->setToolTip("Thumbnail size");
    auto thumbnailControls = new QWidget;
    thumbnailControls->setObjectName("thumbnailControls");
    auto sizes = new QHBoxLayout(thumbnailControls);
    sizes->setContentsMargins(0, 0, 0, 0);
    sizes->setSpacing(ui::SpaceL);
    auto sizeLabel = ui::hint(QString("%1 px").arg(thumbSize));
    sizeLabel->setObjectName("thumbnailSizeLabel");
    sizeLabel->setWordWrap(false);
    sizeLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    sizeLabel->setMinimumWidth(sizeLabel->fontMetrics().horizontalAdvance("128 px"));
    sizeLabel->setBuddy(slider);
    sizes->addWidget(slider, 1);
    sizes->addWidget(sizeLabel);
    av->addWidget(thumbnailControls);
    thumbnailControls->setVisible(nav.grid);
    connect(slider, &QSlider::valueChanged, this, [this, sizeLabel](int size) {
        thumbSize = size;
        sizeLabel->setText(QString("%1 px").arg(size));
        grid->setIconSize({size, size});
        grid->setGridSize({size + 28, size + 42});
    });
    av->addWidget(browser, 1);
    assetsDock = new QDockWidget("Assets", this);
    assetsDock->setObjectName("assets");
    assetsDock->setWidget(assetWidget);
    addDockWidget(Qt::LeftDockWidgetArea, assetsDock);
    for (auto itemView :
         {static_cast<QAbstractItemView *>(tree), static_cast<QAbstractItemView *>(grid)}) {
        connect(itemView, &QAbstractItemView::doubleClicked, this,
                [this](const QModelIndex &index) { openAsset(index); });
        // Enter/Return opens the current asset for keyboard and screen-reader users. A
        // double-click also emits activated() with the button still down; that path
        // already opened it above.
        connect(itemView, &QAbstractItemView::activated, this, [this](const QModelIndex &index) {
            if (QApplication::mouseButtons() == Qt::NoButton)
                openAsset(index);
        });
        connect(itemView->selectionModel(), &QItemSelectionModel::currentChanged, this,
                [this](const QModelIndex &index) { syncSelection(index); });
    }
    for (auto itemView :
         {static_cast<QAbstractItemView *>(tree), static_cast<QAbstractItemView *>(grid)}) {
        itemView->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(itemView, &QWidget::customContextMenuRequested, this, [this, itemView](QPoint pos) {
            const QPersistentModelIndex index = itemView->indexAt(pos);
            if (!index.isValid())
                return;
            const auto source = proxy->mapToSource(index);
            const auto path = model->pathFor(source);
            const bool folder = model->isDirectory(source);
            QMenu menu(this);
            auto open = menu.addAction("Open");
            auto related = menu.addAction("Related Assets…");
            related->setEnabled(!folder);
            auto linkTexture = folder ? nullptr : linkTextureAction(menu, path, collection);
            QAction *draw = nullptr;
            if (folder && collection.directories.contains(path) && agentTextureFolder(path)) {
                draw = menu.addAction("Create Pixel Art with Agent…");
                draw->setObjectName("agentDrawInFolder");
                draw->setStatusTip("Prepare a new texture in this folder and review the request before sending.");
            }
            menu.addSeparator();
            addPathActions(menu, statusBar(), path, folder);
            menu.addSeparator();
            auto batchAction = menu.addAction("Batch Process…");
            auto vanillaAction = addBaselineContextAction(menu, path);
            auto selected = menu.exec(itemView->viewport()->mapToGlobal(pos));
            if (!selected || !index.isValid())
                return;
            if (selected == vanillaAction)
                triggerBaselineContextAction(vanillaAction);
            if (selected == open)
                openAsset(index);
            if (selected == related)
                showRelatedAssets(path);
            if (selected == linkTexture && collection.records.contains(path))
                createResourceAsset(path);
            if (selected == draw && collection.directories.contains(path))
                showAgentSession(path);
            if (selected == batchAction) {
                syncSelection(index);
                batchDialog();
            }
        });
    }
    properties = nullptr; // replaced by the structured inspector (Phase 3-B)
    auto gridButton = new QCheckBox("Pixel grid");
    gridButton->setChecked(preferences.pixelGrid);
    gridButton->setObjectName("pixelGrid");
    gridButton->setToolTip("Show texture pixel boundaries at 600% zoom and above (Ctrl+')");
    pixelGridAction = new QAction("Pixel Grid", this);
    pixelGridAction->setObjectName("pixelGridCommand");
    pixelGridAction->setCheckable(true);
    pixelGridAction->setChecked(preferences.pixelGrid);
    pixelGridAction->setShortcut(QKeySequence("Ctrl+'"));
    connect(pixelGridAction, &QAction::toggled, gridButton, &QCheckBox::setChecked);
    connect(gridButton, &QCheckBox::toggled, this, [this](bool g) {
        preferences.pixelGrid = g;
        { QSignalBlocker block(pixelGridAction); pixelGridAction->setChecked(g); }
        for (int i = 0; i < tabs->count(); ++i) {
            auto c = dynamic_cast<Canvas *>(tabs->widget(i));
            if (!c)
                continue;
            c->grid = g;
            c->update();
        }
    });
    // Joins the zoom icons in the inspector's View row.
    auto center = new QPushButton;
    center->setObjectName("centerCanvas");
    center->setProperty("role", "icon");
    center->setProperty("novaIcon", "center");
    center->setIcon(ui::lineIcon("center"));
    center->setIconSize({ui::IconSize, ui::IconSize});
    center->setToolTip("Center canvas");
    center->setAccessibleName("Center canvas");
    connect(center, &QPushButton::clicked, this, [this] {
        if (current())
            current()->center();
    });
    auto inspector = buildInspector(gridButton, center);
    inspectorDock = new QDockWidget("Inspector", this);
    inspectorDock->setObjectName("inspector");
    auto inspectorScroll = new QScrollArea;
    inspectorScroll->setWidgetResizable(true);
    inspectorScroll->setFrameShape(QFrame::NoFrame);
    inspectorScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff); // content wraps to the dock
    inspectorScroll->setWidget(inspector);
    ui::addScrollFade(inspectorScroll);
    inspectorDock->setWidget(inspectorScroll);
    addDockWidget(Qt::RightDockWidgetArea, inspectorDock);
    layersDock = new QDockWidget("Layers", this);
    layersDock->setObjectName("layers");
    layersPanel = new LayersPanel(&session);
    auto layersScroll = new QScrollArea;
    layersScroll->setWidgetResizable(true); layersScroll->setFrameShape(QFrame::NoFrame);
    layersScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    layersScroll->setWidget(layersPanel); layersDock->setWidget(layersScroll);
    // The list scrolls itself; the dock never shrinks past the opacity row, two rows and
    // the command strip, so those commands cannot be pushed out of view.
    {
        const auto margins = layersPanel->layout()->contentsMargins();
        const int gap = layersPanel->layout()->spacing();
        layersScroll->setMinimumHeight(margins.top() + margins.bottom() + 2 * gap + ui::ControlHeight +
                                       2 * ui::RowHeight + 2 + ui::ControlHeight + ui::SpaceS);
    }
    addDockWidget(Qt::RightDockWidgetArea, layersDock);
    splitDockWidget(inspectorDock, layersDock, Qt::Vertical);
    // Build editor widgets before the OpenGL preview exists: reparenting widgets into
    // a window that already contains a QOpenGLWidget costs ~120 ms at startup.
    buildEditor(panelsMenu);
    buildAnimation(panelsMenu);
    cube = new Cube(&metrics);
    connect(cube, &QOpenGLWidget::frameSwapped, this, [this] {
        if (!ready && cube->document && !telemetry.isEmpty()) {
            ready = true;
            auto image = cube->grabFramebuffer();
            if (!image.isNull()) {
                metrics.record("ready_capture_ms", started);
                metrics.write(telemetry);
            }
        }
    });
    previewDock = new QDockWidget("3D Preview", this);
    previewDock->setObjectName("preview");
    previewDock->setToolTip("Drag to orbit · scroll to zoom · click a face to select it");
    cube->setToolTip(previewDock->toolTip());
    auto previewHost = new QWidget;
    auto previewLayout = new QVBoxLayout(previewHost);
    previewLayout->setContentsMargins(0, 0, 0, 0);
    previewLayout->addWidget(cube);
    previewDock->setWidget(previewHost);
    addDockWidget(Qt::BottomDockWidgetArea, previewDock);
    modelPanel = new ModelPanel(cube, &session);
    modelPanel->previewResourcesChanged = [this](const auto &catalog) {
        model->setModelSources(catalog);
    };
    modelPanel->modelRegistered = [this](const QString &path) {
        QElapsedTimer index;
        index.start();
        model->applyIndex(browserIndex(), {path});
        metrics.record("model_publication_tree_refresh", index);
        nav.selected = path;
        setDirectory(QFileInfo(path).path());
        openModelAsset(path);
    };
    modelPanel->openWorkspaceModel = [this](const QString &asset) { openModelAsset(asset); };
    modelPanel->modelOpened = [this](const auto &doc) { showModelDocument(doc, false); };
    modelPanel->modelChanged = [this] {
        updateModelTabs();
        updateUnsavedStatus();
    };
    modelPanel->modelCheckpointed = [this](const QElapsedTimer &timer) {
        metrics.record("model_recovery_serialize_and_write", timer);
    };
    modelPanel->openTexture = [this](const QString &path) { openTexture(path); };
    modelPanel->navigate = [this](const QString &path) { nav.selected = path; setDirectory(QFileInfo(path).path()); };
    modelsDock = new QDockWidget("Models / UV", this);
    modelsDock->setObjectName("modelsUv");
    auto modelScroll = new QScrollArea;
    modelScroll->setWidgetResizable(true); modelScroll->setFrameShape(QFrame::NoFrame);
    modelScroll->setWidget(modelPanel); modelsDock->setWidget(modelScroll);
    ui::addScrollFade(modelScroll);
    addDockWidget(Qt::RightDockWidgetArea, modelsDock);
    tabifyDockWidget(inspectorDock, modelsDock); inspectorDock->raise();
    buildResourceTools(panelsMenu);
    buildAgentChanges(panelsMenu);
    buildSupportMenu();
    connect(tabs->findChild<QPushButton *>("welcomeGettingStarted"), &QPushButton::clicked,
            findChild<QAction *>("gettingStartedCommand"), &QAction::trigger);
    setCorner(Qt::BottomLeftCorner, Qt::LeftDockWidgetArea);
    setCorner(Qt::BottomRightCorner, Qt::RightDockWidgetArea);
    resizeDocks({assetsDock, inspectorDock}, {270, 300}, Qt::Horizontal);
    resizeDocks({previewDock}, {200}, Qt::Vertical);
    defaultLayout = saveState(1);
    QElapsedTimer stage;
    stage.start();
    buildWorkspaceMenu(view);
    buildAppBar();
    organizeMenus();
    metrics.record("workspace_shell", stage);
    stage.restart();
    applyTheme();
    metrics.record("theme_apply", stage);
    metrics.record("ui_construction", setup);
    restore();
    // Tabbed panels list their tabs above the content. The tab names the panel, so a
    // tabbed dock drops its own title row; single and floating docks keep theirs.
    setTabPosition(Qt::AllDockWidgetAreas, QTabWidget::North);
    for (auto dock : findChildren<QDockWidget *>()) {
        connect(dock, &QDockWidget::topLevelChanged, this, &Window::refreshDockTitles);
        connect(dock, &QDockWidget::dockLocationChanged, this, &Window::refreshDockTitles);
        connect(dock, &QDockWidget::visibilityChanged, this, &Window::refreshDockTitles);
    }
    connect(this, &QMainWindow::tabifiedDockWidgetActivated, this, &Window::refreshDockTitles);
    refreshDockTitles();
    if (qApp->arguments().contains("--no-preview"))
        previewDock->hide();
    if (qApp->arguments().contains("--float-preview"))
        previewDock->setFloating(true);
    monitor.setParent(this);
    indexDebounce = new QTimer(this);
    indexDebounce->setObjectName("assetChangeDebounce");
    indexDebounce->setSingleShot(true);
    indexDebounce->setInterval(150);
    connect(indexDebounce, &QTimer::timeout, this, &Window::updateIndex);
    connect(&monitor, &DirectoryMonitor::changed, this, [this](QStringList paths) {
        paths.removeIf([](const QString &path) {
            return path.compare(".nova", Qt::CaseInsensitive) == 0 ||
                   path.startsWith(".nova/", Qt::CaseInsensitive);
        });
        if (paths.isEmpty())
            return;
        // Pack writes converge here, including animation pairs, model authoring,
        // pack metadata and saves from external editors.
        if ((preferences.fabricLiveReload || preferences.fabricClosedLoop) && !launcherHandoffEnabled()) {
            ensureFabricTest();
            fabricTest->packFilesChanged(paths);
        }
        pendingChanges.append(paths);
        if (pendingChanges.size() > 4096) {
            fullRescan = true;
            pendingChanges.clear();
        }
        indexDebounce->start();
    });
    connect(&monitor, &DirectoryMonitor::uncertain, this, [this] {
        fullRescan = true;
        invalidateFallback = true;
        indexDebounce->start(500);
    });
    indexProject();
    auto reconcile = new QTimer(this);
    reconciliationTimer = reconcile;
    reconcile->setObjectName("assetReconciliation");
    reconcile->setInterval(30000);
    connect(reconcile, &QTimer::timeout, this, [this] {
        if (!project.isEmpty()) {
            if (monitor.active()) {
                metrics.count("native_reconciliation_skips", 1);
                return;
            }
            fullRescan = true;
            indexDebounce->start();
        }
    });
    if (!project.isEmpty())
        reconcile->start();
    auto safetyTimer = new QTimer(this);
    revisionTimer = safetyTimer;
    safetyTimer->setObjectName("recoveryAndRevision");
    safetyTimer->setInterval(2000);
    connect(safetyTimer, &QTimer::timeout, this, &Window::backgroundSafety);
    if (!session.all().empty())
        safetyTimer->start();
    if (!fresh)
        QTimer::singleShot(800, this, &Window::recoverSession);
    syncWelcomeLayout();
}
Window::~Window() {
    if (mcpService)
        mcpService->shutdown();
    // QWidget hides child windows during its base destructor, after our preview
    // and members have gone away. Timeline hide/stop must no longer call the
    // Window's displayed/stopped lambdas (which access the preview and tabs).
    if (timeline)
        disconnect(&timeline->playback, nullptr, this, nullptr);
    if (modelCancel) modelCancel->store(true);
    if (indexCancel)
        indexCancel->store(true);
    monitor.stop();
    ioPool.waitForDone();
    // GL cleanup records counters; destroy the widget before the Window's
    // Metrics member, rather than later in QObject's child teardown.
    delete cube;
    cube = nullptr;
}
void Window::qa(const QString &output) {
    qaMode = true;
    QDir().mkpath(output);
    auto timer = new QTimer(this);
    auto step = std::make_shared<int>(-2);
    connect(timer, &QTimer::timeout, this, [this, timer, step, output] {
        if (!current())
            return;
        int s = (*step)++;
        if (s < 0)
            return;
        QStringList names = {
            "01-default.png", "02-tree.png",       "03-grid.png",    "04-high-zoom.png",
            "05-preview.png", "06-rearranged.png", "07-compact.png", "08-native-floating.png",
            "09-light.png",   "10-inspector.png"};
        if (s % 2 == 0) {
            switch (s / 2) {
            case 0:
                if (collection.files.size() > 1) {
                    const auto original = current()->document->path;
                    openTexture(project + '/' + collection.files[1]);
                    openTexture(original);
                }
                break;
            case 1:
                setMode(false);
                setDirectory("");
                tree->expandAll();
                break;
            case 2:
                setMode(true);
                setDirectory(QFileInfo(nav.selected).path());
                break;
            case 3:
                current()->zoom = 40;
                current()->document->draw({2, 2}, {12, 10}, qRgba(130, 141, 255, 255));
                current()->document->finish();
                refresh();
                break;
            case 4:
                cube->setMinimumHeight(300);
                cube->update();
                break;
            case 5:
                addDockWidget(Qt::RightDockWidgetArea, previewDock);
                splitDockWidget(assetsDock, inspectorDock, Qt::Vertical);
                break;
            case 6:
                addDockWidget(Qt::LeftDockWidgetArea, assetsDock);
                addDockWidget(Qt::RightDockWidgetArea, inspectorDock);
                addDockWidget(Qt::BottomDockWidgetArea, previewDock);
                cube->setMinimumHeight(150);
                resizeDocks({previewDock}, {180}, Qt::Vertical);
                current()->zoom = 16;
                resize(960, 640);
                break;
            case 7:
                previewDock->setFloating(true);
                previewDock->resize(440, 320);
                metrics.count("native_float_confirmed", previewDock->isFloating() ? 1 : 0);
                break;
            case 8:
                resetWorkspace();
                resize(1280, 820);
                dark = false;
                themeAction->setChecked(false);
                applyTheme();
                break;
            case 9:
                break;
            default:
                break;
            }
        } else {
            int i = s / 2;
            if (i < names.size()) {
                auto image = i == 7 ? previewDock->grab() : i == 9 ? inspectorDock->grab() : grab();
                image.save(output + '/' + names[i]);
            } else if (i == 7) {
                previewDock->grab().save(output + "/08-native-floating.png");
            }
        }
        if (s >= 20) {
            timer->stop();
            for (int i = 0; i < tabs->count(); ++i) {
                auto canvas = dynamic_cast<Canvas *>(tabs->widget(i));
                if (!canvas)
                    continue;
                auto doc = canvas->document;
                while (doc->modified() && doc->canUndo())
                    doc->undo();
            }
            close();
        }
    });
    timer->start(450);
}
void Window::startExercise() {
    exercise = true;
    auto timer = new QTimer(this);
    auto frame = std::make_shared<int>(0);
    auto last = std::make_shared<QElapsedTimer>();
    last->start();
    connect(timer, &QTimer::timeout, this, [this, timer, frame, last] {
        if (!current())
            return;
        double seconds = started.elapsed() / 1000.0;
        int rate = seconds < 4 ? 60 : seconds < 8 ? 120 : 180;
        metrics.samples[QString("exercise_interval_%1").arg(rate)].append(last->nsecsElapsed() /
                                                                          1e6);
        last->restart();
        int i = ++*frame;
        auto doc = current()->document;
        QPoint p(i % doc->image.width(), (i / doc->image.width()) % doc->image.height());
        QElapsedTimer t;
        t.start();
        doc->draw(p, p, qRgba(i % 255, 130, 210, 255));
        doc->finish();
        metrics.record("brush_event_cpu", t);
        if (i % 10 == 0) {
            doc->undo();
            doc->redo();
        }
        current()->zoom = 12 + std::sin(i * .1) * 5;
        setMode(true);
        refresh();
        if (i % 40 == 0)
            resize(1100 + i % 200, 760);
        if (seconds >= 12) {
            timer->stop();
            for (int k = 0; k < tabs->count(); ++k) {
                auto canvas = dynamic_cast<Canvas *>(tabs->widget(k));
                if (!canvas)
                    continue;
                while (canvas->document->modified() && canvas->document->canUndo())
                    canvas->document->undo();
            }
            close();
        } else
            timer->setInterval(1000 / rate);
    });
    timer->setTimerType(Qt::PreciseTimer);
    timer->start(16);
}
void Window::openModelAsset(const QString &asset) {
    for (int i = 0; i < tabs->count(); ++i)
        if (auto page = dynamic_cast<ModelTab *>(tabs->widget(i)); page && page->doc->assetPath() == asset) {
            tabs->setCurrentIndex(i);
            modelsDock->show();
            modelsDock->raise();
            return;
        }
    if (mc::Location::fromAsset(asset, "models").isEmpty() ||
        !modelPanel->catalog()->editable(asset)) {
        modelPanel->openAsset(asset);
        previewDock->show();
    } else {
        QString error;
        if (auto doc = modelPanel->editableModel(asset, &error))
            showModelDocument(doc);
        else
            statusBar()->showMessage(error, 5000);
    }
    modelsDock->show();
    modelsDock->raise();
}

void Window::showModelDocument(const std::shared_ptr<mc::ModelEdit> &doc, bool activate) {
    ModelTab *page = nullptr;
    for (int i = 0; i < tabs->count(); ++i)
        if (auto candidate = dynamic_cast<ModelTab *>(tabs->widget(i)); candidate && candidate->doc->assetPath() == doc->assetPath())
            page = candidate;
    if (!page) {
        page = new ModelTab(doc);
        tabs->addTab(page, QFileInfo(doc->assetPath()).fileName());
    }
    page->doc = doc;
    if (activate)
        tabs->setCurrentWidget(page);
    updateModelTabs();
}

void Window::updateModelTabs() {
    for (int i = 0; i < tabs->count(); ++i)
        if (auto page = dynamic_cast<ModelTab *>(tabs->widget(i))) {
            tabs->setTabText(i, documentTabText(page, page->doc->assetPath(), tabDirty(page)));
            tabs->setTabToolTip(i, page->doc->assetPath());
        }
}

QString Window::tabPath(QWidget *page) const {
    if (auto canvas = dynamic_cast<Canvas *>(page))
        return canvas->document->path;
    if (auto modelTab = dynamic_cast<ModelTab *>(page))
        return project + '/' + modelTab->doc->assetPath();
    return {};
}

bool Window::tabDirty(QWidget *page) const {
    if (auto canvas = dynamic_cast<Canvas *>(page))
        return documentDirty(*canvas->document) || canvas->hasFloating();
    if (auto modelTab = dynamic_cast<ModelTab *>(page))
        return modelTab->doc->modified() || modelTab->doc->previewing();
    return false;
}

bool Window::hasSavedSource(const ClosedTab &tab) const {
    if (QFileInfo(tab.path).isFile())
        return true;
    if (tab.model)
        return false;
    const auto root = project.isEmpty() ? QFileInfo(tab.path).absolutePath() : project;
    const auto source = nativeDocumentPath(root, tab.path);
    return !source.isEmpty() && QFileInfo(source).isFile();
}

void Window::rememberClosedTab(int index) {
    auto page = tabs->widget(index);
    auto canvas = dynamic_cast<Canvas *>(page);
    const ClosedTab tab{tabPath(page), index, !canvas, canvas && baselineBacked(*canvas->document)};
    // A discarded, never-saved document has no source to reopen.
    if (!tab.vanilla && !hasSavedSource(tab))
        return;
    closedTabs.prepend(tab);
    if (closedTabs.size() > 20)
        closedTabs.removeLast();
}

void Window::updateClosedTabs() {
    // Opening a file directly consumes its entry, too.
    if (!closedTabs.isEmpty()) {
        QSet<QString> open;
        for (int i = 0; i < tabs->count(); ++i)
            open.insert(tabPath(tabs->widget(i)));
        closedTabs.removeIf([&](const ClosedTab &tab) { return open.contains(tab.path); });
    }
    reopenTabAction->setEnabled(!closedTabs.isEmpty());
    reopenTabAction->setStatusTip(closedTabs.isEmpty() ? QString() : "Reopen " + closedTabs.first().path);
}

void Window::reopenClosedTab() {
    while (!closedTabs.isEmpty()) {
        const auto tab = closedTabs.takeFirst();
        const auto asset = QDir(project).relativeFilePath(tab.path);
        if (!hasSavedSource(tab)) {
            if (!tab.vanilla || !baselineCandidate(tab.path))
                continue;
            updateClosedTabs();
            openBaselineTexture(asset, true, tab.position);
            return;
        }
        updateClosedTabs();
        if (tab.model)
            openModelAsset(asset);
        else
            openTexture(tab.path);
        if (tabPath(tabs->currentWidget()) == tab.path)
            tabs->tabBar()->moveTab(tabs->currentIndex(), std::min(tab.position, tabs->count() - 1));
        return;
    }
    updateClosedTabs();
    statusBar()->showMessage("The closed files are no longer available.", 5000);
}

void Window::removeDocumentTab(int index) {
    auto page = tabs->widget(index);
    clearComparisons(QDir(project).relativeFilePath(tabPath(page)));
    if (cube->parentWidget() == page) {
        previewDock->widget()->layout()->addWidget(cube);
        cube->show();
        previewDock->show();
    }
    tabs->removeTab(index);
    delete page;
}

Canvas *Window::current() const { return dynamic_cast<Canvas *>(tabs->currentWidget()); }
void Window::refreshDockTitles() {
    // Deferred and coalesced: dock signals arrive in bursts while the layout settles.
    if (property("dockTitlesPending").toBool())
        return;
    setProperty("dockTitlesPending", true);
    QTimer::singleShot(0, this, [this] {
        setProperty("dockTitlesPending", false);
        for (auto dock : findChildren<QDockWidget *>()) {
            auto title = dock->titleBarWidget();
            const bool ours = title && title->property("novaTabbedTitle").toBool();
            if (title && !ours)
                continue; // docks with their own title bar (the tool strip) are left alone
            bool tabbed = false;
            if (!dock->isFloating())
                for (auto sibling : tabifiedDockWidgets(dock))
                    tabbed |= !sibling->isHidden();
            if (tabbed && !ours) {
                auto blank = new QWidget(dock);
                blank->setProperty("novaTabbedTitle", true);
                dock->setTitleBarWidget(blank);
            } else if (!tabbed && ours) {
                dock->setTitleBarWidget(nullptr);
                title->deleteLater();
            }
        }
    });
}
void Window::applyTheme() {
    // Re-installing the stylesheet restyles every widget; skip it when nothing it depends on
    // changed (preferences closed unchanged, repeated toggles). Icons still refresh: widgets
    // created since the last call carry no themed icon yet.
    const auto wanted = ui::tokens(dark, preferences.accent);
    if (!themeApplied || appliedDark != dark || appliedAccent != preferences.accent ||
        ui::current().dark != wanted.dark || ui::current().accent != wanted.accent ||
        qApp->styleSheet().isEmpty()) {
        ui::apply(wanted);
        themeApplied = true;
        appliedDark = dark;
        appliedAccent = preferences.accent;
    }
    if (themeAction && themeAction->isChecked() != dark) {
        QSignalBlocker block(themeAction);
        themeAction->setChecked(dark);
    }
    QElapsedTimer icons;
    icons.start();
    refreshThemeIcons();
    metrics.record("theme_icons", icons);
}
void Window::indexProject() {
    syncWelcomeLayout();
    if (reconciliationTimer) {
        if (project.isEmpty())
            reconciliationTimer->stop();
        else if (!reconciliationTimer->isActive())
            reconciliationTimer->start();
    }
    session.setProject(project);
    clearComparisons();
    if (changesetStore)
        changesetStore->setRoot(project);
    if (auto related = findChild<QDialog *>("relatedAssetsDialog"))
        related->close();
    // Invalidate the previous project's model worker immediately. Waiting for the
    // new asset scan left the old editable catalog active during project switches.
    if (modelCancel)
        modelCancel->store(true);
    ++modelGeneration;
    modelLibrary = std::make_shared<mc::Library>();
    modelPanel->setLibrary(modelLibrary, project);
    if (indexCancel)
        indexCancel->store(true);
    indexBusy = true;
    auto generation = ++indexGeneration;
    indexCancel = std::make_shared<std::atomic_bool>(false);
    auto cancel = indexCancel;
    pendingChanges.clear();
    fullRescan = false;
    monitor.stop();
    loadBaseline();
    collection = {};
    ++collectionSerial;
    model->setIndex(collection, project);
    if (project.isEmpty()) {
        indexBusy = false;
        statusBar()->showMessage("Open a resource-pack folder or PNG texture to begin");
        return;
    }
    statusBar()->showMessage("Indexing in background…");
    QString root = project;
    if (!monitor.watch(root))
        statusBar()->showMessage("Change monitor unavailable; periodic reconciliation enabled");
    auto watcher = new QFutureWatcher<std::pair<Index, double>>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, root, generation] {
        auto [index, ms] = watcher->result();
        watcher->deleteLater();
        if (root != project || generation != indexGeneration)
            return;
        indexBusy = false;
        if (!index.error.isEmpty()) {
            statusBar()->showMessage(index.error);
            updateAssetEmptyStates();
            return;
        }
        collection = std::move(index);
        ++collectionSerial;
        restoreModelWorkspacePending = true;
        updateModelIndex();
        metrics.samples["index"].append(ms);
        QElapsedTimer install;
        install.start();
        model->setIndex(browserIndex(), project);
        metrics.record("initial_model_install", install);
        statusBar()->showMessage(
            QString("%1 assets indexed in %2 ms").arg(collection.files.size()).arg(ms, 0, 'f', 1));
        if (nav.directory.isEmpty() && !collection.files.isEmpty()) {
            nav.directory = QFileInfo(collection.files.first()).path();
            nav.selected = collection.files.first();
        }
        setDirectory(nav.directory);
        search->setText(nav.query);
        setMode(nav.grid);
        if (!fresh && preferences.projectPath == project) {
            for (const auto &path : preferences.openDocuments) {
                const auto asset = QDir(project).relativeFilePath(path);
                if (!mc::Location::fromAsset(asset, "models").isEmpty()) {
                    continue; // Restored after the model catalog is installed.
                } else if (QFileInfo::exists(path) || QFileInfo::exists(nativeDocumentPath(project, path)))
                    openTexture(path);
                else if (baselineCandidate(path)) // a vanilla texture opened but not yet saved
                    openBaselineTexture(QDir(project).relativeFilePath(path), path == preferences.activeDocument);
            }
            for (int i = 0; i < tabs->count(); ++i)
                if (tabPath(tabs->widget(i)) ==
                    preferences.activeDocument)
                    tabs->setCurrentIndex(i);
        }
        if (tabs->count() == 0)
            for (auto path : collection.files)
                if (path.endsWith(".png", Qt::CaseInsensitive)) {
                    openTexture(project + '/' + path);
                    break;
                }
    });
    watcher->setFuture(QtConcurrent::run([root, cancel] {
        QElapsedTimer t;
        t.start();
        auto index = Index::scan(root, cancel);
        return std::pair{std::move(index), t.nsecsElapsed() / 1e6};
    }));
}
void Window::updateAssetEmptyStates() {
    breadcrumb->setVisible(!project.isEmpty());
    assetParent->setVisible(!project.isEmpty() && categories->currentIndex() == 0);
    assetParent->setEnabled(grid->rootIndex().isValid());
    const bool noTree = proxy->rowCount() == 0;
    const bool noGrid = proxy->rowCount(grid->rootIndex()) == 0;
    for (auto button : {previousAssetMatch, nextAssetMatch}) {
        button->setVisible(!project.isEmpty() && !nav.query.isEmpty());
        button->setEnabled(!noTree);
    }
    treeEmpty->setVisible(noTree);
    gridEmpty->setVisible(noGrid);
    if (!noTree && !noGrid)
        return;
    const QString message = project.isEmpty() ? "No resource pack open\n\nCreate or open a pack to browse its textures, models and metadata."
                          : indexBusy && collection.files.isEmpty() ? "Indexing assets…"
                          : !nav.query.isEmpty() ? "No matching assets\n\nClear the search or try a different category."
                          : categories->currentIndex() ? "No assets in this category\n\nChoose another category or browse physical folders."
                                                       : "This folder is empty.";
    treeEmpty->setText(message);
    gridEmpty->setText(message);
}
void Window::setDirectory(QString d) {
    nav.directory = d == "." ? QString() : std::move(d);
    if (baseline.index ? !model->hasDirectory(nav.directory) : !collection.directories.contains(nav.directory))
        nav.directory.clear();
    QSignalBlocker a(tree->selectionModel()), b(grid->selectionModel());
    auto index = proxy->mapFromSource(model->indexFor(nav.directory));
    auto selected = proxy->mapFromSource(model->indexFor(nav.selected));
    if (!nav.query.isEmpty() && !selected.isValid()) {
        // Recursive filtering leaves a chain of parent folders. Reveal the first
        // match in both views without replacing the user's saved navigation.
        selected = adjacentMatch(proxy);
        index = selected.parent();
        nav.selected = selected.data(Qt::UserRole).toString();
        nav.directory = index.data(Qt::UserRole).toString();
    }
    tree->setRootIndex({});
    grid->setRootIndex(index);
    const auto folder = index.data(Qt::UserRole).toString();
    breadcrumb->setText(categories->currentIndex() ? categories->currentText()
                        : folder.isEmpty() ? QString("Project") : QFileInfo(folder).fileName());
    breadcrumb->setToolTip(folder);
    updateAssetEmptyStates();
    grid->setCurrentIndex(selected.parent() == index ? selected : QModelIndex{});
    if (selected.isValid()) {
        for (auto parent = selected.parent(); parent.isValid(); parent = parent.parent())
            tree->expand(parent);
        tree->setCurrentIndex(selected);
        tree->scrollTo(selected);
    } else
        tree->setCurrentIndex({});
}
void Window::setMode(bool g) {
    nav.grid = g;
    browser->setCurrentIndex(g ? 1 : 0);
    for (auto button : assetsDock->findChildren<QPushButton *>())
        if (button->text() == "Tree" || button->text() == "Grid")
            button->setChecked((button->text() == "Grid") == g);
    assetsDock->findChild<QWidget *>("thumbnailControls")->setVisible(g);
    setDirectory(nav.directory);
}
void Window::syncSelection(const QModelIndex &index) {
    if (!index.isValid())
        return;
    beforeAssetSearch.reset();
    auto source = proxy->mapToSource(index);
    nav.selected = model->pathFor(source);
    auto directory = model->isDirectory(source) ? nav.selected : QFileInfo(nav.selected).path();
    setDirectory(directory == "." ? "" : directory);
}
void Window::openAsset(const QModelIndex &index) {
    beforeAssetSearch.reset();
    auto source = proxy->mapToSource(index);
    if (model->isDirectory(source))
        setDirectory(model->pathFor(source));
    else if (model->pathFor(source).endsWith(".png", Qt::CaseInsensitive))
        openTexture(project + '/' + model->pathFor(source));
    else if (!mc::Location::fromAsset(model->pathFor(source), "models").isEmpty() ||
             !mc::Location::fromAsset(model->pathFor(source), "items").isEmpty() ||
             !mc::Location::fromAsset(model->pathFor(source), "blockstates").isEmpty()) {
        openModelAsset(model->pathFor(source));
    } else
        statusBar()->showMessage(
            "This asset type is indexed; editing is limited to PNG and pack metadata");
}
void Window::openTexture(const QString &path) {
    if (!pendingAnimationPairs(path).isEmpty()) recoverAnimationExport(path);
    for (int i = 0; i < tabs->count(); ++i)
        if (tabPath(tabs->widget(i)) == path) {
            tabs->setCurrentIndex(i);
            nav.selected = QDir(project).relativeFilePath(path);
            if (model->indexFor(nav.selected).isValid())
                setDirectory(QFileInfo(nav.selected).path());
            return;
        }
    // A vanilla texture the project does not contain opens as a virtual baseline document.
    if (baselineCandidate(path) && !QFileInfo::exists(path) && !QFileInfo(path).isSymLink() &&
        !QFileInfo::exists(nativeDocumentPath(project, path))) {
        openBaselineTexture(QDir(project).relativeFilePath(path));
        return;
    }
    QString error;
    auto doc = session.open(path, &error);
    if (!doc) {
        statusBar()->showMessage(error);
        return;
    }
    showTextureDocument(doc);
}
void Window::showTextureDocument(const std::shared_ptr<Document> &doc, bool focus) {
    const auto path = doc->path;
    for (int i = 0; i < tabs->count(); ++i)
        if (auto canvas = dynamic_cast<Canvas *>(tabs->widget(i)); canvas && canvas->document == doc) {
            if (focus)
                tabs->setCurrentIndex(i);
            return;
        }
    doc->setHistoryLimits(qint64(preferences.historyMiB) * 1024 * 1024, 2048);
    auto canvas = new Canvas(doc, &metrics, nullptr, &toolState);
    configureCanvas(canvas);
    canvas->grid = preferences.pixelGrid;
    tabs->setTabToolTip(tabs->addTab(canvas, QFileInfo(path).fileName()), path);
    canvas->changed = [this, doc] { session.notify(doc); };

    if (focus)
        tabs->setCurrentWidget(canvas);
    // Once laid out, shrink the initial zoom if the texture would overflow the
    // visible canvas (the default 384 px target ignores the window size).
    QTimer::singleShot(0, canvas, [this, canvas] {
        if (current() != canvas)
            return;
        const auto size = canvas->document->image.size();
        double fit = std::min((canvas->width() - 32.0) / std::max(1, size.width()),
                              (canvas->height() - 56.0) / std::max(1, size.height()));
        if (fit >= 1)
            fit = std::floor(fit); // whole multiples keep texture pixels uniform
        if (fit > 0 && canvas->zoom > fit) {
            canvas->zoom = std::max(0.25, fit);
            canvas->center();
            if (zoomLabel && current() == canvas)
                zoomLabel->setText(QString("%1%").arg(qRound(canvas->zoom * 100)));
        }
    });
    if (focus) {
        nav.selected = QDir(project).relativeFilePath(doc->path);
        if (model->indexFor(nav.selected).isValid())
            setDirectory(QFileInfo(nav.selected).path());
    }
    metrics.count("documents_opened", 1);
    refresh();
}
void Window::refresh() {
    if (revisionTimer) {
        if (session.all().empty())
            revisionTimer->stop();
        else if (!revisionTimer->isActive())
            revisionTimer->start();
    }
    auto canvas = current();
    layersPanel->setDocument(canvas ? canvas->document : nullptr);
    editorRefresh();
    QElapsedTimer animationStage;
    animationStage.start();
    animationRefresh();
    if (canvas && canvas->document->animated())
        metrics.record("animation_timeline_sync", animationStage);
    QElapsedTimer viewportStage;
    viewportStage.start();
    if (canvas) {
        cube->setDocument(canvas->document);
        tabs->setTabText(tabs->indexOf(canvas), documentTabText(canvas, canvas->document->path, tabDirty(canvas)));
        // The badges explain themselves on hover.
        tabs->setTabToolTip(tabs->indexOf(canvas),
                            canvas->document->path +
                                (canvas->document->nativeDocument() && canvas->document->exportModified()
                                     ? QString("\nPNG ↑ — the Minecraft PNG is older than this document "
                                               "(Update Minecraft PNG, Ctrl+Alt+E)")
                                     : QString()) +
                                (documentDirty(*canvas->document) ? QString("\n● — unsaved changes") : QString()));
        if (auto save = findChild<QAction *>("saveCommand"))
            save->setText("Save");
        if (auto saveAs = findChild<QAction *>("saveAsCommand"))
            saveAs->setText(canvas->document->nativeDocument() ? "Export PNG As…" : "Save As…");
        canvas->update();
    } else {
        cube->setDocument({});
    }
    updateInspector();
    updateUnsavedStatus();
    auto page = dynamic_cast<ModelTab *>(tabs->currentWidget());
    if (auto previous = dynamic_cast<ModelTab *>(cube->parentWidget()); previous && previous != page)
        previous->face = cube->selectedFace;
    QElapsedTimer dockSync;
    dockSync.start();
    if (modelPanel)
        modelPanel->setDocument(canvas ? canvas->document : nullptr, canvas);
    metrics.record("document_model_dock_sync", dockSync);
    if (modelPanel)
        modelPanel->setModelTabActive(page != nullptr);
    if (toolBox)
        toolBox->setEnabled(page == nullptr);
    if (toolOptions)
        toolOptions->setEnabled(page == nullptr);
    for (const auto name : {"saveAsCommand", "exportPngCommand"})
        if (auto command = findChild<QAction *>(name))
            command->setEnabled(page == nullptr);
    if (page) {
        const bool moveViewport = cube->parentWidget() != page;
        const bool selectModel = modelPanel->modelAsset() != page->doc->assetPath();
        QElapsedTimer activation;
        if (moveViewport || selectModel)
            activation.start();
        if (moveViewport) {
            page->layout()->addWidget(cube);
            cube->show();
            previewDock->hide();
        }
        if (selectModel) {
            QElapsedTimer modelSync;
            modelSync.start();
            cube->selectedFace = page->face;
            modelPanel->openAsset(page->doc->assetPath(), false);
            metrics.record("model_activation_dock_rebuild", modelSync);
        }
        if (nav.selected != page->doc->assetPath()) {
            nav.selected = page->doc->assetPath();
            setDirectory(QFileInfo(nav.selected).path());
        }
        if (auto save = findChild<QAction *>("saveCommand")) {
            save->setText("Save Model JSON");
            save->setEnabled(true);
        }
        updateModelTabs();
        if (activation.isValid())
            metrics.record("model_tab_activation", activation);
    } else if (previewDock && cube->parentWidget() != previewDock->widget()) {
        previewDock->widget()->layout()->addWidget(cube);
        cube->show();
        previewDock->show();
    }
    if (canvas && canvas->document->animated())
        metrics.record("animation_viewport_refresh", viewportStage);
    syncWelcomeLayout();
}
void Window::action(const QString &name) {
    // Reset to Vanilla history when the asset browser has focus (baseline projects only).
    if ((name == "undo" || name == "redo") && baseline.ref && browserHasFocus() &&
        (name == "redo" ? resetCursor < resetHistory.size() : resetCursor > 0)) {
        baselineHistory(name == "redo");
        return;
    }
    if (auto page = dynamic_cast<ModelTab *>(tabs->currentWidget())) {
        if (name == "undo" || name == "redo") {
            if (!modelPanel->authoringModel(page->doc->assetPath()))
                modelPanel->modelHistory(name == "redo", page->doc);
        } else if (name == "save" || name == "saveNative")
            modelPanel->saveWorkspaceModel(page->doc);
        return;
    }
    // Model JSON history when keyboard focus is in the Models / UV panel (C8).
    if ((name == "undo" || name == "redo") && modelPanel && modelPanel->historyShortcut(name == "redo"))
        return;
    if (current() && current()->uvEditing && (name == "undo" || name == "redo") &&
        current()->uvUndo) {
        current()->uvUndo(name == "redo");
        return;
    }
    if (!current())
        return;
    QElapsedTimer t;
    t.start();
    auto doc = current()->document;
    if ((name.startsWith("save") || name == "exportPng") && current()->hasFloating() &&
        !current()->commitFloating())
        return;
    // Save writes the document into the pack (saving.cpp), including layered and animated documents.
    if (name == "save") {
        saveCurrentToPack();
        metrics.record(name, t);
        return;
    }
    // The first export of a vanilla texture creates its pack folders inside the project.
    if (name == "exportPng" && !doc->animated() && !prepareAssetFolder(doc))
        return;
    if (doc->animated() && name == "saveNative") {
        saveAnimationNative();
        return;
    }
    if (doc->animated() && (name == "exportPng" || name == "saveAs")) {
        exportAnimation(name == "saveAs");
        return;
    }
    if ((name == "undo" || name == "redo") && current()->interactionActive()) {
        // Undo first cancels an unfinished placement, polygon or stroke.
        current()->cancelInteraction();
        refresh();
        return;
    }
    QString error, target;
    Command command = Command::Save;
    if (name == "saveNative")
        command = Command::SaveNative;
    else if (name == "exportPng")
        command = Command::ExportPng;
    else if (name == "undo")
        command = Command::Undo;
    else if (name == "redo")
        command = Command::Redo;
    else if (name == "saveAs") {
        command = Command::SaveAs;
        QFileDialog dialog(this,
                           doc->nativeDocument() ? "Export composite PNG as" : "Save texture as",
                           doc->path, "PNG images (*.png)");
        dialog.setOption(QFileDialog::DontConfirmOverwrite);
        dialog.setAcceptMode(QFileDialog::AcceptSave);
        dialog.setDefaultSuffix("png");
        if (dialog.exec() != QDialog::Accepted || dialog.selectedFiles().isEmpty())
            return;
        target = dialog.selectedFiles().first();
    }
    bool ok = false;
    if (command == Command::SaveAs) {
        auto expected = Revision::read(target);
        for (auto &other : session.all())
            if (other != doc && pathIdentity(other->path) == pathIdentity(target)) {
                QMessageBox::warning(this, "Save As",
                                     "That file is already open in another document");
                return;
            }
        if (expected.exists && QMessageBox::question(this, "Replace destination PNG?",
                                                     "Replace the disk version at " + target +
                                                         " with Nova Studio's current pixels?",
                                                     QMessageBox::Yes | QMessageBox::Cancel,
                                                     QMessageBox::Cancel) != QMessageBox::Yes)
            return;
        ok = doc->saveAsRevision(target, expected, &error);
    } else
        ok = session.dispatch(doc, command, target, false, &error);
    if (!ok) {
        qWarning().noquote() << "Document command failed:" << name << doc->path << error;
        if ((command == Command::ExportPng ||
             (command == Command::Save && !doc->nativeDocument())) &&
            doc->externalChanged())
            conflictDialog();
        else
            QMessageBox::warning(this, "Command failed", error);
    } else if (command == Command::Save || command == Command::SaveAs ||
               command == Command::SaveNative || command == Command::ExportPng) {
        if (!doc->modified())
            recovery->remove(doc->id());
        if (command == Command::ExportPng || !doc->nativeDocument())
            externalRevisions.remove(doc->id());
        baselineSaved(doc);
        statusBar()->showMessage(
            (command == Command::SaveNative || (command == Command::Save && doc->nativeDocument()))
                ? "Editable layers saved · Update Minecraft PNG to export"
                : "Composite PNG saved atomically",
            4000);
    }
    metrics.record(name, t);
    refresh();
}
void Window::persist() {
    if (fresh || qaMode || exercise)
        return;
    if (modelPanel)
        modelPanel->savePreviewState();
    preferences.dark = dark;
    preferences.workspacePreset = preset;
    if (timeline) preferences.animationView = QJsonDocument(timeline->viewSettings()).toJson(QJsonDocument::Compact);
    preferences.gridMode = nav.grid;
    preferences.thumbnailSize = thumbSize;
    preferences.geometry = saveGeometry();
    preferences.layout = currentLayout();
    rememberPresetLayout();
    preferences.projectPath = project;
    preferences.directory = nav.directory;
    preferences.selected = nav.selected;
    preferences.query = nav.query;
    preferences.openDocuments.clear();
    for (int i = 0; i < tabs->count(); ++i)
        preferences.openDocuments.append(tabPath(tabs->widget(i)));
    preferences.activeDocument = tabPath(tabs->currentWidget());
    preferences.recentColors = toolState.recent;
    if (colorPanel)
        preferences.activePalette = colorPanel->activePaletteName();
    {
        QJsonObject brushes;
        for (const auto &info : toolInfos())
            if (toolState.brushes.contains(info.tool))
                brushes[info.id] = toolState.brushPreset(info.tool);
        preferences.toolState = QJsonDocument(QJsonObject{{"schema", 1},
                                                          {"foreground", ops::colorName(toolState.foreground)},
                                                          {"background", ops::colorName(toolState.background)},
                                                          {"tolerance", toolState.tolerance},
                                                          {"smooth_shapes", toolState.smoothShape},
                                                          {"symmetry", int(toolState.symmetry)},
                                                          {"lock_alpha", toolState.lockAlpha},
                                                          {"palette_lock", toolState.paletteLock},
                                                          {"wrap", toolState.wrap},
                                                          {"pixel_perfect", toolState.pixelPerfect},
                                                          {"metric", int(toolState.metric)},
                                                          {"include_alpha", toolState.includeAlpha},
                                                          {"replace_tolerance", toolState.replaceTolerance},
                                                          {"fill_opacity", toolState.fillOpacity},
                                                          {"shape", int(toolState.shape)},
                                                          {"shape_filled", toolState.filled},
                                                          {"shape_thickness", toolState.thickness},
                                                          {"gradient_type", toolState.gradientType},
                                                          {"gradient_steps", toolState.gradientSteps},
                                                          {"gradient_dither", toolState.gradientDither},
                                                          {"brushes", brushes}})
                                    .toJson(QJsonDocument::Compact);
    }
    if (!project.isEmpty() && QFileInfo(project).isDir()) {
        preferences.recentProjects.removeAll(project);
        preferences.recentProjects.prepend(project);
    }
    statusBar()->showMessage(settings.save(preferences) ? "Workspace saved"
                                                        : "Workspace save failed");
    updateRecent();
}
void Window::manageRecent(QString missing) {
    const auto previous = preferences.recentProjects;
    const auto chosen = recentPacksDialog(this, preferences.recentProjects, project, missing);
    if (previous != preferences.recentProjects)
        updateRecent();
    if (!chosen.isEmpty()) {
        pathText->setText(chosen);
        emit pathText->returnPressed();
    }
}
void Window::updateRecent() {
    if (!recentMenu)
        return;
    recentMenu->clear();
    preferences.recentProjects = preferences.recentProjects.mid(0, 10);
    for (const auto &path : std::as_const(preferences.recentProjects)) {
        auto a = recentMenu->addAction(QString(path).replace('&', "&&"));
        a->setProperty("recentPackPath", path);
        connect(a, &QAction::triggered, this, [this, path] {
            if (!QFileInfo(path).isDir()) {
                manageRecent(path);
                return;
            }
            pathText->setText(path);
            emit pathText->returnPressed();
        });
    }
    recentMenu->addSeparator();
    recentMenu->addAction(manageRecentAction);
    recentMenu->setEnabled(!preferences.recentProjects.isEmpty());
}
void Window::restore() {
    if (fresh)
        return;
    QElapsedTimer timer;
    timer.start();
    if (!preferences.geometry.isEmpty())
        restoreGeometry(preferences.geometry);
    // The saved arrangement wins (it includes the user's own adjustments to the
    // last preset); a missing or invalid one falls back to that preset.
    const auto name = presetBox && presetBox->findData(preferences.workspacePreset) >= 0
                          ? preferences.workspacePreset
                          : QString("essentials");
    bool ok = false;
    if (!preferences.layout.isEmpty()) {
        ok = applyLayout(preferences.layout);
        metrics.count("layout_restored", ok ? 1 : 0);
    }
    if (!ok && name != "essentials")
        applyPreset(name, false);
    else if (!ok)
        restoreState(defaultLayout, 1);
    preset = name;
    // The restored arrangement is this workspace's baseline once it has settled.
    QTimer::singleShot(0, this, [this, name] {
        if (preset == name && presetBaseline.isEmpty())
            presetBaseline = preferences.presetLayouts.value(name, currentLayout());
    });
    watchScreens();
    if (presetGroup)
        for (auto a : presetGroup->actions())
            a->setChecked(a->data().toString() == preset);
    if (presetBox) {
        QSignalBlocker block(presetBox);
        presetBox->setCurrentIndex(std::max(0, presetBox->findData(preset)));
    }
    keepOnScreen();
    metrics.record("workspace_restore", timer);
}
void Window::keepOnScreen() {
    QList<QRect> available;
    for (auto screen : QGuiApplication::screens())
        available.append(screen->availableGeometry());
    // Only move when needed: an unconditional setGeometry() forces a native
    // resize round-trip (~125 ms with the OpenGL preview) on every call.
    if (!isMaximized())
        if (const auto target = Settings::visibleGeometry(geometry(), available); target != geometry())
            setGeometry(target);
    for (auto dock : {assetsDock, inspectorDock, previewDock, layersDock, colorsDock, historyDock, animationDock,
                      modelsDock, problemsDock, changesDock})
        if (dock && dock->isFloating())
            if (const auto target = Settings::visibleGeometry(dock->geometry(), available); target != dock->geometry())
                dock->setGeometry(target);
}
// Screens added, removed, resized or rescaled (DPI): keep the window and floating
// panels on an available screen.
void Window::watchScreens() {
    auto check = [this] {
        metrics.count("screen_change_rechecks", 1);
        QTimer::singleShot(0, this, [this] { keepOnScreen(); });
    };
    auto watch = [this, check](QScreen *screen) {
        connect(screen, &QScreen::availableGeometryChanged, this, check);
        connect(screen, &QScreen::logicalDotsPerInchChanged, this, check);
    };
    if (property("novaScreensWatched").toBool())
        return;
    setProperty("novaScreensWatched", true);
    for (auto screen : QGuiApplication::screens())
        watch(screen);
    connect(qApp, &QGuiApplication::screenAdded, this, [watch, check](QScreen *screen) {
        watch(screen);
        check();
    });
    connect(qApp, &QGuiApplication::screenRemoved, this, check);
}
void Window::resetWorkspace() {
    for (auto dock : {assetsDock, inspectorDock, previewDock, layersDock, colorsDock, historyDock, animationDock,
                      modelsDock, problemsDock}) {
        dock->setFloating(false);
        dock->show();
    }
    for (auto bar : {static_cast<QToolBar *>(toolBox), static_cast<QToolBar *>(toolOptions), appBar})
        if (bar)
            bar->show();
    // Product default: every workspace forgets the user's arrangement.
    preferences.presetLayouts.clear();
    applyPreset("essentials", false);
    statusBar()->showMessage("Workspace reset to Essentials");
}
bool Window::confirmClose(Canvas *canvas) {
    if (!canvas)
        return true;
    // A pasted/moved selection is pending user work even on a previously saved
    // document. Commit it before deciding whether a save prompt is necessary.
    if (canvas->hasFloating() && !canvas->commitFloating())
        return false;
    if (!canvas->document->modified())
        return true;
    tabs->setCurrentWidget(canvas);
    auto choice = QMessageBox::question(
        this, "Unsaved texture",
        "Save changes to " + QFileInfo(canvas->document->path).fileName() + "?",
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Save);
    if (choice == QMessageBox::Cancel)
        return false;
    if (choice == QMessageBox::Save) {
        if (canvas->document->animated()) {
            saveAnimationNative();
            return !canvas->document->modified();
        }
        QString error;
        if (!canvas->document->nativeDocument() && !prepareAssetFolder(canvas->document))
            return false;
        if (!session.dispatch(canvas->document, Command::Save, {}, false, &error)) {
            QMessageBox::warning(this, "Save failed", error);
            return false;
        }
    }
    return true;
}
void Window::closeEvent(QCloseEvent *e) {
    if (modelPanel && !modelPanel->confirmClose()) {
        e->ignore();
        return;
    }
    for (int i = 0; i < tabs->count(); ++i)
        if (!confirmClose(dynamic_cast<Canvas *>(tabs->widget(i)))) {
            e->ignore();
            return;
        }
    // The Fabric test client is never stopped without the user's decision.
    if (fabricTest && !fabricTest->confirmShutdown()) {
        e->ignore();
        return;
    }
    if (mcpService)
        mcpService->shutdown();
    ioPool.waitForDone();
    for (auto &doc : session.all())
        recovery->remove(doc->id());
    modelPanel->discardModelRecovery();
    persist();
    if (!telemetry.isEmpty()) {
        qint64 history = 0;
        for (auto &doc : session.all())
            history += doc->historyBytes();
        metrics.count("history_bytes", history);
        metrics.count("thumbnail_cache_bytes", model->cachedBytes());
        metrics.write(telemetry);
    }
    e->accept();
}
void Window::showEvent(QShowEvent *e) {
    QMainWindow::showEvent(e);
    if (first) {
        first = false;
        QTimer::singleShot(0, this, [this] {
            // With a project open, start keyboard focus in the asset tree rather than the
            // project path field: navigation starts where work starts, and an idle window
            // no longer repaints a blinking caret in the toolbar (C8 idle analysis).
            if (!focusWidget() || focusWidget() == pathText) {
                if (!project.isEmpty() && tree)
                    tree->setFocus(Qt::OtherFocusReason);
                else if (auto create = findChild<QPushButton *>("welcomeCreate"))
                    create->setFocus(Qt::OtherFocusReason);
            }
            metrics.samples["first_ui_ms"].append(started.nsecsElapsed() / 1e6);
            if (!telemetry.isEmpty())
                metrics.write(telemetry);
        });
    }
}
} // namespace nova
