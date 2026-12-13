// SPDX-License-Identifier: GPL-3.0-or-later
// Phase 4-G: application-wide search. See search.h.
#include "search.h"
#include "layers.h"
#include "modelpanel.h"
#include "shortcutkeys.h"
#include "theme.h"
#include "tools.h"
#include "window.h"
#include <QtWidgets>
#include <algorithm>
#include <cstddef>
#include <utility>
#include <vector>

namespace nova {
namespace {
QString cleanText(QString text) { return text.remove('&').section('\t', 0, 0).trimmed(); }

// Words people use for things whose menu names differ. Keyed by action object name.
const QHash<QString, QStringList> &aliases() {
    static const QHash<QString, QStringList> table{
        {"editUndo", {"undo", "revert", "back", "history"}},
        {"editRedo", {"redo", "history"}},
        {"saveCommand", {"save", "write"}},
        {"exportPngCommand", {"export", "png", "update", "game files"}},
        {"exportPackCommand", {"export", "copy", "pack", "share", "folder"}},
        {"exportAnimation", {"export animation", "mcmeta", "frames", "animated"}},
        {"testInMinecraft", {"minecraft", "test", "game", "launch", "play", "fabric", "run"}},
        {"syncTestPack", {"minecraft", "test", "sync", "refresh", "reload"}},
        {"reloadMinecraft", {"minecraft", "reload", "f3+t", "resources", "refresh", "test"}},
        {"validateResources", {"problems", "errors", "warnings", "validate", "check", "lint"}},
        {"mcpAccess", {"mcp", "ai", "agent", "claude", "codex", "integration", "permissions", "access",
                       "model context protocol", "assistant"}},
        {"acpSession", {"acp", "agent client protocol", "agent session", "opencode", "claude", "codex", "gemini", "antigravity",
                        "chat", "ai", "assistant", "agent tasks", "generate pixel art", "create png"}},
        {"commandPaletteCommand", {"search", "find", "commands", "palette"}},
        {"switchOpenTab", {"tabs", "open files", "documents", "switch"}},
        {"reopenClosedTab", {"restore tab", "undo close", "recently closed"}},
        {"licensesCommand", {"license", "gpl", "copyright", "legal", "notices", "source code", "third party"}},
        {"preferencesCommand", {"settings", "options", "preferences", "configuration", "appearance"}},
        {"darkThemeCommand", {"appearance", "theme", "dark", "light", "mode"}},
        {"pixelGridCommand", {"grid", "pixels", "view"}},
        {"openProjectCommand", {"open", "folder", "resource pack", "project"}},
        {"createResourceAsset", {"new", "create", "block", "item", "texture", "model", "block set", "item set",
                                 "blockstate", "item definition", "link texture"}},
        {"relatedAssets", {"references", "used by", "dependencies"}},
        {"batchProcessorCommand", {"pipeline", "multiple textures", "batch processing", "dry run", "operation stack"}},
        {"workspacePreset-essentials", {"default", "workspace", "layout"}},
        {"workspacePreset-texture", {"paint", "draw", "pixels", "workspace"}},
        {"workspacePreset-animation", {"timeline", "frames", "animate", "workspace"}},
        {"workspacePreset-model", {"3d", "model", "cube", "workspace"}},
        {"workspacePreset-uv", {"uv", "unwrap", "texture coordinates", "faces", "workspace"}},
        {"keyboardShortcutsCommand", {"keyboard", "keys", "hotkeys", "shortcuts"}},
        {"resetToVanillaCommand", {"vanilla", "baseline", "reset", "revert", "original texture", "override"}},
        {"resetAllToVanillaCommand", {"vanilla", "baseline", "reset all", "overrides"}},
        {"removeFromProjectCommand", {"remove", "delete", "texture", "baseline"}},
        {"useVanillaBaselineCommand", {"vanilla", "baseline", "default textures", "minecraft textures"}},
        {"repairBaselineCommand", {"vanilla", "baseline", "download", "repair", "verify"}},
        {"manageBaselinesCommand", {"vanilla", "baseline", "cache", "disk space", "download"}},
    };
    return table;
}
// Panels: keyed by dock object name.
const QHash<QString, QStringList> &panelAliases() {
    static const QHash<QString, QStringList> table{
        {"layers", {"layer", "opacity", "blend", "visibility"}},
        {"assets", {"files", "browser", "project tree", "textures"}},
        {"inspector", {"properties", "document", "zoom"}},
        {"colors", {"colour", "palette", "swatches", "picker"}},
        {"history", {"undo", "history", "steps"}},
        {"animationDock", {"timeline", "frames", "animation"}},
        {"resourceProblems", {"problems", "errors", "validation"}},
        {"modelsUv", {"uv", "models", "elements", "faces"}},
        {"preview", {"3d", "cube", "preview"}},
    };
    return table;
}
// Menus disabled while no texture document is open (see Window::editorRefresh).
bool requiresCanvas(const QString &name) {
    static const QStringList names{"menu-Adjust", "menu-Filters", "menu-Transform", "menu-Image",
                                   "menu-Shading", "menu-Generate"};
    return names.contains(name);
}
bool tokenInWords(const QString &text, const QString &token) {
    qsizetype at = 0;
    while ((at = text.indexOf(token, at)) >= 0) {
        if (at == 0 || !text[at - 1].isLetterOrNumber())
            return true;
        ++at;
    }
    return false;
}
bool subsequence(const QString &text, const QString &token) {
    qsizetype at = 0;
    for (const auto ch : token) {
        at = text.indexOf(ch, at);
        if (at < 0)
            return false;
        ++at;
    }
    return true;
}
} // namespace

QStringList searchAliasNames() { return aliases().keys() + panelAliases().keys(); }

QString minecraftIdFor(const QString &path) {
    const auto kind = path.section('/', 2, 2);
    if (kind == "textures" || kind == "models" || kind == "items" || kind == "blockstates")
        return mc::Location::fromAsset(path, kind);
    return {};
}

AssetQuery::AssetQuery(const QString &text, const QString &project) : term(text.trimmed()) {
    if (term.size() > 2 && term.front() == '"' && term.back() == '"')
        term = term.mid(1, term.size() - 2);
    if (term.startsWith("file://", Qt::CaseInsensitive) && !QUrl(term).toLocalFile().isEmpty())
        term = QUrl(term).toLocalFile();
    term.replace('\\', '/');
    // Strip only this pack's root. No filesystem lookup is needed, and a path
    // from another pack cannot resolve to an identically named local file.
    if (!project.isEmpty() && term.startsWith(project + '/', Qt::CaseInsensitive))
        term.remove(0, project.size() + 1);
    if (term.startsWith("./"))
        term.remove(0, 2);
    const auto colon = term.indexOf(':');
    if (colon > 0 && !term.contains(":/") && !term.first(colon).contains(' ')) {
        prefix = "assets/" + term.first(colon).toLower() + '/';
        term = term.sliced(colon + 1).trimmed();
    }
}

QString searchShortcutText(const QString &text) {
    auto out = text.toLower().simplified();
    out.replace(" + ", "+").replace(' ', '+');
    return out;
}

int searchScore(const SearchEntry &entry, const QString &query) {
    const auto q = query.simplified().toLower();
    if (q.isEmpty())
        return 0;
    const auto title = entry.title.toLower();
    int total = 0;
    // A typed shortcut ("ctrl+z", "ctrl shift p", "f8") finds its command directly.
    bool shortcutMatch = false;
    if (!entry.shortcut.isEmpty()) {
        const auto keys = searchShortcutText(q);
        for (const auto &binding : entry.shortcut.split(", ")) {
            if (searchShortcutText(binding) == keys) {
                shortcutMatch = true;
                total += 150;
                break;
            }
        }
    }
    for (const auto &token : q.split(' ', Qt::SkipEmptyParts)) {
        int best = -1;
        if (title.startsWith(token))
            best = 40;
        else if (tokenInWords(title, token))
            best = 32;
        else if (title.contains(token))
            best = 22;
        bool keywordMatch = false;
        for (const auto &keyword : entry.keywords) {
            if (keyword == token) {
                best = std::max(best, 28);
                keywordMatch = true;
            } else if (keyword.startsWith(token) || tokenInWords(keyword, token))
                best = std::max(best, 20);
        }
        // A curated alias that also names the token marks the primary destination for that word.
        if (keywordMatch && best > 28)
            best += 8;
        if (best < 0 && entry.haystack.contains(token))
            best = 10;
        if (best < 0 && shortcutMatch)
            best = 0; // part of a matched shortcut
        if (best < 0 && token.size() >= 3 && subsequence(title, token))
            best = 4;
        if (best < 0)
            return -1;
        total += best;
    }
    if (title == q)
        total += 100;
    else if (title.startsWith(q))
        total += 50;
    else if (title.contains(q))
        total += 25;
    if (!entry.unavailable.isEmpty())
        total = std::max(0, total - 12);
    return total;
}

void SearchIndex::finish() {
    for (auto &entry : entries) {
        for (auto &keyword : entry.keywords)
            keyword = keyword.toLower();
        entry.haystack = QStringList{entry.title, entry.keywords.join(' '), entry.location, entry.category,
                                     entry.description}.join(' ').toLower();
    }
    // A caller that already holds the lower-cased paths (cached per index generation) skips this.
    if (assetsLower.size() == assets.size())
        return;
    assetsLower.clear();
    assetsLower.reserve(assets.size());
    for (const auto &asset : assets)
        assetsLower << asset.toLower();
}

QList<SearchIndex::Result> SearchIndex::query(const QString &text, int limit, Scope scope) const {
    QList<Result> results;
    const AssetQuery assetQuery(text, projectRoot);
    const auto q = (scope == Scope::Tabs && assetQuery.prefix.isEmpty() ? assetQuery.term : text).simplified().toLower();
    const bool assetsOnly = scope == Scope::Textures || scope == Scope::Models || scope == Scope::Vanilla;
    if (scope == Scope::Vanilla && vanillaStart < 0)
        return results;
    if (!assetsOnly) {
        for (int i = 0; i < entries.size(); ++i) {
            // Open tabs have their own scope. Their files already appear in the mixed results.
            if ((scope == Scope::Tabs) != (entries[i].category == "Open tab"))
                continue;
            const int score = searchScore(entries[i], q);
            if (score >= 0)
                results.append({i, {}, score});
        }
    }
    // Browsing a specific asset type also works with an empty query. Accept pasted Windows
    // paths and Minecraft IDs such as "nova:block/ruby_ore" without touching the disk.
    if ((assetsOnly || (scope == Scope::Everything && q.size() >= 2)) && !assets.isEmpty()) {
        const auto term = assetQuery.term.simplified().toLower();
        const auto tokens = term.split(' ', Qt::SkipEmptyParts);
        const auto suffix = '/' + term;
        // Rank before limiting so a precise match can never be crowded out by variants.
        const auto cap = assetsOnly ? (limit < 0 ? assets.size() : limit) : 25;
        std::vector<std::pair<int, qsizetype>> found;
        for (qsizetype i = scope == Scope::Vanilla ? vanillaStart : 0; i < assetsLower.size(); ++i) {
            const auto &path = assetsLower[i];
            if ((scope == Scope::Textures && !path.endsWith(QStringLiteral(".png"))) ||
                (scope == Scope::Models && !path.endsWith(QStringLiteral(".json"))) ||
                (!assetQuery.prefix.isEmpty() && !path.startsWith(assetQuery.prefix)))
                continue;
            if (tokens.isEmpty()) {
                if (found.size() >= size_t(cap))
                    break;
                found.emplace_back(0, i);
                continue;
            }
            bool all = true;
            for (const auto &token : tokens)
                if (!path.contains(token)) {
                    all = false;
                    break;
                }
            if (!all)
                continue;
            const QStringView name = QStringView(path).sliced(path.lastIndexOf('/') + 1);
            const auto dot = path.lastIndexOf('.');
            const auto stemPath = QStringView(path).first(dot < 0 ? path.size() : dot);
            const int score = path == term || name == term || path.endsWith(suffix) ? 120
                            : stemPath.endsWith(suffix) ? 80
                            : name.startsWith(term) ? 30 : name.contains(term) ? 20
                            : name.contains(tokens.first()) ? 14 : 8;
            found.emplace_back(score, i);
        }
        const auto better = [](const auto &a, const auto &b) {
            return a.first != b.first ? a.first > b.first : a.second < b.second;
        };
        const auto top = std::min<size_t>(found.size(), cap);
        if (top != found.size())
            std::partial_sort(found.begin(), found.begin() + std::ptrdiff_t(top), found.end(), better);
        else if (!tokens.isEmpty())
            std::sort(found.begin(), found.end(), better);
        results.reserve(results.size() + qsizetype(top));
        for (size_t i = 0; i < top; ++i) {
            const auto [score, at] = found[i];
            results.append({-1, assets[at], score, vanillaStart >= 0 && at >= vanillaStart});
        }
        if (assetsOnly)
            return results;
    }
    std::stable_sort(results.begin(), results.end(), [this](const Result &a, const Result &b) {
        if (a.score != b.score)
            return a.score > b.score;
        const bool aAvailable = a.entry >= 0 && entries[a.entry].unavailable.isEmpty();
        const bool bAvailable = b.entry >= 0 && entries[b.entry].unavailable.isEmpty();
        return aAvailable && !bAvailable;
    });
    return results.mid(0, limit);
}

namespace {
// Name on the left; the category labels the first row of each run of one category,
// and the shortcut sits in a fixed right column as keycaps. Selection is an inset
// rounded highlight.
enum SearchRole { RightText = Qt::UserRole + 1, Unavailable, Category, Shortcut, AssetFolder, AssetCount, PreviewPath };
// Keep complete result rows above the footer; scrolling still brings each result into view.
class SearchDelegate : public QStyledItemDelegate {
    QPointer<AssetModel> previews;
    QHash<QString, std::weak_ptr<Document>> openTextures;

