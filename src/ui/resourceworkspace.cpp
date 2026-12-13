// SPDX-License-Identifier: GPL-3.0-or-later
#include "batchdialog.h"
#include "creation.h"
#include "jsoneditor.h"
#include "harmonizer_dialog.h"
#include "migrate_dialog.h"
#include "fabric_testing.h"
#include "minecraft_testing.h"
#include "modelpanel.h"
#include "scope.h"
#include "panels.h"
#include "resourcetools.h"
#include "theme.h"
#include "window.h"
#include <QtWidgets>
namespace nova {
void Window::buildResourceTools(QMenu *view) {
    problemsDock = new QDockWidget("Problems", this);
    problemsDock->setObjectName("resourceProblems");
    addDockWidget(Qt::BottomDockWidgetArea, problemsDock);
    problemsDock->hide();
    connect(problemsDock, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        if (visible && !resourceTools)
            showProblems(false);
    });
    view->addAction(problemsDock->toggleViewAction());
    auto menu = menuBar()->addMenu("&Resources");
    menu->setObjectName("menu-Resources");
    auto action = [&](const QString &text, const QString &name, auto callback) {
        auto a = menu->addAction(text);
        a->setObjectName(name);
        connect(a, &QAction::triggered, this, callback);
        return a;
    };
    action("Create Minecraft Asset…", "createResourceAsset", [this] { createResourceAsset(); });
    menu->addSeparator();
    action("Edit Selected Model…", "editResourceModel", [this] { modelPanel->authorModel(); });
    action("Select Pixels Used by Model Faces", "selectModelFacePixels",
           [this] { modelPanel->selectTextureFaces(); });
    action("Restore Model Snapshot…", "restoreModelSnapshot",
           [this] { modelPanel->restoreModel(); });
    menu->addSeparator();
    action("Validate Resources", "validateResources", [this] { showProblems(true); })
        ->setShortcut(QKeySequence("F8"));
    action("Process Model Textures…", "processModelTextures", [this] { modelBatch(); });
    action("Migrate Pack Version…", "migratePackVersion", [this] { migratePackVersion(); });
    action("Related Assets…", "relatedAssets", [this] { showRelatedAssets(); });
    action("MCP Integration…", "mcpAccess", [this] { showMcpAccess(); });
    // Agent Session is user-initiated: nothing runs until it is started from this action.
    action("Agent Session…", "acpSession", [this] { showAgentSession(); });
    menu->addSeparator();
    auto test = action("Test in Minecraft…", "testInMinecraft", [this] { minecraftTesting(false); });
    test->setShortcut(QKeySequence("Ctrl+Shift+M"));
    action("Sync Test Pack", "syncTestPack", [this] { minecraftTesting(true); })
        ->setShortcut(QKeySequence("Ctrl+Alt+M"));
    action("Reload in Minecraft", "reloadMinecraft", [this] { reloadMinecraft(); })
        ->setShortcut(QKeySequence("Ctrl+Alt+R"));
    menu->addSeparator();
    action("Recover Partial Creation…", "recoverAssetCreation", [this] {
        auto path =
            QFileDialog::getOpenFileName(this, "Choose creation journal",
                                         project + "/.nova/creation", "Journal (manifest.json)");
        if (path.isEmpty())
            return;
        auto relative = QDir(project).relativeFilePath(QFileInfo(path).path());
        if (QMessageBox::question(this, "Recover created files",
                                  "Remove only newly created files whose content still matches "
                                  "this journal? Externally changed files are preserved.",
                                  QMessageBox::Yes | QMessageBox::Cancel,
                                  QMessageBox::Cancel) != QMessageBox::Yes)
            return;
        QString e;
        if (!mc::rollbackCreation(project, relative, &e))
            QMessageBox::warning(this, "Recovery stopped", e);
        else {
            fullRescan = true;
            indexDebounce->start(50);
        }
    });
    buildBaselineMenu(menu);
    auto tools = menuBar()->addMenu("&Tools");
    tools->setObjectName("menu-Tools");
    auto harmonizer = tools->addAction("Palette Harmonizer…");
    harmonizer->setObjectName("paletteHarmonizer");
    connect(harmonizer, &QAction::triggered, this, [this] { paletteHarmonizer(); });
}
QStringList Window::unsavedMinecraftOutputs() {
    QStringList names;
    for (const auto &doc : session.all())
        if (doc->minecraftOutputPending())
            names << QDir(project).relativeFilePath(doc->path);
    for (const auto &asset : modelPanel->openModelAssets())
        if (const auto doc = modelPanel->anyModelDocument(asset);
            doc && (doc->modified() || doc->previewing()))
            names << asset;
    return names;
}
// Phase 3-D launcher hand-off (Aurora / official launcher) is dormant: kept,
// tested and reachable only with NOVA_ENABLE_LAUNCHER_HANDOFF=1. Phase 3-D.1's
// Fabric development runtime is the single active pipeline.
bool Window::launcherHandoffEnabled() {
    return qEnvironmentVariableIntValue("NOVA_ENABLE_LAUNCHER_HANDOFF") == 1;
}
void Window::ensureFabricTest() {
    if (!fabricTest) {
        FabricTestDialog::Context context;
        context.projectRoot = [this] { return project; };
        context.packName = [this] { return QFileInfo(project).fileName(); };
        context.unsavedDocuments = [this] { return unsavedMinecraftOutputs(); };
        context.activity = [this](const QString &message) { recordActivity(message); };
        context.openAsset = [this](const QString &path) { openProblemAsset(path); };
        context.preferences = &preferences;
        context.modelLibrary = [this] { return modelPanel ? modelPanel->catalog() : nullptr; };
        fabricTest = new FabricTestDialog(context, this);
        connect(fabricTest, &FabricTestDialog::reloadReported, this,
                [this](const QString &message) { statusBar()->showMessage(message, 8000); });
        connect(fabricTest, &FabricTestDialog::resourceWarningsChanged, this, [this] {
            if (resourceTools)
                resourceTools->setMinecraftWarnings(fabricTest->resourceWarnings());
        });
        if (resourceTools)
            resourceTools->setMinecraftWarnings(fabricTest->resourceWarnings());
    }
}
void Window::minecraftTesting(bool syncOnly) {
    if (project.isEmpty()) {
        statusBar()->showMessage("Open a resource pack to test it in Minecraft", 5000);
        return;
    }
    if (launcherHandoffEnabled())
        return launcherHandoffTesting(syncOnly);
    ensureFabricTest();
    if (!syncOnly) {
        fabricTest->testInMinecraft();
        fabricTest->activateWindow();
        return;
    }
    if (fabricTest->syncPack())
        statusBar()->showMessage(!fabricTest->runtime()->running()
                                     ? "Test pack synced to the Fabric test environment"
                                 : fabricTest->runtime()->companion()->reloading()
                                     ? "Test pack synced — reloading in Minecraft…"
                                     : "Test pack synced — press F3+T in Minecraft to reload",
                                 6000);
}
void Window::reloadMinecraft() {
    QString error = "Minecraft is not running from Nova's test environment.";
    if (fabricTest && fabricTest->reloadInGame(&error))
        statusBar()->showMessage("Reloading in Minecraft…", 6000);
    else
        statusBar()->showMessage(error, 6000);
}
void Window::launcherHandoffTesting(bool syncOnly) {
    if (!minecraftTest) {
        MinecraftTestDialog::Context context;
        context.projectRoot = [this] { return project; };
        context.packName = [this] { return QFileInfo(project).fileName(); };
        context.unsavedDocuments = [this] { return unsavedMinecraftOutputs(); };
        context.activity = [this](const QString &message) { recordActivity(message); };
        context.rememberedTarget = &preferences.minecraftTestTarget;
        minecraftTest = new MinecraftTestDialog(context, this);
    }
    if (syncOnly && !minecraftTest->isVisible()) {
        if (minecraftTest->targets().isEmpty())
            return minecraftTesting(false);
        if (minecraftTest->syncPack())
            statusBar()->showMessage("Test pack synced — press F3+T in Minecraft to reload", 6000);
        return;
    }
    if (syncOnly) {
        minecraftTest->syncPack();
        return;
    }
    minecraftTest->rescan();
    minecraftTest->show();
    minecraftTest->raise();
    minecraftTest->activateWindow();
}
void Window::showProblems(bool validate) {
    if (!resourceTools) {
        resourceTools = new ResourceTools;
        problemsDock->setWidget(resourceTools);
        resourceTools->context = [this] {
            return ResourceContext{project,
                                   modelPanel->modelAsset().isEmpty() ? nav.selected
                                                                      : modelPanel->modelAsset(),
                                   nav.directory,
                                   collection,
                                   modelPanel->catalog(),
                                   modelPanel->documentSources()};
        };
        resourceTools->navigate = [this](const QString &path, int line, const QString &message) {
            openProblemAsset(path, line, message);
        };
        if (fabricTest)
            resourceTools->setMinecraftWarnings(fabricTest->resourceWarnings());
        resourceTools->changed = [this](const QStringList &paths) {
            pendingChanges += paths;
            indexDebounce->start(50);
        };
    }
    problemsDock->show();
    problemsDock->raise();
    if (validate)
        resourceTools->validate();
}
namespace {
void previewProblemSource(QWidget *parent, const QString &path, QIODevice &file, int line, const QString &message) {
    QDialog dialog(parent);
    dialog.setObjectName("problemSourceDialog");
    dialog.setWindowTitle(QFileInfo(path).fileName() + " · Read only");
    auto layout = new QVBoxLayout(&dialog);
    if (!message.isEmpty()) {
        auto explanation = new QLabel;
        explanation->setObjectName("problemSourceMessage");
        explanation->setTextFormat(Qt::PlainText);
        explanation->setWordWrap(true);
        explanation->setTextInteractionFlags(Qt::TextSelectableByMouse);
        explanation->setFont(ui::font(ui::Type::Strong));
        explanation->setText(message);
        layout->addWidget(explanation);
    }
    auto location = ui::hint(path);
    location->setTextFormat(Qt::PlainText);
    location->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(location);
    auto controls = new QHBoxLayout;
    auto search = new QLineEdit;
    search->setObjectName("problemSourceFind");
    search->setAccessibleName("Find in source");
    search->setPlaceholderText("Find in source…");
    search->setClearButtonEnabled(true);
    search->addAction(ui::lineIcon("search"), QLineEdit::LeadingPosition);
    controls->addWidget(search, 1);
    auto previous = ui::iconButton("previous", "Previous match (Shift+Enter)", "problemSourcePrevious");
    auto next = ui::iconButton("next", "Next match (Enter)", "problemSourceNext");
    controls->addWidget(previous);
    controls->addWidget(next);
    auto jump = new QPushButton(QString("Reported line %1").arg(line));
    jump->setObjectName("jumpToIssue");
    jump->setAutoDefault(false);
    jump->setVisible(line > 0);
    controls->addWidget(jump);
    layout->addLayout(controls);
    auto text = new ui::JsonEditor;
    text->setObjectName("problemSource");
    text->setAccessibleName("Read-only source");
    text->setReadOnly(true);
    text->setLineWrapMode(QPlainTextEdit::NoWrap);
    constexpr qint64 limit = 2 * 1024 * 1024;
    text->setPlainText(QString::fromUtf8(file.read(limit)));
    layout->addWidget(text, 1);
    if (!file.atEnd())
        layout->addWidget(ui::hint("Only the first 2 MiB are shown."));
    auto buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    buttons->button(QDialogButtonBox::Close)->setAutoDefault(false);
    auto result = ui::hint({});
    result->setObjectName("problemSourceStatus");
    auto footer = new QHBoxLayout;
    footer->addWidget(result, 1);
    footer->addWidget(buttons);
    layout->addLayout(footer);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    const auto showLine = [=] {
        result->setText(QString("Line %1 of %2").arg(text->textCursor().blockNumber() + 1).arg(text->blockCount()));
    };
    QObject::connect(text, &QPlainTextEdit::cursorPositionChanged, &dialog, showLine);
    showLine();
    if (line > 0) {
        auto block = text->document()->findBlockByNumber(line - 1);
        jump->setEnabled(block.isValid());
        if (block.isValid()) {
            text->markLine(line);
            QObject::connect(jump, &QPushButton::clicked, &dialog, [=] {
                text->setTextCursor(QTextCursor(block));
                text->centerCursor();
                text->setFocus();
                showLine();
            });
            QTimer::singleShot(0, jump, &QPushButton::click);
        } else
            result->setText("The reported line is outside this preview.");
    }
    auto find = [=](bool backwards) {
        if (search->text().isEmpty())
            return;
        const auto flags = backwards ? QTextDocument::FindBackward : QTextDocument::FindFlags{};
        auto hit = text->document()->find(search->text(), text->textCursor(), flags);
        if (hit.isNull()) {
            const int from = backwards ? text->document()->characterCount() - 1 : 0;
            hit = text->document()->find(search->text(), from, flags);
        }
        if (hit.isNull())
            result->setText("No matches in this preview.");
        else {
            text->setTextCursor(hit);
            text->centerCursor();
            showLine();
        }
    };
    previous->setEnabled(false);
    next->setEnabled(false);
    QObject::connect(search, &QLineEdit::textChanged, &dialog, [=](const QString &query) {
        previous->setEnabled(!query.isEmpty());
        next->setEnabled(!query.isEmpty());
        showLine();
    });
    QObject::connect(next, &QToolButton::clicked, &dialog, [=] { find(false); });
    QObject::connect(previous, &QToolButton::clicked, &dialog, [=] { find(true); });
    QObject::connect(search, &QLineEdit::returnPressed, &dialog,
                     [=] { find(QApplication::keyboardModifiers().testFlag(Qt::ShiftModifier)); });
    auto focus = new QShortcut(QKeySequence::Find, &dialog);
    QObject::connect(focus, &QShortcut::activated, search, [search] {
        search->setFocus();
        search->selectAll();
    });
    dialog.resize(680, 500);
    dialog.exec();
}
} // namespace

