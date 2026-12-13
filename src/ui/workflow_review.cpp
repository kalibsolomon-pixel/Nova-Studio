// SPDX-License-Identifier: GPL-3.0-or-later
#include "window.h"
#include "animation_export.h"
#include "modelpanel.h"
#include "scope.h"
#include "timeline.h"
#include "theme.h"
#include <algorithm>
#include <utility>
#include <QDialog>
#include <QDir>
#include <QHBoxLayout>
#include <QListWidget>
#include <QPainter>
#include <QScrollArea>
#include <QStatusBar>
#include <QTimer>
#include <QVBoxLayout>

namespace nova {
namespace {
class ComparisonPixels : public QWidget {
    QImage pixels;

  protected:
    void paintEvent(QPaintEvent *) override {
        QPainter paint(this);
        constexpr int cell = 8;
        paint.fillRect(rect(), QColor(174, 174, 174));
        for (int y = 0; y < height(); y += cell)
            for (int x = ((y / cell) % 2) * cell; x < width(); x += 2 * cell)
                paint.fillRect(x, y, cell, cell, QColor(126, 126, 126));
        paint.drawImage(rect(), pixels);
    }

  public:
    void setPixels(const QImage &image, int scale) {
        pixels = image;
        setFixedSize(pixels.size() * scale);
        update();
    }
};
}

std::shared_ptr<Document> Window::reviewRaster(const QString &path) const {
    if (!path.isEmpty())
        for (const auto &doc : session.all())
            if (doc->path == project + '/' + path)
                return doc;
    return {};
}

bool Window::isLocalAsset(const QString &path) const {
    if (project.isEmpty() || !mcp::logicalAsset(path))
        return false;
    mcp::Scope scope(project);
    if (auto doc = reviewRaster(path); doc && !doc->revision().exists)
        return scope.vacant(path) && scope.vacant(path + ".mcmeta");
    if (auto edit = modelPanel->openModelDocument(path); edit && edit->provisional())
        return scope.vacant(path);
    return bool(scope.open(path));
}

bool Window::openRelatedAsset(const QString &path) {
    const bool animation = path.endsWith(".png.mcmeta");
    const auto asset = animation ? path.chopped(7) : path;
    if (!isLocalAsset(asset) || (animation && !isLocalAsset(path) &&
                                 !(reviewRaster(asset) && reviewRaster(asset)->animated()))) {
        statusBar()->showMessage("This reference has no available local asset", 5000);
        return false;
    }
    if (asset.endsWith(".png")) {
        if (!reviewRaster(asset) && !pendingAnimationPairs(project + '/' + asset).isEmpty()) {
            statusBar()->showMessage("Open the texture from the project tree to review pending export recovery", 5000);
            return false;
        }
        // Switch directly when possible so a navigation click never triggers export recovery.
        if (auto doc = reviewRaster(asset))
            showTextureDocument(doc);
        else {
            mcp::Scope scope(project);
            if (!scope.open(asset + ".mcmeta") && !scope.vacant(asset + ".mcmeta")) {
                statusBar()->showMessage("The texture metadata failed project containment", 5000);
                return false;
            }
            openTexture(project + '/' + asset);
        }
        if (animation && current() && current()->document->path == project + '/' + asset) {
            ensureTimeline();
            animationDock->show();
            animationDock->raise();
        }
    } else if (modelPanel->catalog()->editable(asset) &&
               !mc::Location::fromAsset(asset, "models").isEmpty()) {
        openModelAsset(asset);
    } else {
        statusBar()->showMessage("This resource can be inspected from the project tree", 5000);
        return false;
    }
    return tabPath(tabs->currentWidget()) == project + '/' + asset;
}

void Window::showRelatedAssets(QString path) {
    if (path.isEmpty())
        path = tabs->currentWidget() ? QDir(project).relativeFilePath(tabPath(tabs->currentWidget())) : nav.selected;
    if (!mcp::logicalAsset(path) || project.isEmpty()) {
        statusBar()->showMessage("Choose an asset in the open pack to see its references.", 5000);
        return;
    }
    if (auto previous = findChild<QDialog *>("relatedAssetsDialog"))
        previous->close();
    auto dialog = new QDialog(this);
    dialog->setObjectName("relatedAssetsDialog");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle("Related Assets");
    auto layout = new QVBoxLayout(dialog);
    auto header = new QHBoxLayout;
    auto button = [dialog](const QString &name, const QString &text) {
        auto action = new QPushButton(text, dialog);
        action->setObjectName("relatedAssets" + name);
        action->setAutoDefault(false);
        return action;
    };
    auto previous = button("Previous", "Back");
    previous->setShortcut(QKeySequence("Alt+Left"));
    previous->setToolTip("Previous reference (Alt+Left)");
    header->addWidget(previous);
    auto asset = ui::sectionTitle({}, dialog);
    asset->setObjectName("relatedAssetsPath");
    asset->setTextFormat(Qt::PlainText);
    asset->setWordWrap(true);
    asset->setTextInteractionFlags(Qt::TextSelectableByMouse);
    header->addWidget(asset, 1);
    layout->addLayout(header);
    auto searchRow = new QHBoxLayout;
    auto filter = new QLineEdit(dialog);
    filter->setObjectName("relatedAssetsFilter");
    filter->setClearButtonEnabled(true);
    filter->setPlaceholderText("Filter references by name, path or relationship…");
    filter->setAccessibleName("Filter related assets");
    searchRow->addWidget(filter, 1);
    auto count = ui::hint({}, dialog);
    count->setObjectName("relatedAssetsCount");
    searchRow->addWidget(count);
    auto earlier = button("PageBack", "Previous page");
    auto later = button("PageNext", "Next page");
    searchRow->addWidget(earlier);
    searchRow->addWidget(later);
    layout->addLayout(searchRow);
    auto list = new QListWidget(dialog);
    list->setObjectName("relatedAssetsList");
    list->setAccessibleName("Related assets and references");
    list->setTextElideMode(Qt::ElideMiddle);
    list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    layout->addWidget(list, 1);
    auto detail = ui::hint({}, dialog);
    detail->setTextFormat(Qt::PlainText);
    detail->setWordWrap(true);
    detail->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(detail);
    auto actions = new QHBoxLayout;
    layout->addLayout(actions);
    auto open = button("Open", "Open asset");
    ui::setPrimary(open);
    auto explore = button("Explore", "Explore links");
    explore->setToolTip("Follow this resource without switching editor tabs.");
    auto back = button("Back", "Return to editor");
    auto create = button("Create", "Create texture…");
    create->setToolTip("Review a new texture at this missing reference.");
    create->hide();
    actions->addWidget(back);
    actions->addStretch();
    actions->addWidget(create);
    actions->addWidget(explore);
    actions->addWidget(open);
    const auto origin = QPointer(tabs->currentWidget());
    const auto root = project;
    struct Link {
        QString relation, target;
        bool diagnostic = false;
    };
    struct Visit {
        QString path, query;
        int offset = 0, row = 0;
    };
    struct Browser {
        QList<Link> links;
        QList<Visit> history;
        int offset = 0;
    };
    auto browser = std::make_shared<Browser>();
    enum { Path = Qt::UserRole, Detail, Explore, MissingTexture };
    constexpr int pageSize = 64;
    // Match the complete graph first. Check files only for the visible page.
    const auto canCreate = [this, root](const QString &target) {
        if (root != project || collection.records.contains(target) || reviewRaster(target) ||
            mc::Location::fromAsset(target, "textures").isEmpty() || !modelPanel->catalog()->providers(target).isEmpty())
            return false;
        mcp::Scope scope(root);
        const auto available = [&](const QString &path) {
            const auto state = scope.vacancy(path);
            return state == mcp::Vacancy::Vacant || state == mcp::Vacancy::Missing;
        };
        const auto editable = nativeDocumentPath(root, root + '/' + target);
        return !editable.isEmpty() && !QFileInfo::exists(editable) && available(target) && available(target + ".mcmeta");
    };
    auto render = [this, root, browser, filter, count, earlier, later, list, canCreate] {
        if (project != root)
            return;
        list->clear();
        const auto query = filter->text().simplified().split(' ', Qt::SkipEmptyParts);
        const auto catalog = modelPanel->catalog();
        QList<int> filtered;
        for (int i = 0; i < browser->links.size(); ++i) {
            const auto &link = browser->links.at(i);
            if (std::all_of(query.cbegin(), query.cend(), [&](const QString &term) {
                return link.target.contains(term, Qt::CaseInsensitive) || link.relation.contains(term, Qt::CaseInsensitive);
            }))
                filtered.append(i);
        }
        const int matches = filtered.size();
        if (browser->offset >= matches)
            browser->offset = 0;
        for (int i = browser->offset; i < qMin(matches, browser->offset + pageSize); ++i) {
            const auto &link = browser->links.at(filtered.at(i));
            const auto &target = link.target;
            const auto doc = target.endsWith(".png.mcmeta") ? reviewRaster(target.chopped(7)) : nullptr;
            const bool local = !link.diagnostic && (isLocalAsset(target) || (doc && doc->animated()));
            const bool base = !local && !link.diagnostic && !catalog->providers(target).isEmpty();
            const auto relation = local || link.diagnostic ? link.relation :
                                  base ? QString("Base resource") : QString("Missing or unsafe reference");
            auto row = new QListWidgetItem(relation + " · " + target, list);
            row->setToolTip(row->text());
            const bool editable = target.endsWith(".png") || target.endsWith(".png.mcmeta") ||
                (!mc::Location::fromAsset(target, "models").isEmpty() && catalog->editable(target));
            if (local && editable)
                row->setData(Path, target);
            if (local)
                row->setData(Explore, target);
            if (!local && !base && !link.diagnostic && canCreate(target))
                row->setData(MissingTexture, target);
            row->setData(Detail, local || link.diagnostic ? row->text() : link.relation + " · " + target +
                (base ? "\nProvided by a base resource." : "\nCheck the reference and the pack path with F8."));
        }
        const bool pages = matches > pageSize;
        earlier->setVisible(pages);
        earlier->setEnabled(browser->offset > 0);
        later->setVisible(pages);
        later->setEnabled(browser->offset + pageSize < matches);
        count->setText(pages ? QString("%1–%2 of %3").arg(browser->offset + 1)
                               .arg(browser->offset + list->count()).arg(matches)
                             : matches == 1 ? QString("1 link") : QString("%1 links").arg(matches));
        if (!matches) {
            auto row = new QListWidgetItem(query.isEmpty() ? "No related local assets" : "No matching references", list);
            row->setData(Detail, query.isEmpty() ? "No references were found in the current index."
                                                 : "Try a shorter name or clear the filter.");
        }
        list->setCurrentRow(0);
    };
    auto populate = [this, browser, previous, asset, filter, list, render](const Visit &visit) {
        const auto &selected = visit.path;
        asset->setText(selected);
        previous->setEnabled(!browser->history.isEmpty());
        const QSignalBlocker guard(filter);
        filter->setText(visit.query);
        browser->offset = visit.offset;
        auto &links = browser->links;
        links.clear();
        const auto catalog = modelPanel->catalog();
        const auto texture = selected.endsWith(".png.mcmeta") ? selected.chopped(7) : selected;
        if (selected.endsWith(".png.mcmeta"))
            links.append({"Spritesheet", texture});
        else if (texture.endsWith(".png")) {
            const auto doc = reviewRaster(texture);
            if ((doc && doc->animated()) || collection.records.contains(texture + ".mcmeta"))
                links.append({"Animation metadata", texture + ".mcmeta"});
        }
        for (const auto &target : catalog->dependencies(selected))
            links.append({target.endsWith(".png") ? "Referenced texture" :
                          mc::Location::fromAsset(selected, "models").isEmpty() ? "Referenced model" : "Parent model", target});
        for (const auto &target : catalog->dependents(selected, false))
            links.append({texture.endsWith(".png") ? "Uses this texture" : "Dependent asset", target});
        const auto id = mc::Location::fromAsset(selected, "models");
        if (!id.isEmpty())
            for (const auto &message : catalog->model(id).diagnostics)
                links.append({"Model reference", message, true});
        render();
        list->setCurrentRow(qBound(0, visit.row, qMax(0, list->count() - 1)));
    };
    connect(list, &QListWidget::currentItemChanged, dialog, [open, explore, detail, create](QListWidgetItem *item) {
        open->setEnabled(item && item->data(Path).isValid());
        explore->setEnabled(item && item->data(Explore).isValid());
        create->setVisible(item && item->data(MissingTexture).isValid());
        detail->setText(item ? item->data(Detail).toString() : QString{});
    });
    connect(create, &QPushButton::clicked, dialog, [this, list, canCreate, render, alive = QPointer(dialog)] {
        const auto item = list->currentItem();
        if (!item)
            return;
        const auto target = item->data(MissingTexture).toString();
        if (!target.isEmpty() && canCreate(target))
            createResourceAsset(target);
        if (alive)
            render();
    });
    const auto follow = [this, root, list, browser, asset, filter, populate](bool edit) {
        if (project != root || !list->currentItem())
            return;
        const auto target = list->currentItem()->data(edit ? Path : Explore).toString();
        if (target.isEmpty() || (edit && !openRelatedAsset(target)))
            return;
        if (browser->history.size() >= 50)
            browser->history.removeFirst();
        browser->history.append({asset->text(), filter->text(), browser->offset, list->currentRow()});
        populate({target, {}});
    };
    connect(open, &QPushButton::clicked, dialog, [follow] { follow(true); });
    connect(explore, &QPushButton::clicked, dialog, [follow] { follow(false); });
    connect(list, &QListWidget::itemActivated, dialog, [follow] { follow(true); });
    connect(filter, &QLineEdit::returnPressed, dialog, [follow] { follow(true); });
    connect(filter, &QLineEdit::textChanged, dialog, [browser, render] { browser->offset = 0; render(); });
    connect(previous, &QPushButton::clicked, dialog, [browser, populate] {
        if (!browser->history.isEmpty())
            populate(browser->history.takeLast());
    });
    connect(earlier, &QPushButton::clicked, dialog, [browser, render] { browser->offset -= pageSize; render(); });
    connect(later, &QPushButton::clicked, dialog, [browser, render] { browser->offset += pageSize; render(); });
    back->setEnabled(bool(origin));
    if (origin)
        connect(origin, &QObject::destroyed, back, [back] { back->setEnabled(false); });
    connect(back, &QPushButton::clicked, dialog, [this, root, origin, dialog] {
        if (project == root && origin && tabs->indexOf(origin) >= 0)
            tabs->setCurrentWidget(origin);
        dialog->close();
    });
    populate({path, {}});
    dialog->resize(660, 380);
    dialog->show();
    filter->setFocus();
}

void Window::rememberComparison(Comparison comparison) {
    comparisons.removeIf([&](const auto &item) { return item.path == comparison.path; });
    constexpr int limit = 4;
    if (comparisons.size() >= limit)
        comparisons.removeFirst();
    comparisons.append(std::move(comparison));
}

void Window::clearComparisons(const QString &path) {
    if (comparisonDialog && (path.isEmpty() || comparisonDialog->property("asset").toString() == path)) {
        comparisonDialog->close();
        comparisonDialog = nullptr;
    }
    if (path.isEmpty())
        comparisons.clear();
    else
        comparisons.removeIf([&](const auto &item) { return item.path == path; });
}

bool Window::comparisonCurrent(const Comparison &comparison) const {
    if (auto edit = modelPanel->openModelDocument(comparison.path))
        return edit->instanceId() == comparison.instance && edit->changeSerial() == comparison.serial;
    if (auto doc = reviewRaster(comparison.path))
        return doc->instanceId() == comparison.instance && doc->changeSerial() == comparison.serial;
    return false;
}

void Window::showComparison(const QString &path, const QString &revision) {
    if (comparisonDialog)
        comparisonDialog->close();
    auto dialog = new QDialog(this);
    comparisonDialog = dialog;
    dialog->setObjectName("revisionComparison");
    dialog->setProperty("asset", path);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle("Compare Revisions");
    auto layout = new QVBoxLayout(dialog);
    auto identity = new QLabel(dialog);
    identity->setObjectName("comparisonIdentity");
    identity->setTextFormat(Qt::PlainText);
    identity->setTextInteractionFlags(Qt::TextSelectableByMouse);
    identity->setWordWrap(true);
    layout->addWidget(identity);
    const auto it = std::find_if(comparisons.cbegin(), comparisons.cend(), [&](const auto &capture) {
        return capture.path == path && capture.afterRevision == revision;
    });
    if (it == comparisons.cend() || !isLocalAsset(path)) {
        identity->setText(path + "\nThe original revision is unavailable for this change.");
        dialog->resize(440, 100);
        dialog->show();
        return;
    }
    const auto capture = *it;
    const auto updateIdentity = [this, identity, capture] {
        identity->setText(capture.path + "\nBefore " + capture.beforeRevision.left(12) +
                          "  ·  After " + capture.afterRevision.left(12) + "  ·  " +
                          (comparisonCurrent(capture) ? "Current" : "Stale snapshot") +
                          (capture.detail.isEmpty() ? QString{} : "\n" + capture.detail));
        identity->setToolTip("Before " + capture.beforeRevision + "\nAfter " + capture.afterRevision);
    };
    updateIdentity();
    auto timer = new QTimer(dialog);
    connect(timer, &QTimer::timeout, dialog, updateIdentity);
    timer->start(250);
    auto toolbar = new QHBoxLayout;
    layout->addLayout(toolbar);
    auto view = new QComboBox(dialog);
    view->setAccessibleName("Preview type");
    view->addItem("Model");
    view->addItem("UV layout");
    view->setVisible(!capture.uvBefore.isNull() || !capture.uvAfter.isNull() ||
                     capture.detail.startsWith("UV face"));
    toolbar->addWidget(view);
    auto mode = new QComboBox(dialog);
    mode->setAccessibleName("Comparison view");
    mode->addItems({"Side by side", "Before only", "After only"});
    toolbar->addWidget(mode);
    auto zoom = new QComboBox(dialog);
    zoom->setAccessibleName("Pixel zoom");
    zoom->addItems({"100%", "200%", "400%", "800%"});
    // Open small textures at a readable integer scale; the view remains pixel-exact.
    const int extent = std::max({capture.before.width(), capture.before.height(),
                                 capture.after.width(), capture.after.height(), 1});
    int fit = 0;
    while (fit < 3 && extent << (fit + 1) <= 256)
        ++fit;
    zoom->setCurrentIndex(fit);
    toolbar->addWidget(zoom);
    toolbar->addStretch();
    auto images = new QHBoxLayout;
    layout->addLayout(images, 1);
    auto addPane = [&](const QString &title) {
        auto pane = new QWidget(dialog);
        auto box = new QVBoxLayout(pane);
        box->setContentsMargins(0, 0, 0, 0);
        auto heading = new QLabel(title, pane);
        heading->setWordWrap(true);
        box->addWidget(heading);
        auto scroll = new QScrollArea(pane);
        scroll->setAccessibleName(title + " preview");
        scroll->setAlignment(Qt::AlignCenter);
        auto pixels = new ComparisonPixels;
        scroll->setWidget(pixels);
        box->addWidget(scroll, 1);
        images->addWidget(pane, 1);
        return [pane, heading, scroll, pixels, title](const QImage &image, int factor, bool visible) {
            pane->setVisible(visible);
            heading->setText(image.isNull() ? title + " · Snapshot unavailable" :
                QString("%1 · %2 × %3 px").arg(title).arg(image.width()).arg(image.height()));
            scroll->setVisible(!image.isNull());
            if (!image.isNull())
                pixels->setPixels(image, factor);
        };
    };
    const auto before = addPane("Before");
    const auto after = addPane("After");
    const auto redraw = [capture, before, after, mode, view, zoom] {
        const auto uv = view->currentIndex() == 1;
        const auto factor = 1 << zoom->currentIndex();
        before(uv ? capture.uvBefore : capture.before, factor, mode->currentIndex() != 2);
        after(uv ? capture.uvAfter : capture.after, factor, mode->currentIndex() != 1);
    };
    for (auto control : {view, mode, zoom})
        connect(control, &QComboBox::currentIndexChanged, dialog, redraw);
    redraw();
    dialog->resize(640, 385);
    dialog->show();
}
} // namespace nova