  public:
    SearchDelegate(const SearchIndex &search, QListWidget *list)
        : QStyledItemDelegate(list), previews(search.previews), openTextures(search.openTextures) {
        if (previews)
            connect(previews, &AssetModel::assetIconReady, list->viewport(), qOverload<>(&QWidget::update));
    }
    void paint(QPainter *p, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        const auto list = qobject_cast<const QListWidget *>(parent());
        if (list && option.rect.bottom() >= list->viewport()->height())
            return;
        QStyleOptionViewItem opt = option;
        initStyleOption(&opt, index);
        const auto &t = ui::current();
        const bool unavailable = index.data(Unavailable).toBool();
        const bool selected = opt.state & QStyle::State_Selected;
        const bool hovered = opt.state & QStyle::State_MouseOver;
        const auto category = index.data(Category).toString();
        const auto shortcut = index.data(Shortcut).toString();
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        QRect itemRect = opt.rect;
        // Each group opens with a small caps heading; later groups also get a hairline above it.
        if (const int header = headerHeight(index, opt.fontMetrics)) {
            const QRect band(opt.rect.left(), opt.rect.top(), opt.rect.width(), header);
            if (index.row() > 0) {
                p->setPen(QPen(t.border, 1));
                p->drawLine(QPointF(band.left() + ui::SpaceL, band.top() + 0.5),
                            QPointF(band.right() - ui::SpaceL, band.top() + 0.5));
            }
            p->setFont(ui::font(ui::Type::Caption));
            p->setPen(t.muted);
            auto heading = groupTitle(category).toUpper();
            if (index.data(AssetCount).isValid())
                heading += "  ·  " + QLocale().toString(index.data(AssetCount).toInt());
            p->drawText(band.adjusted(ui::SpaceL + ui::SpaceS, 0, 0, -ui::SpaceXS), Qt::AlignLeft | Qt::AlignBottom,
                        heading);
            itemRect.setTop(band.bottom() + 1);
        }
        const QRectF row = QRectF(itemRect).adjusted(ui::SpaceXS, 1, -ui::SpaceXS, -1);
        if (selected || hovered) {
            p->setPen(Qt::NoPen);
            // A calm tint carries the selection; the accent bar marks it, as in the rest of the app.
            p->setBrush(selected ? (t.dark ? t.accentMuted : t.selection) : t.raised);
            p->drawRoundedRect(row, ui::RadiusM, ui::RadiusM);
        }
        if (selected) { // accent bar marks the row Enter will run
            p->setBrush(t.accent);
            p->drawRoundedRect(QRectF(row.left() + 3, row.top() + 7, 3, row.height() - 14), 1.5, 1.5);
        }
        const QColor ink = unavailable ? t.disabled : selected ? t.selectionText : t.text;
        const QColor quiet = selected ? t.selectionText : t.muted;
        // Reserve space for the primary shortcut on the right.
        QFont capFont = opt.font;
        capFont.setPointSizeF(ui::TypeCaption);
        const QFontMetrics capMetrics(capFont);
        qreal right = row.right() - ui::SpaceL;
        if (!shortcut.isEmpty()) {
            const ui::ShortcutKeys keys({shortcut.section(", ", 0, 0)}, opt.font);
            right -= keys.width();
            keys.draw(p, {right, row.center().y()}, unavailable ? t.disabled : t.muted);
            right -= ui::SpaceM;
        }
        if (unavailable) {
            p->setFont(capFont);
            p->setPen(quiet);
            const auto label = QString("Unavailable");
            const qreal w = capMetrics.horizontalAdvance(label);
            p->drawText(QRectF(right - w, row.top(), w, row.height()), Qt::AlignVCenter | Qt::AlignRight, label);
            right -= w + ui::SpaceL;
        }
        qreal left = row.left() + ui::SpaceL + 2;
        const auto path = index.data(PreviewPath).toString();
        if (previews && !path.isEmpty()) {
            // Painting the visible rows requests thumbnails, never ranking or paging.
            const int side = std::min(22, int(row.height()) - ui::SpaceS);
            const QRect box(qRound(left), qRound(row.center().y() - side * 0.5), side, side);
            p->save();
            p->setRenderHint(QPainter::Antialiasing, false);
            p->setRenderHint(QPainter::SmoothPixmapTransform, false);
            if (path.endsWith(".png", Qt::CaseInsensitive)) {
                p->fillRect(box, t.checkerDark);
                const int half = side / 2;
                p->fillRect(box.adjusted(0, 0, -half, -half), t.checkerLight);
                p->fillRect(box.adjusted(side - half, side - half, 0, 0), t.checkerLight);
            }
            if (const auto doc = openTextures.value(path).lock()) {
                // Use the current composite, including unsaved pixels. The
                // search dialog never owns a document or copies its full image.
                const auto size = doc->image.size().scaled(box.size(), Qt::KeepAspectRatio).expandedTo({1, 1});
                QRect target(QPoint(), size);
                target.moveCenter(box.center());
                p->drawImage(target, doc->image);
            } else {
                const auto image = previews->assetIcon(path).pixmap(64, 64);
                p->drawPixmap(box, image);
            }
            p->restore();
            left += side + ui::SpaceL;
        }
        const auto folder = index.data(AssetFolder).toString();
        if (!folder.isEmpty()) {
            const int width = std::max(0, int(right - left) - ui::Space2XL);
            const int available = width - std::min(opt.fontMetrics.horizontalAdvance(opt.text), width * 3 / 5);
            const auto label = capMetrics.elidedText(folder, Qt::ElideMiddle, available);
            const int w = capMetrics.horizontalAdvance(label);
            p->setFont(capFont);
            p->setPen(quiet);
            p->drawText(QRectF(right - w, row.top(), w, row.height()), Qt::AlignRight | Qt::AlignVCenter, label);
            right -= w + ui::Space2XL;
        }
        p->setFont(opt.font);
        p->setPen(ink);
        const QRectF textRect(left, row.top(), right - left, row.height());
        p->drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter,
                    opt.fontMetrics.elidedText(opt.text, Qt::ElideRight, int(textRect.width())));
        p->restore();
    }
    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        // Compact rows: about ten results show before the list scrolls.
        return {0, option.fontMetrics.height() + 2 * ui::SpaceM + 2 +
                                  headerHeight(index, option.fontMetrics)};
    }

