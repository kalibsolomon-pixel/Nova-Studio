// SPDX-License-Identifier: GPL-3.0-or-later
#include "projectdialogs.h"
#include "baseline_ui.h"
#include "core.h"
#include "jsoneditor.h"
#include "theme.h"
#include <QtConcurrent>
#include <QtWidgets>
namespace nova {
namespace {
constexpr int RecentMissing = Qt::UserRole + 3;
class RecentPackDelegate final : public QStyledItemDelegate {
  public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter *p, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        const auto &t = ui::current();
        const bool selected = option.state & QStyle::State_Selected;
        const bool hover = option.state & QStyle::State_MouseOver;
        const auto rect = option.rect.adjusted(0, ui::SpaceXS, 0, -ui::SpaceXS);
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        p->setBrush(selected ? t.accentMuted : hover ? t.raised : t.window);
        p->setPen(option.state & QStyle::State_HasFocus ? QPen(t.accent) : QPen(Qt::NoPen));
        p->drawRoundedRect(QRectF(rect).adjusted(1, 1, -1, -1), ui::RadiusS, ui::RadiusS);
        const int icon = ui::IconSize;
        const auto glyph = index.data(RecentMissing).toBool() ? ui::lineIcon("error", t.warning)
                                                              : ui::lineIcon("folder");
        glyph.paint(p, QRect(rect.left() + ui::SpaceXL, rect.center().y() - icon / 2, icon, icon));
        const auto text = rect.adjusted(ui::SpaceXL + icon + ui::SpaceXL, ui::SpaceL, -ui::SpaceXL, -ui::SpaceL);
        const int line = QFontMetrics(option.font).lineSpacing();
        p->setFont(ui::font(ui::Type::Strong));
        p->setPen(t.text);
        p->drawText(text.adjusted(0, 0, 0, -(text.height() - line)), Qt::AlignVCenter,
                    QFontMetrics(p->font()).elidedText(index.data(Qt::UserRole + 1).toString(), Qt::ElideRight, text.width()));
        p->setFont(option.font);
        p->setPen(t.muted);
        p->drawText(text.adjusted(0, line + ui::SpaceXS, 0, 0), Qt::AlignVCenter,
                    QFontMetrics(option.font).elidedText(index.data(Qt::UserRole + 2).toString(), Qt::ElideMiddle,
                                                        text.width()));
        p->restore();
    }
};
} // namespace
QListWidget *recentPackList() {
    auto list = new QListWidget;
    list->setAccessibleName("Recent packs");
    list->setFrameShape(QFrame::NoFrame);
    list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list->setMouseTracking(true);
    list->setItemDelegate(new RecentPackDelegate(list));
    return list;
}
void addRecentPack(QListWidget *list, const QString &path) {
    auto name = QFileInfo(path).fileName();
    if (name.isEmpty())
        name = QDir::toNativeSeparators(path);
    // The home folder reads as "~", so the part of the path that differs stays visible.
    auto shown = QDir::toNativeSeparators(path);
    const auto home = QDir::toNativeSeparators(QDir::homePath());
    if (shown.startsWith(home + QDir::separator(), Qt::CaseInsensitive))
        shown = '~' + shown.mid(home.size());
    auto item = new QListWidgetItem(name + '\n' + shown, list);
    item->setData(Qt::UserRole, path);
    item->setData(Qt::UserRole + 1, name);
    item->setData(Qt::UserRole + 2, shown);
    item->setToolTip("Open pack: " + QDir::toNativeSeparators(path));
    item->setSizeHint({0, 2 * list->fontMetrics().lineSpacing() + 2 * ui::SpaceL + 2 * ui::SpaceXS});
}