void Window::openProblemAsset(const QString &path, int line, const QString &message) {
    mcp::Scope scope(project);
    auto file = scope.open(path);
    const bool standardAsset = mcp::logicalAsset(path);
    if (!file && !standardAsset && !project.isEmpty()) {
        // Explicit paths from the log may refer to an overlay's assets.
        QString absolute;
        if (mc::safeDestination(project, path, &absolute, nullptr) &&
            QFileInfo(absolute).isFile()) {
            auto input = std::make_unique<QFile>(absolute);
            if (input->open(QIODevice::ReadOnly))
                file = std::move(input);
        }
    }
    if (!file) {
        statusBar()->showMessage("This reference has no available local asset", 5000);
        return;
    }
    nav.selected = path;
    setDirectory(QFileInfo(path).path());
    if (path.endsWith(".png")) {
        file.reset();
        if (standardAsset)
            openRelatedAsset(path);
        else
            openTexture(project + '/' + path);
    } else if (!line && modelPanel->catalog()->failure(path).isEmpty() &&
               (!mc::Location::fromAsset(path, "models").isEmpty() ||
                !mc::Location::fromAsset(path, "items").isEmpty() ||
                !mc::Location::fromAsset(path, "blockstates").isEmpty())) {
        file.reset();
        openModelAsset(path);
    } else
        previewProblemSource(this, path, *file, line, message);
}
bool Window::createResourceAsset(const QString &sourceTexture, const QImage &artwork,
                                 const std::function<bool()> &canCreate) {
    ResourceContext c{project, sourceTexture.isEmpty() ? nav.selected : sourceTexture,
                      nav.directory, collection, modelPanel->catalog()};
    auto conflict = [this, root = project, canCreate](const QString &path) -> QString {
        if (project != root)
            return "The active pack changed. Reopen Create Minecraft Asset.";
        if (canCreate && !canCreate())
            return "The original editing session is no longer connected.";
        const auto absolute = root + '/' + path;
        if (path.endsWith(".png")) {
            for (const auto &doc : session.all())
                if (doc->path.compare(absolute, Qt::CaseInsensitive) == 0)
                    return "An open texture already uses " + path;
            const auto editable = nativeDocumentPath(root, absolute);
            if (editable.isEmpty() || QFileInfo::exists(editable) || QFileInfo::exists(absolute + ".mcmeta"))
                return "Check the editable source and animation metadata for " + path;
        }
        if (modelPanel->openModelAssets().contains(path, Qt::CaseInsensitive))
            return "An open model already uses " + path;
        return {};
    };
    return createAssetDialog(c, this, model, !sourceTexture.isEmpty(), artwork, conflict,
                             [this](const QStringList &paths, const QString &open) {
        pendingChanges += paths;
        indexDebounce->start(25);
        modelPanel->catalog()->refreshLocal(paths);
        statusBar()->showMessage(paths.size() == 1 ? "Created " + paths.first()
                                                   : QString("Created %1 files").arg(paths.size()), 6000);
        if (open.endsWith(".png"))
            openTexture(project + '/' + open);
        else if (!open.isEmpty())
            openModelAsset(open);
    });
}
void Window::paletteHarmonizer() {
    if (project.isEmpty()) {
        statusBar()->showMessage("Open a resource pack to harmonize its palette", 5000);
        return;
    }
    HarmonizerDialog::Context context;
    context.root = project;
    context.files = collection.files;
    context.selected = nav.selected;
    // Textures with unsaved edits are never overwritten from their older files.
    context.openDocuments = [this] {
        QStringList open;
        for (const auto &doc : session.all())
            if (doc->modified() || doc->exportModified())
                open << QDir::cleanPath(doc->path);
        return open;
    };
    context.changed = [this](const QStringList &paths) {
        pendingChanges += paths;
        indexDebounce->start(50);
    };
    HarmonizerDialog dialog(context, this);
    dialog.exec();
}
void Window::migratePackVersion() {
    if (project.isEmpty()) {
        statusBar()->showMessage("Open a resource pack to migrate it", 5000);
        return;
    }
    MigrateDialog::Context context;
    context.root = project;
    // Files with unsaved edits are listed for review, never rewritten under an open document.
    context.blocked = [this] {
        QStringList files = unsavedMinecraftOutputs();
        for (const auto &doc : session.all())
            if (doc->modified())
                files << QDir(project).relativeFilePath(doc->path);
        return files;
    };
    context.currentTarget = [this] { return modelPanel->catalog()->version(); };
    context.setTarget = [this](const QString &version) { modelPanel->setMinecraftVersion(version); };
    context.changed = [this](const QStringList &paths) {
        pendingChanges += paths;
        fullRescan = true;
        indexDebounce->start(50);
    };
    MigrateDialog dialog(context, this);
    dialog.exec();
}
void Window::modelBatch() {
    auto library = modelPanel->catalog();
    auto asset = modelPanel->modelAsset();
    if (!library || asset.isEmpty()) {
        statusBar()->showMessage("Select a model in Models / UV first", 5000);
        return;
    }
    QStringList scopes{"Textures used by this model",
                       "Textures used by model and dependent family"};
    bool ok = false;
    auto selected = QInputDialog::getItem(
        this, "Model texture scope", "Choose explicit texture dependencies", scopes, 0, false, &ok);
    if (!ok)
        return;
    auto textures = mc::modelTextureScope(*library, asset, selected == scopes[1]);
    QStringList editable;
    for (const auto &t : textures)
        if (library->editable(t))
            editable << t;
    if (editable.isEmpty()) {
        statusBar()->showMessage("No editable local textures in this dependency scope", 5000);
        return;
    }
    BatchContext c;
    c.root = project;
    c.files = editable;
    c.fixedScopeName =
        selected == scopes[1] ? "Selected model family textures" : "Selected model textures";
    c.presets = &presets;
    c.palette = colorPanel->activePalette();
    c.paletteText = [this] { return colorPanel->activePaletteText(); };
    c.sourceGuard = [this, editable] {
        for (const auto &doc : session.all())
            if (editable.contains(QDir(project).relativeFilePath(doc->path)) &&
                (doc->modified() || doc->exportModified()))
                return QString("Save editable changes and update Minecraft PNGs before processing "
                               "this model's saved textures.");
        return QString();
    };
    BatchDialog dialog(c, this);
    dialog.setWindowTitle("Model textures · " + asset);
    dialog.setScope(batch::Scope::Pack, {});
    dialog.exec();
}
} // namespace nova