  private:
    static int headerHeight(const QModelIndex &index, const QFontMetrics &) {
        const auto category = index.data(Category).toString();
        if (category.isEmpty())
            return 0;
        const auto previous = index.row() > 0 ? index.siblingAtRow(index.row() - 1).data(Category).toString() : QString();
        return category != previous ? QFontMetrics(ui::font(ui::Type::Caption)).height() + ui::SpaceXL : 0;
    }
    static QString groupTitle(const QString &category) {
        return category == "Asset" ? QString("Assets") : category.endsWith('s') ? category : category + "s";
    }
};
} // namespace

SearchDialog::SearchDialog(SearchIndex searchIndex, QWidget *parent, SearchIndex::Scope initial)
    : QDialog(parent), index(std::move(searchIndex)) {
    // Object names kept from the Phase 2-C3 command palette.
    setObjectName("commandPalette");
    setWindowTitle("Search");
    auto layout = new QVBoxLayout(this);
    layout->setContentsMargins(ui::SpaceXL, ui::SpaceXL, ui::SpaceXL, ui::SpaceL);
    layout->setSpacing(ui::SpaceL);
    query = new QLineEdit;
    query->addAction(ui::lineIcon("search"), QLineEdit::LeadingPosition);
    query->setMinimumHeight(34);
    query->setObjectName("commandQuery");
    query->setAccessibleName("Search Nova Studio");
    query->setClearButtonEnabled(true);
    scope = new QComboBox;
    scope->setObjectName("searchScope");
    scope->setAccessibleName("Search in");
    scope->setToolTip("Search in (Ctrl+Tab to switch)");
    scope->addItems({"Everything", "Actions", "Textures", "Models", "Open tabs"});
    if (this->index.vanillaStart >= 0)
        scope->addItem("Vanilla textures");
    scope->setCurrentIndex(int(initial));
    scope->setMinimumHeight(query->minimumHeight());
    list = new QListWidget;
    list->setObjectName("commandList");
    list->setAccessibleName("Search results");
    list->setUniformItemSizes(false); // the first row of each group carries its heading
    list->setItemDelegate(new SearchDelegate(this->index, list));
    list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    ui::addScrollFade(list); // the shared edge shadow; it never dims the last row into looking unavailable
    list->setMouseTracking(true); // hover highlight
    list->setAttribute(Qt::WA_Hover);
    detail = new QLabel;
    detail->setObjectName("searchDetail");
    detail->setTextFormat(Qt::PlainText);
    detail->setWordWrap(true);
    detail->setProperty("role", "hint");
    detail->setMinimumHeight(detail->fontMetrics().lineSpacing() * 2);
    auto input = new QHBoxLayout;
    input->setSpacing(ui::SpaceM);
    input->addWidget(query, 1);
    input->addWidget(scope);
    layout->addLayout(input);
    layout->addWidget(list, 1);
    auto footer = new QHBoxLayout;
    footer->addWidget(detail, 1);
    auto keys = new QWidget;
    keys->setObjectName("searchKeys");
    auto hints = new QHBoxLayout(keys);
    hints->setContentsMargins(0, 0, 0, 0);
    hints->setSpacing(ui::SpaceL);
    auto addKey = [hints](const QString &key, const QString &label) {
        auto cap = new QLabel(key);
        cap->setProperty("role", "keycap");
        cap->setFont(ui::font(ui::Type::Caption));
        hints->addWidget(cap);
        auto hint = ui::hint(label);
        hints->addWidget(hint);
        hints->addSpacing(ui::SpaceL);
        return hint;
    };
    addKey("↑↓", "move");
    enterHint = addKey("Enter", "run");
    enterHint->setObjectName("searchEnterHint");
    addKey("Esc", "close");
    footer->addWidget(keys, 0, Qt::AlignVCenter);
    layout->addLayout(footer);
    connect(query, &QLineEdit::textChanged, this, [this] { filter(); });
    connect(scope, &QComboBox::currentIndexChanged, this, [this] { filter(); });
    connect(scope, &QComboBox::activated, this, [this] { query->setFocus(); });
    auto cycle = new QShortcut(QKeySequence("Ctrl+Tab"), this);
    connect(cycle, &QShortcut::activated, this, [this] {
        scope->setCurrentIndex((scope->currentIndex() + 1) % scope->count());
        query->setFocus();
    });
    connect(query, &QLineEdit::returnPressed, this, [this] { activateCurrent(); });
    connect(list, &QListWidget::itemActivated, this, [this] { activateCurrent(); });
    connect(list, &QListWidget::currentRowChanged, this, [this] { showDetail(); });
    auto bar = list->verticalScrollBar();
    connect(bar, &QScrollBar::valueChanged, this, [this, bar](int value) {
        if (value > 0 && value >= bar->maximum() - 8 && list->count() < results.size())
            appendResults();
    }, Qt::QueuedConnection);
    query->installEventFilter(this);
    list->installEventFilter(this);
    query->setFocus(Qt::OtherFocusReason);
    const auto available = parent && parent->screen() ? parent->screen()->availableGeometry().size() * 0.8 : QSize(800, 600);
    resize(QSize(600, 440).boundedTo(available));
    filter();
}

