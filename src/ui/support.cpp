// SPDX-License-Identifier: GPL-3.0-or-later
#include "window.h"
#include "build_identity.h"
#include "diagnostics.h"
#include "legal.h"
#include "theme.h"
#include "updater.h"
#include <QtWidgets>
#include <algorithm>

namespace nova {
namespace {
struct GuideTopic {
    QString title, body;
    QString panel = {};
};
const GuideTopic topics[] = {
    {"Start with a resource pack",
     "Choose <b>File → New Resource Pack</b> and pick a Minecraft Java version. To edit an existing pack, "
     "use <b>Open Resource Pack</b> and choose the folder containing <b>pack.mcmeta</b>. If you moved a "
     "pack, use <b>Recent Projects → Manage Recent Packs → Locate folder</b>."},
    {"Find an asset or open tab",
     "Type a name or folder in <b>Search assets</b>. Press <b>Enter</b> to open the match or <b>Esc</b> "
     "to clear the filter. <b>Ctrl+P</b> switches between open tabs. Type <b>unsaved</b> to find your edits. "
     "Right-click a tab to reveal it in Assets, copy its Minecraft ID or close other saved tabs. "
     "Tabs with unsaved changes stay open. Press <b>Ctrl+Shift+T</b> "
     "to reopen the last closed tab from its saved version.", "assets"},
    {"Edit and save",
     "Double-click a PNG in Assets. Press <b>B</b> for the pencil or <b>E</b> for the eraser. "
     "<b>Ctrl+Z</b> undoes a change and <b>Ctrl+Y</b> redoes it. <b>Ctrl+S</b> saves the texture and "
     "keeps an editable source for layers and animations. <b>File → Save All</b> (<b>Ctrl+Alt+Shift+S</b>) "
     "saves all open documents. The status bar shows how many have unsaved changes."},
    {"Work with layers",
     "Each preview in <b>Layers</b> shows the pixels on that layer. Click the eye to show or hide it. "
     "Drag one layer to reorder it or press <b>F2</b> to rename it. Right-click a row for <b>Move Layer to Top</b> or "
     "<b>Move Layer to Bottom</b>. To edit several layers together, hold <b>Ctrl</b> while selecting "
     "their rows, then choose <b>Transform Selected Layers…</b>.", "layers"},
    {"Return to a saved step",
     "Choose a step in <b>History</b> to see the texture at that point. <b>Go to saved</b> returns "
     "to your last save. Press <b>Ctrl+Y</b> to redo a later step. A new edit replaces later steps, "
     "so the saved step may no longer be available.", "history"},
    {"Choose colours and save palettes",
     "In <b>Colours</b>, click a swatch to paint with it or right-click to set the background. "
     "Use the arrow keys, then <b>Enter</b> or <b>Shift+Enter</b> for the same choices. "
     "<b>Ctrl+C</b> copies a focused swatch. <b>Copy hex</b> copies the foreground colour, "
     "including transparency. Choose <b>Save as palette…</b> beside <b>Recent</b> to keep your last "
     "16 colours. The palette menu can also extract colours from your image.", "colors"},
    {"Time an animation",
     "Choose <b>Animation → New Animated Texture…</b> for transparent frames, or "
     "<b>Convert Current Texture to Animation</b> to use the open texture. On the timeline, "
     "<b>Ctrl</b>-click individual entries or <b>Shift</b>-click a range. Type a duration in "
     "<b>Entry</b> to time them together. One tick is 50 ms. Enter <b>0</b> to use the default. "
     "<b>Mixed</b> means the selected entries have different settings. <b>Ctrl+Enter</b> plays or pauses. "
     "<b>Total</b> counts repeats at normal game speed."},
    {"Export a Minecraft animation",
     "Choose <b>Animation → Export Minecraft Animation…</b>. Change <b>Columns</b> to arrange the frames. "
     "Click a frame in <b>Spritesheet</b> to enlarge it. Click again to see the whole sheet. "
     "Stripes mark unused cells. Review the generated JSON in <b>Metadata</b>. "
     "If the files changed on disk, use <b>Change destination…</b> to export a copy. "
     "<b>Export pair</b> writes the PNG and its .mcmeta file. Save the editable source to keep your layers."},
    {"Use vanilla textures as a baseline",
     "When you create a pack, choose <b>Use vanilla textures as baseline</b>. Nova downloads the official "
     "Minecraft Java client from Mojang once and caches its textures locally. They appear dimmed in Assets. "
     "Edit and save one to add it to your pack. <b>Resources → Vanilla Baseline → Reset to Vanilla</b> "
     "removes your version. Press <b>Ctrl+Z</b> in Assets to undo the reset. Exports include only your own files."},
    {"Check models and fix problems",
     "Open a model JSON file in Assets and choose the target version in <b>Models / UV</b>. "
     "Check the final result in Minecraft. Press <b>F8</b> to validate resources. In <b>Problems</b>, "
     "filter by filename, severity or <b>Safe fixes</b>. Applying safe fixes with a filter affects only "
     "matching issues. <b>Undo last fix</b> restores the previous files."},
    {"Apply a filter to multiple textures",
     "Tune an adjustment or filter and choose <b>Use in batch…</b>. This transfers the settings "
     "and leaves your canvas unchanged. Check the target folder and operations in <b>Batch Processor</b> "
     "(<b>Ctrl+Alt+B</b>). Batches start with saved PNGs, without your canvas selection. "
     "Choose <b>Preview samples</b>, then <b>Dry run</b> to check the files. Review the destinations "
     "before choosing <b>Run batch</b>."},
    {"Create a linked block or item",
     "Choose <b>Resources → Create Minecraft Asset…</b> and pick <b>Block set</b> or <b>Item set</b>. "
     "Enter the ID of an existing block or item. Select each file to preview its JSON or pixels. "
     "To reuse your artwork, right-click a saved PNG in Assets or its tab and choose "
     "<b>Create Set from Texture…</b>. Use <b>Browse…</b> or <b>Alt+Down</b> in a reference field "
     "to choose a pack texture or model. Press <b>F8</b> after creation to check references."},
    {"Trace related assets",
     "Choose <b>Resources → Related Assets…</b> to see which models use a texture or follow model references. "
     "Search the list and choose <b>Explore links</b> to follow a reference without changing tabs. "
     "<b>Back</b> restores your last search and selection. For a missing PNG, <b>Create texture…</b> "
     "fills in the ID from the reference."},
    {"Prepare an agent task",
     "Open <b>Resources → Agent Session…</b> and connect an agent. Choose <b>Tasks…</b> to plan pixel art, "
     "retexture an open file, recolour several textures, find related assets or check the pack. "
     "<b>Use in message</b> lets you review the request before sending. Sessions start read-only. "
     "<b>Review in chat</b> displays the drawing directly in the reply. With editing allowed, you can "
     "open it as a draft or ask the agent to save a new PNG. For small textures, "
     "<b>Include open texture as a reference</b> shares the visible frame, including unsaved edits. "
     "Choose <b>Return to editor</b> to keep the session running. The <b>Agent</b> button in the status "
     "bar shows the access level and reopens the conversation."},
    {"Arrange your workspace",
     "Choose a workspace in the application bar to arrange panels for textures, animation, models or UV editing. "
     "Your documents stay open. Use <b>View → Panels</b> to show or hide a panel, or "
     "<b>View → Workspace → Reset Workspace</b> to restore the default layout."},
    {"Find commands and settings",
     "Press <b>Ctrl+K</b> or <b>Ctrl+Shift+P</b> to search commands, tools, settings, workspaces and assets. "
     "Use <b>Ctrl+Tab</b> to change categories. <b>Ctrl+/</b> lists keyboard shortcuts. "
     "Search by command, menu or key. Press <b>Esc</b> to clear the search. "
     "Open <b>Edit → Preferences</b> to change settings."},
    {"Recover work and export diagnostics",
     "After an unexpected exit, reopen the same pack to recover unsaved work. Nova checks disk revisions before "
     "saving. <b>Help → Export local diagnostics</b> writes version and system information with recent messages. "
     "Review the file for private paths before sharing. Nova does not upload it automatically."},
};
QStringList guideTerms(QString query) {
    auto terms = query.toLower().replace("color", "colour").simplified().split(' ', Qt::SkipEmptyParts);
    terms.removeDuplicates();
    return terms;
}
} // namespace

void Window::buildSupportMenu() {
    auto help = menuBar()->addMenu("&Help");
    help->setObjectName("menu-Help");
    auto guide = help->addAction("Getting started", QKeySequence::HelpContents);
    guide->setObjectName("gettingStartedCommand");
    connect(guide, &QAction::triggered, this, [this] {
        if (auto open = findChild<QDialog *>("gettingStartedDialog")) {
            open->showNormal();
            open->raise();
            open->activateWindow();
            return;
        }
        auto dialog = new QDialog(this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setObjectName("gettingStartedDialog");
        dialog->setWindowTitle("Getting started · Nova Studio");
        auto layout = new QVBoxLayout(dialog);
        auto filter = ui::filterField(dialog, "guideSearch", "Search getting started topics",
                                      "Search topics, tools or shortcuts…");
        auto topicBox = new QComboBox;
        topicBox->setObjectName("guideTopic");
        topicBox->setAccessibleName("Browse guide topics");
        topicBox->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        topicBox->setMinimumContentsLength(15);
        auto controls = new QHBoxLayout;
        controls->addWidget(filter, 3);
        controls->addWidget(topicBox, 2);
        layout->addLayout(controls);
        auto text = new QTextBrowser;
        text->document()->setDocumentMargin(ui::SpaceXL);
        text->setAccessibleName("Getting started guide");
        layout->addWidget(text);
        auto buttons = new QDialogButtonBox(QDialogButtonBox::Close);
        buttons->button(QDialogButtonBox::Close)->setAutoDefault(false);
        auto panel = buttons->addButton("Show panel", QDialogButtonBox::ActionRole);
        panel->setObjectName("guideOpenPanel");
        panel->setAutoDefault(false);
        const auto updatePanel = [this, panel] {
            const auto name = panel->property("panel").toString();
            auto dock = name.isEmpty() ? nullptr : findChild<QDockWidget *>(name);
            if (dock)
                panel->setText("Show " + dock->windowTitle());
            panel->setVisible(dock && (!project.isEmpty() || tabs->count() > 0));
        };
        connect(appBar, &QToolBar::visibilityChanged, panel, updatePanel);
        auto render = [text, filter, topicBox, panel, updatePanel] {
            QString html;
            const int selected = topicBox->currentIndex();
            const int count = topicBox->count() - 1;
            const GuideTopic *single = nullptr;
            for (int i = 1; i <= count; ++i) {
                if (selected > 0 && selected != i)
                    continue;
                const auto &topic = topics[topicBox->itemData(i).toInt()];
                html += "<h3>" + topic.title + "</h3><p>" + topic.body + "</p>";
                if (selected > 0 || count == 1)
                    single = &topic;
            }
            text->setHtml(html.isEmpty() ? "<h3>No matching topics</h3>Try a shorter search or clear the field." : html);
            QList<QTextEdit::ExtraSelection> matches;
            for (const auto &term : guideTerms(filter->text())) {
                auto cursor = text->document()->find(term);
                while (!cursor.isNull()) {
                    QTextEdit::ExtraSelection match;
                    match.cursor = cursor;
                    match.format.setBackground(ui::current().selection);
                    match.format.setForeground(ui::current().selectionText);
                    matches.append(match);
                    cursor = text->document()->find(term, cursor);
                }
            }
            text->setExtraSelections(matches);
            panel->setProperty("panel", single ? single->panel : QString());
            updatePanel();
        };
        QStringList plain;
        for (const auto &topic : topics)
            plain.append(topic.title + ' ' + QTextDocumentFragment::fromHtml(topic.body).toPlainText());
        auto search = [topicBox, render, plain](const QString &query) {
            const QSignalBlocker block(topicBox);
            topicBox->clear();
            topicBox->addItem("All topics");
            const auto terms = guideTerms(query);
            for (int i = 0; i < int(std::size(topics)); ++i) {
                if (std::all_of(terms.begin(), terms.end(), [&](const auto &term) {
                        return plain[i].contains(term, Qt::CaseInsensitive);
                    }))
                    topicBox->addItem(topics[i].title, i);
            }
            const int count = topicBox->count() - 1;
            topicBox->setItemText(0, QString(terms.isEmpty() ? "All topics (%1)" : "Matches (%1)").arg(count));
            topicBox->setEnabled(count > 0);
            render();
        };
        connect(panel, &QPushButton::clicked, dialog, [this, panel, dialog] {
            if (project.isEmpty() && !tabs->count())
                return;
            if (auto dock = findChild<QDockWidget *>(panel->property("panel").toString())) {
                dialog->close();
                dock->show();
                dock->raise();
            }
        });
        connect(topicBox, &QComboBox::currentIndexChanged, text, render);
        connect(filter, &QLineEdit::textChanged, text, search);
        search({});
        auto keys = buttons->addButton("Keyboard Shortcuts…", QDialogButtonBox::ActionRole);
        keys->setAutoDefault(false);
        connect(keys, &QPushButton::clicked, this, &Window::shortcutsDialog);
        connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::close);
        layout->addWidget(buttons);
        dialog->resize(560, 540);
        dialog->show();
    });
    auto shortcuts = help->addAction("Keyboard Shortcuts…");
    shortcuts->setObjectName("keyboardShortcutsCommand");
    shortcuts->setShortcut(QKeySequence("Ctrl+/"));
    shortcuts->setProperty("novaIcon", "keyboard");
    connect(shortcuts, &QAction::triggered, this, &Window::shortcutsDialog);
    help->addSeparator();
    auto exportAction = help->addAction("Export local diagnostics…");
    exportAction->setObjectName("exportDiagnosticsCommand");
    exportAction->setStatusTip("Save version, system information and recent logs; may include file paths");
    connect(exportAction, &QAction::triggered, this, [this] {
        const auto file = QFileDialog::getSaveFileName(this, "Export local diagnostics · may contain file paths",
                                                      "nova-diagnostics.json", "JSON (*.json)");
        if (file.isEmpty()) return;
        QString error;
        if (!diagnostics::exportReport(file, &error))
            QMessageBox::warning(this, "Diagnostic export failed", file + "\n" + error);
        else
            statusBar()->showMessage("Diagnostics saved locally · review before sharing", 5000);
    });
    updater = new Updater(this, settings.fileName());
    auto updates = help->addAction("Check for Updates…");
    updates->setObjectName("checkUpdatesCommand");
    updates->setStatusTip("Look for a newer Nova Studio release on GitHub");
    connect(updates, &QAction::triggered, updater, [this] { updater->check(true); });
    auto licenses = help->addAction("Licenses and Source Code…");
    licenses->setObjectName("licensesCommand");
    licenses->setStatusTip("Nova Studio's license (GNU GPL v3 or later), third-party notices and source code");
    connect(licenses, &QAction::triggered, this, [this] { legal::createLicensesDialog(this)->show(); });
    auto about = help->addAction("About Nova Studio");
    about->setObjectName("aboutCommand");
    connect(about, &QAction::triggered, this, [this] {
        auto box = new QMessageBox(QMessageBox::NoIcon, "About Nova Studio",
                                   QString("Nova Studio %1\nBuild %2 · Qt %3")
                                       .arg(AppVersion, BuildRevision, qVersion()),
                                   QMessageBox::Close, this);
        box->setObjectName("aboutDialog");
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->setIconPixmap(windowIcon().pixmap(64, 64));
        box->setInformativeText(legal::notice());
        auto more = box->addButton("Licenses and Source Code…", QMessageBox::ActionRole);
        more->setObjectName("aboutLicensesButton");
        connect(more, &QPushButton::clicked, this, [this] { legal::createLicensesDialog(this)->show(); });
        box->open();
    });
}

void Window::startUpdates() {
    // After the first paint, so the check never delays startup.
    QTimer::singleShot(3000, updater, [this] { updater->startup(preferences.checkUpdates); });
}
}