QString recentPacksDialog(QWidget *parent, QStringList &paths, const QString &active, QString missing) {
    QDialog dialog(parent);
    dialog.setWindowTitle("Recent packs");
    dialog.setObjectName("recentPacksDialog");
    auto layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(ui::SpaceXL, ui::SpaceXL, ui::SpaceXL, ui::SpaceXL);
    layout->setSpacing(ui::SpaceL);
    auto message = ui::hint({});
    message->setObjectName("recentPackMessage");
    message->setTextFormat(Qt::PlainText);
    layout->addWidget(message);
    auto list = recentPackList();
    list->setObjectName("recentPackList");
    layout->addWidget(list, 1);
    auto empty = ui::emptyState("No recent packs", nullptr, "folder");
    empty->setObjectName("recentPacksEmpty");
    layout->addWidget(empty, 1);
    QSet<QString> unavailablePaths;
    if (!missing.isEmpty())
        unavailablePaths.insert(missing);
    struct ListChange {
        QStringList paths;
        int row;
    };
    QList<ListChange> history;
    auto undo = new QPushButton(ui::lineIcon("undo"), "Undo");
    undo->setObjectName("undoRecentChange");
    undo->setAutoDefault(false);
    undo->setShortcut(QKeySequence::Undo);
    undo->setToolTip("Undo the last removal or folder change (Ctrl+Z)");
    auto buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    auto locate = buttons->addButton("Locate folder…", QDialogButtonBox::ActionRole);
    auto remove = buttons->addButton("Remove from list", QDialogButtonBox::ActionRole);
    auto open = buttons->addButton("Open pack", QDialogButtonBox::AcceptRole);
    locate->setObjectName("locateRecentPack");
    remove->setObjectName("removeRecentPack");
    open->setObjectName("openRecentPack");
    ui::setPrimary(open);
    open->setDefault(true);
    auto footer = new QHBoxLayout;
    footer->addWidget(undo);
    footer->addStretch();
    footer->addWidget(buttons);
    layout->addLayout(footer);
    const auto selected = [list] {
        return list->currentItem() ? list->currentItem()->data(Qt::UserRole).toString() : QString();
    };
    const auto refresh = [&] {
        const auto path = selected();
        const bool current = !path.isEmpty() && path == active;
        const bool editable = !path.isEmpty() && !current;
        list->setVisible(!paths.isEmpty());
        empty->setVisible(paths.isEmpty());
        empty->setText(history.isEmpty() ? "No recent packs" : "No recent packs\n\nPress Ctrl+Z to restore the last entry.");
        undo->setEnabled(!history.isEmpty());
        locate->setEnabled(editable);
        remove->setEnabled(editable);
        const bool unavailable = list->currentItem() && list->currentItem()->data(RecentMissing).toBool();
        open->setEnabled(editable && !unavailable);
        message->setText(current ? "This pack is already open. Close it before changing its entry."
                         : unavailable ? "Folder unavailable. Locate the pack or remove it from this list."
                                       : "Changing this list leaves your pack files untouched.");
    };
    const auto rebuild = [&](int row) {
        const QSignalBlocker block(list);
        list->clear();
        for (const auto &path : std::as_const(paths)) {
            addRecentPack(list, path);
            if (unavailablePaths.contains(path))
                list->item(list->count() - 1)->setData(RecentMissing, true);
        }
        list->setCurrentRow(std::min(row, list->count() - 1));
        refresh();
    };
    QObject::connect(list, &QListWidget::currentRowChanged, &dialog, refresh);
    QObject::connect(undo, &QPushButton::clicked, &dialog, [&] {
        if (history.isEmpty())
            return;
        const auto change = history.takeLast();
        paths = change.paths;
        rebuild(change.row);
        list->setFocus();
    });
    QObject::connect(remove, &QPushButton::clicked, &dialog, [&] {
        const int row = list->currentRow();
        history.append({paths, row});
        paths.removeAt(row);
        rebuild(row);
        if (paths.isEmpty())
            undo->setFocus();
    });
    QObject::connect(locate, &QPushButton::clicked, &dialog, [&] {
        auto folder = QFileDialog::getExistingDirectory(&dialog, "Locate resource pack");
        if (folder.isEmpty())
            return;
        folder = QDir(folder).canonicalPath();
        if (folder.isEmpty())
            return;
        const auto row = list->currentRow();
        if (folder != selected())
            history.append({paths, row});
        paths.removeAt(row);
        paths.removeAll(folder);
        paths.insert(std::min(row, int(paths.size())), folder);
        unavailablePaths.remove(folder);
        rebuild(row);
    });
    QObject::connect(list, &QListWidget::itemActivated, open, &QPushButton::click);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(open, &QPushButton::clicked, &dialog, [&] {
        if (QFileInfo(selected()).isDir())
            dialog.accept();
        else {
            unavailablePaths.insert(selected());
            list->currentItem()->setData(RecentMissing, true);
            refresh();
            locate->setFocus();
        }
    });
    rebuild(std::max(0, int(paths.indexOf(missing))));
    list->setFocus();
    const int rowHeight = list->count() ? list->item(0)->sizeHint().height() : ui::RowHeight;
    dialog.resize(560, std::clamp(list->count(), 2, 6) * rowHeight + 4 * ui::SpaceXL +
                           buttons->sizeHint().height() + message->fontMetrics().lineSpacing());
    return dialog.exec() == QDialog::Accepted ? selected() : QString();
}