void SearchDialog::filter() {
    const auto selected = SearchIndex::Scope(scope->currentIndex());
    query->setPlaceholderText(selected == SearchIndex::Scope::Everything ? "Search commands, tools, settings and assets"
                              : selected == SearchIndex::Scope::Actions ? "Search commands, tools, settings and panels"
                              : selected == SearchIndex::Scope::Tabs ? "Find an open tab by name or folder"
                                                                        : "Search by name, path or namespace:id");
    // Keep mixed results concise. Within a scope every match is reachable, while
    // only the first page of list items is built on each keystroke.
    results = index.query(query->text(), selected == SearchIndex::Scope::Everything ? 60 : -1, selected);
    const QSignalBlocker block(list);
    list->clear();
    appendResults();
    if (results.isEmpty()) {
        auto item = new QListWidgetItem(!query->text().trimmed().isEmpty()
                                            ? QString("No results for “%1”").arg(query->text().trimmed())
                                            : selected == SearchIndex::Scope::Tabs ? "No open tabs"
                                            : "No " + scope->currentText().toLower() + " in this pack");
        item->setFlags(Qt::NoItemFlags);
        list->addItem(item);
    }
    list->setCurrentRow(results.isEmpty() ? -1 : 0);
    showDetail();
}

void SearchDialog::appendResults() {
    const int end = std::min(list->count() + 60, int(results.size()));
    static const QRegularExpression nonEmpty(".");
    for (int row = list->count(); row < end; ++row) {
        const auto &result = results.at(row);
        auto item = new QListWidgetItem;
        QString title, right, accessible;
        QString assetPath;
        bool unavailable = false;
        if (result.entry >= 0) {
            const auto &entry = index.entries[result.entry];
            title = entry.title + (entry.unsaved ? "  ●" : "") + (entry.current ? "  (current)" : "");
            unavailable = !entry.unavailable.isEmpty();
            right = (unavailable ? "Unavailable · " : "") + entry.category +
                    (entry.shortcut.isEmpty() ? QString{} : "    " + entry.shortcut);
            accessible = QStringList{title, entry.category, entry.shortcut, unavailable ? "unavailable" : ""}
                             .filter(nonEmpty).join(", ");
            if (entry.category == "Open tab") {
                assetPath = entry.location;
                accessible += ", " + entry.location;
                if (entry.unsaved)
                    accessible += ", unsaved changes";
            }
        } else {
            title = QFileInfo(result.asset).fileName();
            right = result.vanilla ? "Vanilla texture" : "Asset";
            accessible = result.asset + ", " + right.toLower();
            assetPath = result.asset;
        }
        item->setText(title);
        item->setData(RightText, right);
        item->setData(Unavailable, unavailable);
        if (result.entry >= 0) {
            item->setData(Category, index.entries[result.entry].category);
            item->setData(Shortcut, index.entries[result.entry].shortcut);
        } else {
            const bool scoped = scope->currentIndex() != 0;
            item->setData(Category, scoped ? scope->currentText() : right);
        }
        if (!assetPath.isEmpty()) {
            item->setData(PreviewPath, assetPath);
            if (scope->currentIndex() && !row)
                item->setData(AssetCount, int(results.size()));
            auto folder = QFileInfo(assetPath).path();
            if (folder.startsWith("assets/"))
                folder.remove(0, 7);
            if (result.vanilla && scope->currentIndex() != int(SearchIndex::Scope::Vanilla))
                folder.prepend("Vanilla · ");
            item->setData(AssetFolder, folder);
            item->setToolTip(assetPath);
        }
        item->setData(Qt::AccessibleTextRole, accessible);
        list->addItem(item);
    }
}

