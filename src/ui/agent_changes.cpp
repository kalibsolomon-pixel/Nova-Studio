// SPDX-License-Identifier: GPL-3.0-or-later
// Agent Changes: every asset an MCP client or ACP agent edits joins one changeset for review.
#include "window.h"
#include "changeset.h"
#include "changeset_review.h"
#include "inspection.h"
#include "modelpanel.h"
#include "service.h"
#include <QStatusBar>

namespace nova {
namespace {
// Tools whose commit changes one asset named by assetId (or, when created, by the result). Pack-wide
// tools (fix, migrate) keep their own journaled undo; opening, closing and saving drafts change no
// asset content.
bool changesAsset(const QString &tool) {
    if (mcp::readOnlyTool(tool))
        return false;
    static const QStringList prefixes{"nova.texture.", "nova.edit.", "nova.layer.", "nova.uv."};
    static const QStringList tools{"nova.animation.edit", "nova.model.edit", "nova.asset.create",
                                   "nova.pack.bootstrap"};
    return tools.contains(tool) ||
           std::any_of(prefixes.begin(), prefixes.end(), [&](const auto &prefix) { return tool.startsWith(prefix); });
}
} // namespace

void Window::buildAgentChanges(QMenu *view) {
    changesetStore = std::make_shared<mcp::ProjectChangesetStore>(project, &session);
    changesetStore->modelDraft = [this](const QString &path) {
        return modelPanel ? modelPanel->openModelDocument(path) : nullptr;
    };
    changesetStore->modelStep = [this](const std::shared_ptr<mc::ModelEdit> &model, bool redo) {
        return modelPanel && modelPanel->modelHistory(redo, model); // republishes the model views
    };
    changesetStore->renderModel = [this](const QString &path) {
        QString error; // only the model shown in the native preview renders; others have no 3D view
        return modelPanel && modelPanel->openModelDocument(path) ? modelPanel->modelPreviewImage(path, false, 0, &error, true)
                                                                  : QImage();
    };
    changesetStore->restored = [this](const QString &path) {
        if (const auto doc = reviewRaster(path))
            session.notify(doc);
        pendingChanges << path; // a restored saved file: reindex it
        indexDebounce->start();
    };
    changesets = new mcp::ChangesetQueue(changesetStore.get(), this);
    changesDock = new QDockWidget("Agent Changes", this);
    changesDock->setObjectName("agentChangesDock");
    auto panel = new ChangesetReviewPanel(changesets, changesDock);
    changesDock->setWidget(panel);
    addDockWidget(Qt::RightDockWidgetArea, changesDock);
    changesDock->hide();
    view->addAction(changesDock->toggleViewAction());
    // The panel's menu entry counts what waits for review; the panel never opens by itself.
    connect(changesets, &mcp::ChangesetQueue::changed, changesDock, [this] {
        const int pending = changesets->current().count(mcp::ChangeEntry::Status::Pending);
        changesDock->setWindowTitle(pending ? QString("Agent Changes (%1)").arg(pending) : QString("Agent Changes"));
    });
    connect(panel, &ChangesetReviewPanel::openAsset, this, [this](const QString &path) { openRelatedAsset(path); });
    connect(panel, &ChangesetReviewPanel::reported, this,
            [this](const QString &message) { statusBar()->showMessage(message, 6000); });
}

void Window::trackAgentChange(const mcp::Snapshot &snapshot, const mcp::Request &request,
                              std::function<QJsonObject()> &commit) {
    if (!commit || !changesets || !changesAsset(request.tool))
        return;
    const auto asset = request.arguments["assetId"].toString();
    QString path = request.tool == "nova.pack.bootstrap" ? QString("pack.mcmeta")
                   : asset.isEmpty()                     ? QString()
                                                         : mcp::resolveAssetPath(snapshot, asset);
    commit = [this, inner = std::move(commit), path, tool = request.tool]() -> QJsonObject {
        changesets->begin("MCP", mcpService ? mcpService->clientName() : QString());
        changesets->beforeEdit(path);
        auto result = inner();
        if (result.contains("error"))
            return result;
        const auto changed = result["changeSummary"].toObject()["assetPath"].toString(path);
        const auto summary = result["changeSummary"].toObject()["summary"].toString();
        changesets->afterEdit(changed, tool, summary, path.isEmpty() || changed != path);
        return result;
    };
}

} // namespace nova