NewPackResult newProjectDialog(QWidget *parent) {
    QDialog dialog(parent);
    dialog.setWindowTitle("New Resource Pack");
    dialog.setObjectName("newProjectDialog");
    QFormLayout layout(&dialog);
    layout.setContentsMargins(ui::Space2XL, ui::Space2XL, ui::Space2XL, ui::Space2XL);
    layout.setSpacing(ui::SpaceL);
    QDir parentFolder = QDir::home();
    QLineEdit name("My Resource Pack"), ns("minecraft"), description("A Nova Studio resource pack"), icon;
    auto &destination = *ui::pathField(parentFolder.filePath(name.text()), &dialog);
    name.setObjectName("projectName");
    destination.setObjectName("projectDestination");
    ns.setObjectName("projectNamespace");
    description.setObjectName("packDescription");
    icon.setObjectName("projectIcon");
    name.selectAll();
    destination.setPlaceholderText("Choose a new folder for this pack");
    destination.setToolTip("Follows the project name until you enter a custom path.");
    icon.setPlaceholderText("Optional PNG image");
    icon.setClearButtonEnabled(true);
    QString suggestion = destination.text();
    const auto suggest = [&] {
        const auto folder = name.text().trimmed();
        suggestion = validProjectPathComponent(folder) ? parentFolder.filePath(folder) : QString();
        destination.setText(suggestion);
    };
    QObject::connect(&name, &QLineEdit::textChanged, &dialog, [&] {
        if (destination.text() == suggestion)
            suggest();
    });
    QComboBox version;
    for (auto v : gameVersions())
        version.addItem("Java " + v.id + " · format " + v.format.text());
    layout.addRow("Project name", &name);
    auto addPicker = [&](const QString &title, QLineEdit *field, QPushButton *button) {
        auto row = new QHBoxLayout;
        row->addWidget(field, 1);
        button->setAutoDefault(false);
        row->addWidget(button);
        layout.addRow(title, row);
        field->setAccessibleName(title);
    };
    QPushButton browse("Browse…");
    browse.setObjectName("projectBrowseParent");
    browse.setAccessibleName("Choose parent directory");
    browse.setToolTip("Choose the parent directory for the new pack folder");
    addPicker("New folder", &destination, &browse);
    QObject::connect(&browse, &QPushButton::clicked, &dialog, [&] {
        const auto path = QFileDialog::getExistingDirectory(&dialog, "Choose parent directory", parentFolder.path());
        if (path.isEmpty())
            return;
        parentFolder = QDir(path);
        const auto custom = QFileInfo(destination.text()).fileName();
        if (destination.text() == suggestion || !validProjectPathComponent(custom))
            suggest();
        else
            destination.setText(parentFolder.filePath(custom));
    });
    layout.addRow("Minecraft version", &version);
    layout.addRow("Description", &description);
    layout.addRow("Namespace", &ns);
    QPushButton chooseIcon("Browse…");
    chooseIcon.setAccessibleName("Choose pack icon");
    addPicker("Pack icon", &icon, &chooseIcon);
    QObject::connect(&chooseIcon, &QPushButton::clicked, &dialog, [&] {
        auto path = QFileDialog::getOpenFileName(&dialog, "Pack icon", {}, "PNG (*.png)");
        if (!path.isEmpty())
            icon.setText(path);
    });
    QCheckBox folders("Create common asset folders"), open("Open after creation");
    open.setObjectName("projectOpenAfterCreation");
    folders.setChecked(true);
    open.setChecked(true);
    layout.addRow(&folders);
    layout.addRow(&open);
    QLabel issue;
    issue.setObjectName("projectIssue");
    issue.setProperty("role", "error");
    issue.setTextFormat(Qt::PlainText);
    issue.setWordWrap(true);
    issue.hide();
    layout.addRow(&issue);
    QDialogButtonBox buttons(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    auto create = buttons.button(QDialogButtonBox::Save);
    create->setText("Create pack");
    ui::setPrimary(create);
    create->setDefault(true);
    layout.addRow(&buttons);
    QWidget choice;
    QVBoxLayout choiceLayout(&choice);
    choiceLayout.setContentsMargins(0, 0, 0, 0);
    QRadioButton blank("Blank pack"), baselineChoice("Use vanilla textures as baseline");
    blank.setObjectName("projectBlank");
    baselineChoice.setObjectName("projectBaseline");
    blank.setToolTip("Start with pack.mcmeta and the folders you choose; nothing else is added.");
    baselineChoice.setToolTip("Show this version's vanilla textures under your own files. Only textures you edit "
                              "are added to the pack.");
    blank.setChecked(true);
    choiceLayout.addWidget(&blank);
    choiceLayout.addWidget(&baselineChoice);
    QLabel baselineHint;
    baselineHint.setObjectName("projectBaselineHint");
    baselineHint.setWordWrap(true);
    baselineHint.setProperty("role", "hint");
    layout.insertRow(3, "Textures", &choice);
    layout.insertRow(4, &baselineHint);
    const auto showIssue = [&](const QString &message) {
        issue.setText(message);
        issue.setVisible(!message.isEmpty());
    };
    const auto validate = [&] {
        const auto message = Project::validateCreationFields(destination.text(), name.text(), ns.text());
        create->setEnabled(message.isEmpty());
        showIssue(message);
    };
    for (auto field : {&name, &destination, &ns, &icon, &description})
        QObject::connect(field, &QLineEdit::textChanged, &dialog, validate);
    validate();
    auto ticket = std::make_shared<int>(0);
    auto updateHint = [&, ticket] {
        const int mine = ++*ticket;
        if (!baselineChoice.isChecked()) {
            baselineHint.setText("Start with your own textures. No Minecraft download is needed.");
            return;
        }
        const auto id = gameVersions()[version.currentIndex()].id;
        baselineHint.setText("Checking the local vanilla texture cache…");
        // Cache status is read off the GUI thread; only the newest request updates the hint.
        auto watcher = new QFutureWatcher<QString>(&dialog);
        QObject::connect(watcher, &QFutureWatcherBase::finished, &dialog, [&, watcher, mine, ticket, id] {
            watcher->deleteLater();
            if (mine != *ticket)
                return;
            const auto cached = watcher->result();
            baselineHint.setText(cached.isEmpty() ? ui::baselineConsentText(id) : cached);
            // The consent text can need several more rows than the cache status.
            // Give it room before the native window applies its minimum height.
            const int needed = layout.totalHeightForWidth(dialog.width());
            if (needed > dialog.height())
                dialog.resize(dialog.width(), needed);
        });
        watcher->setFuture(QtConcurrent::run([id] { return ui::cachedBaselineSummary(id); }));
    };
    QObject::connect(&baselineChoice, &QRadioButton::toggled, &dialog, updateHint);
    QObject::connect(&version, &QComboBox::currentIndexChanged, &dialog, updateHint);
    updateHint();
    NewPackResult created;
    QObject::connect(&buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(&buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        QString error;
        std::optional<BaselineRef> ref;
        if (baselineChoice.isChecked()) {
            // Validate the destination before any download; nothing is created unless it succeeds.
            const QFileInfo target(destination.text());
            if (destination.text().trimmed().isEmpty() || target.exists() || !target.absoluteDir().exists()) {
                showIssue(target.exists() ? "That folder already exists. Choose a new folder name or open the existing pack."
                                          : "Choose an existing parent directory for the new pack.");
                return;
            }
            const auto id = gameVersions()[version.currentIndex()].id;
            vanilla::BaselineInstaller::Error kind;
            QString why;
            const auto entry = ui::obtainBaseline(&dialog, id, {}, false, &kind, &why);
            if (!entry) {
                QMessageBox box(QMessageBox::Warning, "Vanilla textures not available",
                                (why.isEmpty() ? QString("No vanilla textures were downloaded.") : why) +
                                    QStringLiteral("\n\nNo project was created. Create a blank pack instead?"),
                                QMessageBox::NoButton, &dialog);
                box.setObjectName("baselineCreationFailed");
                auto blankButton = box.addButton("Create Blank Pack", QMessageBox::AcceptRole);
                blankButton->setObjectName("createBlankInstead");
                auto back = box.addButton("Back", QMessageBox::RejectRole);
                box.setDefaultButton(back);
                box.setEscapeButton(back);
                box.exec();
                if (box.clickedButton() != blankButton) {
                    showIssue("No project was created.");
                    return;
                }
            } else
                ref = ui::baselineRef(*entry);
        }
        if (!Project::create(destination.text(), name.text(),
                             gameVersions()[version.currentIndex()], description.text(), ns.text(),
                             icon.text(), folders.isChecked(), &error, ref ? &*ref : nullptr)) {
            showIssue(error);
            return;
        }
        created = {QDir(destination.text()).absolutePath(), open.isChecked()};
        dialog.accept();
    });
    QWidget::setTabOrder({&name, &destination, &browse, &version, &blank, &baselineChoice, &description, &ns,
                          &icon, &chooseIcon, &folders, &open, create, buttons.button(QDialogButtonBox::Cancel)});
    dialog.resize(560, dialog.sizeHint().height());
    dialog.exec();
    return created;
}
QString styleNotesSummary(const StyleNotes &notes) {
    if (notes.empty())
        return "None";
    QStringList parts;
    for (const auto &[label, text] : {std::pair{"Theme", notes.theme}, {"Audience", notes.audience},
                                      {"Palette", notes.palette}, {"Preserve", notes.preserve}, {"Notes", notes.notes}})
        if (!text.isEmpty())
            parts << QString("%1: %2").arg(label, text.simplified().left(60));
    return parts.join(" · ");
}
bool styleNotesDialog(QWidget *parent, const QString &root) {
    auto config = ProjectConfig::load(root);
    QDialog dialog(parent);
    dialog.setWindowTitle("Pack Style Notes");
    dialog.setObjectName("styleNotesDialog");
    dialog.resize(560, 520);
    QVBoxLayout layout(&dialog);
    QLabel intro("Optional notes about this pack's intended style. Authorized AI agents can read them as your "
                 "preferences; they never grant permissions. Stored in .nova/project.json and not exported "
                 "with the pack.");
    intro.setWordWrap(true);
    layout.addWidget(&intro);
    QFormLayout form;
    layout.addLayout(&form, 1);
    const auto notes = config.styleNotes();
    QLineEdit theme(notes.theme), audience(notes.audience);
    QPlainTextEdit palette(notes.palette), preserve(notes.preserve), free(notes.notes);
    theme.setObjectName("styleTheme");
    audience.setObjectName("styleAudience");
    palette.setObjectName("stylePalette");
    preserve.setObjectName("stylePreserve");
    free.setObjectName("styleNotes");
    theme.setMaxLength(StyleNotes::ShortLimit);
    audience.setMaxLength(StyleNotes::ShortLimit);
    theme.setPlaceholderText("For example: cozy medieval, high contrast");
    audience.setPlaceholderText("For example: survival players, younger players");
    palette.setPlaceholderText("Preferred colours or limits");
    preserve.setPlaceholderText("Assets or conventions to keep, for example vanilla ore shapes");
    for (auto edit : {&palette, &preserve, &free})
        edit->setTabChangesFocus(true);
    form.addRow("Theme", &theme);
    form.addRow("Audience", &audience);
    form.addRow("Palette", &palette);
    form.addRow("Preserve", &preserve);
    form.addRow("Notes", &free);
    QLabel feedback(config.diagnostic);
    feedback.setObjectName("styleNotesFeedback");
    feedback.setWordWrap(true);
    layout.addWidget(&feedback);
    QDialogButtonBox buttons(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    buttons.button(QDialogButtonBox::Save)->setEnabled(config.diagnostic.isEmpty());
    layout.addWidget(&buttons);
    QObject::connect(&buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    bool saved = false;
    QObject::connect(&buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const auto edited = StyleNotes::fromJson(QJsonObject{{"theme", theme.text()}, {"audience", audience.text()},
            {"palette", palette.toPlainText()}, {"preserve", preserve.toPlainText()}, {"notes", free.toPlainText()}});
        if (edited.palette.size() < palette.toPlainText().trimmed().size() ||
            edited.preserve.size() < preserve.toPlainText().trimmed().size() ||
            edited.notes.size() < free.toPlainText().trimmed().size()) {
            feedback.setText(QString("Each text field is limited to %1 characters.").arg(StyleNotes::LongLimit));
            return;
        }
        // Reload so a concurrent change is detected by the revision check rather than overwritten.
        auto current = ProjectConfig::load(root);
        current.setStyleNotes(edited);
        QString error;
        if (!current.revision.sameContent(config.revision) || !current.save(root, &error)) {
            feedback.setText(error.isEmpty() ? QString("Project settings changed on disk. Close and reopen this "
                                                       "dialog; nothing was saved.") : error);
            return;
        }
        saved = true;
        dialog.accept();
    });
    dialog.exec();
    return saved;
}
void projectPropertiesDialog(QWidget *parent, const QString &root) {
    auto project = Project::inspect(root);
    QDialog dialog(parent);
    dialog.setWindowTitle("Resource Pack Properties");
    dialog.setObjectName("projectPropertiesDialog");
    dialog.resize(640, 565);
    QVBoxLayout layout(&dialog);
    layout.setContentsMargins(ui::SpaceXL, ui::SpaceXL, ui::SpaceXL, ui::SpaceXL);
    layout.setSpacing(ui::SpaceL);
    QFormLayout form;
    layout.addLayout(&form);
    QLabel name(project.name), namespaces(project.namespaces.isEmpty() ? "None" : project.namespaces.join(", "));
    name.setTextFormat(Qt::PlainText);
    namespaces.setTextFormat(Qt::PlainText);
    namespaces.setWordWrap(true);
    form.addRow("Name (folder)", &name);
    form.addRow("Namespaces", &namespaces);
    QLineEdit description;
    description.setObjectName("metadataDescription");
    form.addRow("Description", &description);
    QComboBox version;
    version.setObjectName("metadataVersion");
    version.setPlaceholderText("Keep the format in pack.mcmeta");
    for (auto v : gameVersions())
        version.addItem("Java " + v.id + " · " + v.format.text());
    form.addRow("Target version", &version);
    auto header = new QHBoxLayout;
    auto title = new QLabel("pack.mcmeta");
    title->setFont(ui::font(ui::Type::Strong));
    header->addWidget(title);
    header->addStretch();
    QPushButton reset("Revert fields"), transform("Apply description and target");
    reset.setObjectName("revertMetadataFields");
    transform.setObjectName("applyMetadataFields");
    reset.setAutoDefault(false);
    transform.setAutoDefault(false);
    transform.setToolTip("Update the JSON preview. Save writes it to the pack.");
    header->addWidget(&reset);
    header->addWidget(&transform);
    layout.addLayout(header);
    ui::JsonEditor source;
    source.setObjectName("metadataSource");
    source.setAccessibleName("pack.mcmeta JSON");
    source.setPlainText(QString::fromUtf8(project.metadata));
    const auto originalSource = source.sourceText();
    layout.addWidget(&source, 1);
    QLabel feedback;
    feedback.setTextFormat(Qt::PlainText);
    feedback.setWordWrap(true);
    feedback.setObjectName("metadataDiagnostics");
    layout.addWidget(&feedback);
    QString originalDescription, sourceStatus;
    int originalVersion = -1;
    bool pending = false, emptySource = false;
    auto fieldsChanged = [&] {
        pending = description.text() != originalDescription || version.currentIndex() != originalVersion;
        source.setReadOnly(pending);
        reset.setEnabled(pending);
        transform.setEnabled(pending || emptySource);
        feedback.setText(pending ? "Save will apply your changes and format the JSON. Apply to preview it first."
                                 : sourceStatus);
    };
    // Keep raw JSON editable independently. A custom range has no single
    // matching version and must survive edits to the description.
    auto readFields = [&] {
        const auto bytes = source.sourceText().toUtf8();
        QJsonParseError error;
        const auto doc = QJsonDocument::fromJson(bytes, &error);
        const auto pack = doc.object().value("pack").toObject();
        const auto value = pack.value("description");
        emptySource = bytes.trimmed().isEmpty();
        source.markLine(!emptySource && error.error != QJsonParseError::NoError ? bytes.left(error.offset).count('\n') + 1 : 0);
        const bool editable = emptySource || (doc.isObject() && (!doc.object().contains("pack") || doc["pack"].isObject()));
        // A single-line editor must never shorten or flatten an existing description.
        const auto plain = value.toString();
        const bool editInSource = value.isArray() || value.isObject() || plain.size() > description.maxLength() ||
                                  plain.contains('\n') || plain.contains('\r');
        const QSignalBlocker blockDescription(description), blockVersion(version);
        description.setEnabled(editable && !editInSource);
        description.setPlaceholderText(editInSource ? "Edit this description in the JSON below" : "Pack description");
        originalDescription = editInSource ? QString() : plain;
        description.setText(originalDescription);
        version.setEnabled(editable);
        originalVersion = emptySource ? 0 : -1;
        const bool range = pack.contains("min_format") || pack.contains("max_format");
        const auto low = PackFormat::parse(pack.value(range ? "min_format" : "pack_format"));
        const auto high = range ? PackFormat::parse(pack.value("max_format"), true) : low;
        if (low && low == high && !pack.contains("supported_formats"))
            for (int i = 0; i < gameVersions().size(); ++i)
                if (gameVersions()[i].format == *low && gameVersions()[i].rangeSchema == range)
                    originalVersion = i;
        version.setCurrentIndex(originalVersion);
        sourceStatus = Project::validateMetadata(bytes);
        if (emptySource)
            sourceStatus = "Apply the description and target to create pack.mcmeta.";
        else if (error.error != QJsonParseError::NoError)
            sourceStatus = QString("Line %1 · %2").arg(bytes.left(error.offset).count('\n') + 1).arg(error.errorString());
        else if (sourceStatus.isEmpty())
            sourceStatus = bytes == project.metadata && !project.diagnostics.isEmpty()
                               ? project.diagnostics.join('\n')
                               : "Metadata is valid. Use Validate Resources to check assets.";
        fieldsChanged();
    };
    QObject::connect(&source, &QPlainTextEdit::textChanged, &dialog, readFields);
    QObject::connect(&description, &QLineEdit::textChanged, &dialog, fieldsChanged);
    QObject::connect(&version, &QComboBox::currentIndexChanged, &dialog, fieldsChanged);
    QObject::connect(&reset, &QPushButton::clicked, &dialog, readFields);
    readFields();
    auto applyFields = [&] {
        const auto bytes = source.sourceText().toUtf8();
        const auto doc = QJsonDocument::fromJson(bytes);
        if (!doc.isObject() && !emptySource) {
            feedback.setText("Correct the JSON object before applying changes.");
            return false;
        }
        auto json = doc.object();
        auto p = json.value("pack").toObject();
        if (description.text() != originalDescription || !p.contains("description"))
            p["description"] = description.text();
        if (version.currentIndex() >= 0 && (version.currentIndex() != originalVersion || emptySource)) {
            const auto v = gameVersions()[version.currentIndex()];
            p.remove("supported_formats");
            if (v.rangeSchema) {
                p["min_format"] = v.format.json();
                p["max_format"] = v.format.json();
                p.remove("pack_format");
            } else {
                p["pack_format"] = v.format.major;
                p.remove("min_format");
                p.remove("max_format");
            }
        }
        json["pack"] = p;
        // One undo step restores the complete prior text, including whitespace.
        auto cursor = source.textCursor();
        cursor.select(QTextCursor::Document);
        cursor.insertText(QString::fromUtf8(QJsonDocument(json).toJson()));
        source.moveCursor(QTextCursor::Start);
        return true;
    };
    QObject::connect(&transform, &QPushButton::clicked, &dialog, applyFields);
    QLabel icon;
    QPixmap pix(root + "/pack.png");
    if (!pix.isNull())
        icon.setPixmap(pix.scaled(48, 48, Qt::KeepAspectRatio));
    if (pix.isNull())
        icon.hide();
    QPushButton replaceIcon("Replace pack icon now…");
    if (pix.isNull())
        replaceIcon.setText("Choose pack icon…");
    auto iconRow = new QHBoxLayout;
    iconRow->addWidget(&icon);
    iconRow->addWidget(&replaceIcon);
    iconRow->addStretch();
    form.addRow("Pack icon", iconRow);
    QLabel baselineInfo(project.baseline ? QString("Java %1 (identity %2)").arg(project.baseline->version,
                                                                                project.baseline->identity.left(12))
                                         : project.configDiagnostic.isEmpty() ? QString("None (blank pack)")
                                                                              : "None · " + project.configDiagnostic);
    baselineInfo.setObjectName("projectBaselineInfo");
    baselineInfo.setWordWrap(true);
    baselineInfo.setTextInteractionFlags(Qt::TextSelectableByMouse);
    form.addRow("Vanilla baseline", &baselineInfo);
    QLabel styleInfo(styleNotesSummary(ProjectConfig::load(root).styleNotes()));
    styleInfo.setObjectName("projectStyleNotes");
    styleInfo.setWordWrap(true);
    QPushButton editStyle("Edit style notes…");
    editStyle.setObjectName("editStyleNotes");
    auto styleRow = new QHBoxLayout;
    styleRow->addWidget(&styleInfo, 1);
    styleRow->addWidget(&editStyle);
    form.addRow("Style notes", styleRow);
    QObject::connect(&editStyle, &QPushButton::clicked, &dialog, [&] {
        if (styleNotesDialog(&dialog, root))
            styleInfo.setText(styleNotesSummary(ProjectConfig::load(root).styleNotes()));
    });
    QObject::connect(&replaceIcon, &QPushButton::clicked, &dialog, [&] {
        auto path = QFileDialog::getOpenFileName(&dialog, "Pack icon", root, "PNG (*.png)");
        if (path.isEmpty())
            return;
        QString error;
        auto image = loadPng(path, &error);
        if (image.isNull()) {
            feedback.setText(error);
            return;
        }
        auto target = root + "/pack.png";
        auto expected = Revision::read(target);
        if (QMessageBox::question(&dialog, "Save pack icon?",
                                  "Save this PNG as pack.png now? Any existing icon will be "
                                  "replaced after a fresh revision check.",
                                  QMessageBox::Save | QMessageBox::Cancel,
                                  QMessageBox::Cancel) != QMessageBox::Save)
            return;
        Document document(target, image);
        if (!document.saveAsRevision(target, expected, &error))
            feedback.setText(error);
        else {
            icon.setPixmap(QPixmap::fromImage(image).scaled(48, 48, Qt::KeepAspectRatio));
            icon.show();
            replaceIcon.setText("Replace pack icon now…");
            feedback.setText("Pack icon saved.");
        }
    });
    QDialogButtonBox buttons(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    ui::setPrimary(buttons.button(QDialogButtonBox::Save));
    layout.addWidget(&buttons);
    QObject::connect(&buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(&buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        if (pending && !applyFields())
            return;
        const auto edited = source.sourceText();
        if (edited == originalSource) {
            dialog.accept();
            return;
        }
        QString error;
        if (!project.saveMetadata(edited.toUtf8(), &error)) {
            feedback.setText(error);
            return;
        }
        dialog.accept();
    });
    dialog.exec();
}
} // namespace nova