void SearchDialog::showDetail() {
    const auto row = list->currentRow();
    enterHint->setEnabled(false);
    if (row < 0 || row >= results.size()) {
        detail->setText(scope->currentIndex() == 0 ? "Try a shorter name or a different keyword."
                                                   : "Choose Everything to search all categories.");
        return;
    }
    const auto &result = results[row];
    if (result.entry < 0) {
        enterHint->setText("open");
        enterHint->setEnabled(true);
        detail->setText(result.vanilla ? "Vanilla · " + result.asset + "\nSave to add your version to the pack."
                                       : "Asset · " + result.asset);
        return;
    }
    const auto &entry = index.entries[result.entry];
    enterHint->setText(entry.category == "Open tab" ? "switch" : "run");
    enterHint->setEnabled(entry.unavailable.isEmpty());
    QStringList parts{entry.category + (entry.location.isEmpty() ? QString{} : " · " + entry.location)};
    if (!entry.description.isEmpty() && entry.description != entry.title)
        parts << entry.description;
    if (!entry.unavailable.isEmpty())
        parts << "Unavailable: " + entry.unavailable;
    detail->setText(parts.join('\n'));
}

bool SearchDialog::activateCurrent() {
    const auto row = list->currentRow();
    if (row < 0 || row >= results.size())
        return false;
    const auto result = results[row];
    if (result.entry < 0) {
        auto open = index.openAsset;
        chosen = [open, asset = result.asset] { if (open) open(asset); };
        accept();
        return true;
    }
    const auto &entry = index.entries[result.entry];
    if (!entry.unavailable.isEmpty()) {
        showDetail();
        QApplication::beep();
        return false;
    }
    if (entry.activate)
        chosen = entry.activate;
    else if (entry.action)
        chosen = [action = entry.action] { if (action && action->isEnabled()) action->trigger(); };
    accept();
    return true;
}

