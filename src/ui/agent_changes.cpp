// SPDX-License-Identifier: GPL-3.0-or-later
// Agent Changes: every asset an MCP client or ACP agent edits joins one changeset for review.
#include "window.h"
#include "changeset.h"
#include "changeset_review.h"
#include "inspection.h"
#include "imageops.h"
#include "modelpanel.h"
#include "service.h"
#include "theme.h"
#include <QDialog>
#include <QLabel>
#include <QScopeGuard>
#include <QStatusBar>
#include <QVBoxLayout>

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
    connect(&session, &DocumentSession::changed, this, [this](const QUuid &id) {
        if (changesets->current().entries.isEmpty())
            return;
        for (const auto &doc : session.all())
            if (doc->id() == id && doc->revision().exists && !doc->modified()) {
                changesets->savedDraft(doc->instanceId());
                break;
            }
    });
    connect(changesets, &mcp::ChangesetQueue::closeDraft, this, [this](const QString &path, const QUuid &instance) {
        const auto doc = reviewRaster(path);
        if (!doc || doc->instanceId() != instance || doc->revision().exists || doc->strokeOpen())
            return;
        for (int i = 0; i < tabs->count(); ++i)
            if (auto canvas = dynamic_cast<Canvas *>(tabs->widget(i)); canvas && canvas->document == doc) {
                emit tabs->tabCloseRequested(i);
                return;
            }
    });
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

void Window::showAgentChanges(QDialog *dialog, const QString &name, const std::function<void()> &returnToEditor) {
    if (auto existing = dialog->findChild<QDialog *>(name)) {
        existing->showNormal();
        existing->raise();
        existing->activateWindow();
        return;
    }
    auto viewer = new QDialog(dialog);
    viewer->setObjectName(name);
    viewer->setWindowTitle("Agent Changes");
    viewer->setAttribute(Qt::WA_DeleteOnClose);
    auto body = new QVBoxLayout(viewer);
    auto panel = new ChangesetReviewPanel(changesets, viewer);
    body->addWidget(panel, 1);
    auto feedback = ui::hint({});
    feedback->setTextFormat(Qt::PlainText);
    feedback->setWordWrap(true);
    body->addWidget(feedback);
    connect(panel, &ChangesetReviewPanel::reported, feedback, &QLabel::setText);
    connect(panel, &ChangesetReviewPanel::openAsset, viewer, [this, viewer, returnToEditor](const QString &path) {
        if (openRelatedAsset(path)) {
            viewer->close();
            returnToEditor();
        }
    });
    viewer->resize(540, 520);
    viewer->show();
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
        // An ACP turn ends its own group. A standalone commit has no turn-ended signal.
        const bool standalone = !changesets->current().running;
        changesets->begin("MCP", mcpService ? mcpService->clientName() : QString());
        auto finish = qScopeGuard([this, standalone] {
            if (standalone)
                changesets->end();
        });
        changesets->beforeEdit(path);
        auto result = inner();
        if (result.contains("error")) {
            const auto details = result["error"].toObject()["details"].toObject();
            if (tool == "nova.texture.create_png" && details["draftPreserved"].toBool())
                changesets->afterEdit(details["path"].toString(), tool, "Created draft · Save incomplete", true);
            return result;
        }
        const auto change = result["changeSummary"].toObject();
        const auto changed = change["assetPath"].toString(path);
        auto summary = change["summary"].toString();
        if (summary.isEmpty()) {
            QStringList names;
            for (const auto &value : change["operations"].toArray()) {
                auto command = value.toObject()["command"].toString();
                if (command.isEmpty())
                    continue;
                if (const auto info = ops::find(command))
                    names << info->name;
                else {
                    command.replace('_', ' ');
                    command[0] = command.at(0).toUpper();
                    names << command;
                }
            }
            summary = names.isEmpty() ? mcp::toolDisplayName(tool) : names.join(" → ");
        }
        changesets->afterEdit(changed, tool, summary, path.isEmpty() || changed != path);
        return result;
    };
}

} // namespace nova