bool SearchDialog::eventFilter(QObject *object, QEvent *event) {
    if (object == query && event->type() == QEvent::KeyPress) {
        const int key = static_cast<QKeyEvent *>(event)->key();
        if (key == Qt::Key_Down || key == Qt::Key_Up || key == Qt::Key_PageDown || key == Qt::Key_PageUp) {
            const int step = key == Qt::Key_PageDown || key == Qt::Key_PageUp ? 8 : 1;
            const int direction = key == Qt::Key_Down || key == Qt::Key_PageDown ? 1 : -1;
            if (!results.isEmpty()) {
                const int row = std::clamp(list->currentRow() + direction * step, 0, int(results.size()) - 1);
                if (row >= list->count())
                    appendResults();
                list->setCurrentRow(row);
            }
            return true;
        }
    }
    // Typing while the list has focus continues the query.
    if (object == list && event->type() == QEvent::KeyPress) {
        const auto key = static_cast<QKeyEvent *>(event);
        if (key->key() == Qt::Key_Backspace || key->matches(QKeySequence::Paste) ||
            key->matches(QKeySequence::SelectAll) ||
            (!key->text().isEmpty() && key->text().at(0).isPrint() && !(key->modifiers() & Qt::ControlModifier))) {
            query->setFocus();
            QApplication::sendEvent(query, key);
            return true;
        }
    }
    return QDialog::eventFilter(object, event);
}

// ------------------------------------------------------------------ the Window's index
SearchIndex Window::searchIndex() {
    updateBaselineActions(); // Vanilla Baseline commands report their current availability
    SearchIndex index;
    index.projectRoot = project;
    index.previews = model;
    QSet<QAction *> seen;
    const auto palette = findChild<QAction *>("commandPaletteCommand");
    if (palette)
        seen.insert(palette); // search does not list itself
    const auto unavailableReason = [this](QAction *action, const QList<QMenu *> &chain) -> QString {
        bool menusEnabled = true;
        QString disabledMenu;
        for (auto menu : chain)
            if (!menu->isEnabled()) {
                menusEnabled = false;
                disabledMenu = menu->objectName();
            }
        if (action->isEnabled() && menusEnabled)
            return {};
        const auto name = action->objectName();
        if (name == "manageRecentPacks")
            return "No recent packs yet.";
        if (name == "reopenClosedTab")
            return "No recently closed tabs in this workspace.";
        if (name == "closeDocumentCommand")
            return "Open a texture or model first.";
        if (current() && (name == "layerRaise" || name == "layerToTop"))
            return "This layer is already at the top.";
        if (current() && (name == "layerLower" || name == "layerToBottom"))
            return "This layer is already at the bottom.";
        if (current() && name == "layerDelete")
            return "Keep at least one layer in the texture.";
        if (current() && (name == "layerAdd" || name == "layerDuplicate"))
            return QString("This texture has reached the limit of %1 layers.").arg(Document::LayerLimit);
        if (name == "editUndo")
            return "Nothing to undo in the current document.";
        if (name == "editRedo")
            return "Nothing to redo in the current document.";
        if (QStringList{"editCut", "editCopy", "editClear", "selectNone", "selectInvert", "imageCropSelection",
                        "editDuplicateSelection"}.contains(name) && current())
            return "Select pixels on the canvas first.";
        if (requiresCanvas(disabledMenu) || !current())
            return "Open a texture to use this command.";
        return "Not available in the current context.";
    };
    const auto categoryFor = [](QAction *action, const QStringList &path) {
        const auto name = action->objectName();
        if (name.startsWith("tool-"))
            return QString("Tool");
        if (name.startsWith("workspacePreset-"))
            return QString("Workspace");
        if (qobject_cast<QDockWidget *>(action->parent()) || qobject_cast<QToolBar *>(action->parent()))
            return QString("Panel");
        if (name.startsWith("accent-") || name == "darkThemeCommand" || name == "preferencesCommand" ||
            name == "pixelGridCommand" || path.contains("Theme"))
            return QString("Setting");
        return QString("Command");
    };
    const auto add = [&](QAction *action, const QStringList &path, const QList<QMenu *> &chain) {
        if (!action || action->isSeparator() || !action->isVisible() || seen.contains(action) ||
            cleanText(action->text()).isEmpty())
            return;
        seen.insert(action);
        SearchEntry entry;
        entry.title = cleanText(action->text());
        entry.location = path.join(" › ");
        entry.category = categoryFor(action, path);
        QStringList shortcuts;
        for (const auto &key : action->shortcuts())
            shortcuts << key.toString(QKeySequence::NativeText);
        entry.shortcut = shortcuts.join(", ");
        entry.action = action;
        entry.keywords = aliases().value(action->objectName());
        const auto tip = action->statusTip().isEmpty() ? cleanText(action->toolTip()) : action->statusTip();
        const auto bare = [](QString text) { return text.section(" (", 0, 0).remove(QChar(0x2026)).remove("...").trimmed(); };
        if (bare(tip) != bare(entry.title))
            entry.description = tip;
        const auto recentPath = action->property("recentPackPath").toString();
        if (!recentPath.isEmpty()) {
            entry.title = "Open pack: " + QFileInfo(recentPath).fileName();
            entry.description = QDir::toNativeSeparators(recentPath);
            entry.keywords += QStringList{"recent", "resource pack", recentPath};
        }
        entry.unavailable = unavailableReason(action, chain);
        if (entry.category == "Workspace" || entry.category == "Setting")
            entry.current = action->isCheckable() && action->isChecked();
        if (auto dock = qobject_cast<QDockWidget *>(action->parent())) {
            // Searching for a panel shows it; it never hides an open panel.
            entry.keywords += panelAliases().value(dock->objectName());
            entry.description = dock->isVisible() ? "Panel is open. Enter brings it to the front." : "Shows the panel.";
            entry.activate = [dock] {
                dock->show();
                dock->raise();
                if (auto widget = dock->widget())
                    widget->setFocus(Qt::OtherFocusReason);
            };
        }
        index.entries << entry;
    };
    std::function<void(QMenu *, QStringList, QList<QMenu *>)> walk = [&](QMenu *menu, QStringList path, QList<QMenu *> chain) {
        for (auto action : menu->actions()) {
            if (auto sub = action->menu()) {
                // Saved layouts are user data rather than commands; keep the menu itself out.
                if (sub->objectName() == "activityMenu")
                    continue;
                walk(sub, path + QStringList{cleanText(action->text())}, chain + QList<QMenu *>{sub});
            } else
                add(action, path, chain);
        }
    };
    for (auto action : menuBar()->actions())
        if (auto menu = action->menu())
            walk(menu, {cleanText(action->text())}, {menu});
    // Tools and window commands that are not in any menu (tool strip, canvas shortcuts).
    for (auto action : findChildren<QAction *>()) {
        if (seen.contains(action))
            continue;
        const auto name = action->objectName();
        if (name.startsWith("tool-"))
            add(action, {"Tool strip"}, {});
        else if (actions().contains(action))
            add(action, {"Window"}, {});
    }
    for (auto dock : findChildren<QDockWidget *>())
        add(dock->toggleViewAction(), {"View", "Panels"}, {});

    // Settings: open Preferences at the control.
    const auto setting = [&](const QString &title, const QString &location, const QString &control,
                             const QStringList &keywords) {
        SearchEntry entry;
        entry.title = title;
        entry.category = "Setting";
        entry.location = "Preferences › " + location;
        entry.keywords = keywords;
        entry.activate = [this, control] { preferencesDialog(control); };
        index.entries << entry;
    };
    setting("Theme", "Appearance", "preferenceTheme", {"appearance", "dark", "light", "colour", "mode"});
    setting("Accent colour", "Appearance", "preferenceAccent", {"appearance", "accent", "color", "colour", "violet", "blue"});
    setting("Usage tips in the Inspector", "Editing", "preferenceTips", {"appearance", "tips", "hints", "help"});
    setting("Pixel grid at high zoom", "Editing", "preferencePixelGrid", {"editor", "grid", "pixels"});
    setting("Undo history per document", "Editing", "preferenceHistory", {"editor", "undo", "history", "memory"});
    setting("Reopen the last project at startup", "Startup", "preferenceReopen", {"startup", "restore", "session", "recent"});
    setting("Check for updates at startup", "Startup", "preferenceCheckUpdates", {"startup", "update", "upgrade", "version", "release"});
    setting("Reset workspace layout", "Workspace", "preferenceResetWorkspace", {"workspace", "panels", "layout", "reset"});
    setting("Vanilla texture cache location", "Vanilla textures", "preferenceBaselineLocation", {"vanilla", "baseline", "cache", "folder", "location"});
    setting("Manage cached vanilla textures", "Vanilla textures", "preferenceBaselineManage", {"vanilla", "baseline", "cache", "disk space", "remove", "verify"});
    // Controls that live in panels rather than Preferences.
    const auto control = [&](const QString &title, const QString &location, QDockWidget *dock, QWidget *bar,
                             const QString &name, const QStringList &keywords) {
        SearchEntry entry;
        entry.title = title;
        entry.category = "Setting";
        entry.location = location;
        entry.keywords = keywords;
        entry.activate = [this, dock, bar, name] {
            if (dock) {
                dock->show();
                dock->raise();
            }
            if (bar)
                bar->show();
            if (auto widget = findChild<QWidget *>(name))
                widget->setFocus(Qt::OtherFocusReason);
        };
        index.entries << entry;
    };
    control("Layer opacity", "Layers panel", layersDock, nullptr, "layerOpacitySlider", {"opacity", "alpha", "transparency", "layer"});
    control("Brush opacity", "Tool options bar", nullptr, toolOptions, "brushOpacity", {"opacity", "alpha", "brush", "flow"});
    control("Brush size", "Tool options bar", nullptr, toolOptions, "brushSize", {"brush", "size", "width", "radius"});
    // MCP pages.
    SearchEntry permissions;
    permissions.title = "MCP access and permissions";
    permissions.category = "Setting";
    permissions.location = "Resources › MCP Integration › Access";
    permissions.keywords = {"mcp", "ai", "agent", "permissions", "access", "revoke", "allow", "read-only", "editing"};
    permissions.description = "Allow or revoke an AI agent's access to the current project.";
    permissions.activate = [this] { showMcpAccess(0); };
    index.entries << permissions;
    SearchEntry setup = permissions;
    setup.title = "Set up an AI agent (MCP)";
    setup.location = "Resources › MCP Integration › Agent Setup";
    setup.keywords = {"mcp", "ai", "agent", "claude", "codex", "configure", "connect", "setup", "integration"};
    setup.description = "Add Nova Studio to Claude Desktop, Claude Code, Codex or another MCP client.";
    setup.activate = [this] { showMcpAccess(1); };
    index.entries << setup;

    // Switch directly to the existing page, including unsaved and baseline documents
    // that have no on-disk asset. A background close must not redirect to a different tab.
    for (int i = 0; i < tabs->count(); ++i) {
        QPointer<QWidget> page = tabs->widget(i);
        const auto path = tabPath(page);
        if (path.isEmpty())
            continue;
        SearchEntry entry;
        entry.category = "Open tab";
        entry.location = project.isEmpty() ? path : QDir(project).relativeFilePath(path);
        if (auto canvas = dynamic_cast<Canvas *>(page.data()))
            index.openTextures.insert(entry.location, canvas->document);
        if (const auto id = minecraftIdFor(entry.location); !id.isEmpty())
            entry.keywords << id;
        entry.title = QFileInfo(path).fileName();
        entry.current = page == tabs->currentWidget();
        entry.unsaved = tabDirty(page);
        if (entry.unsaved)
            entry.description = "Unsaved changes";
        entry.activate = [this, page] {
            if (page && tabs->indexOf(page) >= 0)
                tabs->setCurrentWidget(page);
        };
        index.entries << entry;
    }

    // Use the same merged index as Assets. Overrides appear once, and equally
    // ranked project files precede textures from the vanilla baseline.
    if (searchGeneration != model->indexGeneration()) {
        searchAssets.clear();
        searchAssetsLower.clear();
        QStringList vanilla;
        for (const auto &file : model->files()) {
            if (!file.endsWith(".png") && !(file.endsWith(".json") && file.contains("/models/")))
                continue;
            if (baseline.index && model->origin(file) == AssetModel::BaselineRow) {
                if (file.endsWith(".png"))
                    vanilla << file;
            } else
                searchAssets << file;
        }
        searchVanillaStart = vanilla.isEmpty() ? -1 : searchAssets.size();
        searchAssets.append(vanilla);
        searchAssetsLower.reserve(searchAssets.size());
        for (const auto &file : std::as_const(searchAssets))
            searchAssetsLower << file.toLower();
        searchGeneration = model->indexGeneration();
    }
    index.assets = searchAssets;
    index.assetsLower = searchAssetsLower;
    index.vanillaStart = searchVanillaStart;
    index.openAsset = [this, root = project](const QString &asset) {
        if (project != root || !model->hasFile(asset))
            return;
        if (model->origin(asset) == AssetModel::BaselineRow && asset.endsWith(".png"))
            openTexture(project + '/' + asset);
        else
            openRelatedAsset(asset);
    };
    index.finish();
    return index;
}

void Window::commandPalette(bool openTabs) {
    SearchDialog dialog(searchIndex(), this, openTabs ? SearchIndex::Scope::Tabs : SearchIndex::Scope::Everything);
    if (dialog.exec() == QDialog::Accepted && dialog.chosen)
        dialog.chosen();
}
} // namespace nova
