// SPDX-License-Identifier: GPL-3.0-or-later
#include "service.h"
#include "guides.h"
#include "handoff.h"
#include "scope.h"
#include <QFileInfo>
#include <QJsonDocument>
#include <QScopedValueRollback>
#include <QSet>
#include <QtConcurrent>
#include <utility>
#include <qt_windows.h>

namespace nova::mcp {
QJsonObject Service::agentContext(const QString &asset, const QStringList &targets) {
    if (!authenticated || stale || shuttingDown || root.isEmpty())
        return {};
    Snapshot current;
    current.root = root;
    current.rootIdentity = rootIdentity;
    current.projectId = projectId;
    current.generation = generation;
    current.idKey = idKey;
    if (!snapshot(current, "nova.workflow.prepare"))
        return {};
    Scope scope(root, rootIdentity);
    const auto available = [&](const QString &path) {
        if (!current.index.records.contains(path) || !logicalAsset(path))
            return false;
        if (current.provisional.contains(path))
            return scope.vacant(path) && (!path.endsWith(".png") || scope.vacant(path + ".mcmeta"));
        return bool(scope.open(path));
    };
    QJsonObject context{{"projectId", projectId}, {"generation", generation}, {"minecraftVersion", current.version},
                        {"indexRevision", current.indexRevision}};
    if (!asset.isEmpty() && current.revisions.contains(asset) && available(asset)) {
        context["assetId"] = assetIdentifier(current, asset);
        context["expectedRevision"] = current.revisions.value(asset);
    }
    if (!targets.isEmpty()) {
        if (targets.size() > 64)
            return {};
        QJsonArray handles;
        QHash<QString, QString> selected;
        for (const auto &path : targets) {
            if (!path.endsWith(".png") || !available(path))
                return {};
            const auto id = assetIdentifier(current, path);
            selected.insert(id, path);
            handles.append(QJsonObject{{"assetId", id},
                                       {"expectedRevision", current.revisions.value(path, "current")}});
        }
        taskTargets = std::move(selected);
        context["targets"] = handles;
    }
    return context;
}
static void copyDrawing(QJsonObject &arguments, const QJsonObject &drawing) {
    for (const auto key : {"palette", "rows", "pngBase64"})
        if (drawing.contains(key))
            arguments[key] = drawing.value(key);
}
QJsonObject PixelOverlay::pixelArguments(const QJsonObject &drawing) const {
    QJsonObject arguments{{"x", 0}, {"y", 0}, {"width", size.width()}, {"height", size.height()}, {"mode", "over"}};
    copyDrawing(arguments, drawing);
    return arguments;
}
QString Service::openPixelDraft(quint64 expectedGrant, const QString &destination, const QJsonObject &drawing,
                                const std::optional<PixelOverlay> &overlay) {
    const auto allowed = [&] {
        return authenticated && editing && !stale && !shuttingDown && !root.isEmpty() && serial == expectedGrant;
    };
    if (!allowed() || !editHandler)
        return "This drawing needs its original editing session.";
    if (pendingEdit || worker || !queued.isEmpty())
        return "Wait for the current Nova operation to finish, then try again.";
    // The destination belongs to the user's task. The response supplies only pixels.
    Request request;
    if (overlay) {
        const auto current = agentContext(destination);
        if (overlay->revision.isEmpty() || current["expectedRevision"] != overlay->revision || !current.contains("assetId"))
            return "The texture changed or closed. Request a fresh overlay before applying it.";
        request.tool = "nova.texture.put_pixels";
        request.arguments = overlay->pixelArguments(drawing);
        request.arguments["assetId"] = current["assetId"];
        request.arguments["expectedRevision"] = overlay->revision;
        request.arguments["layer"] = overlay->layer.toString(QUuid::WithoutBraces);
    } else {
        const auto ns = destination.section('/', 1, 1);
        auto path = destination.section('/', 3);
        path.chop(4);
        if (destination.isEmpty() || creationAssetPath(ns, path, false) != destination)
            return "Choose a valid pack texture path.";
        request.tool = "nova.texture.create_png";
        request.arguments = {{"namespace", ns}, {"path", path}};
        copyDrawing(request.arguments, drawing);
    }
    request.arguments["projectId"] = projectId;
    request.arguments["generation"] = generation;
    for (const auto &value : toolDefinitions()) {
        const auto definition = value.toObject();
        if (definition["name"] == request.tool) {
            auto error = checkArguments(request.arguments, definition["inputSchema"].toObject());
            if (!error.isEmpty())
                return error.message;
            break;
        }
    }
    Snapshot current;
    current.root = root;
    current.rootIdentity = rootIdentity;
    current.projectId = projectId;
    current.generation = generation;
    current.idKey = idKey;
    if (!snapshot(current, request.tool))
        return "Nova is updating the pack index. Try again shortly.";
    Commit commit;
    const auto result = editHandler(current, request, true, commit);
    if (!commit || !allowed())
        return result["error"].toObject()["message"].toString("Unable to prepare this draft.");
    const auto published = commit();
    if (published.contains("error"))
        return published["error"].toObject()["message"].toString("Unable to open this draft.");
    beginReview(request);
    finishReview(published);
    if (overlay && !published["changed"].toBool())
        return "No pixels changed. Check the selection and the overlay's transparency.";
    lastEdit = (overlay ? "Applied overlay · " : "Opened pixel art draft · ") + destination;
    validationFindings.clear();
    lastValidation = "Edited document has not been validated.";
    emit changed();
    return {};
}

bool readOnlyTool(const QString &tool) {
    // An allowlist: a tool added later is a mutation until it is listed here.
    static const QSet<QString> readOnlyTools{
        "nova.project.info", "nova.assets.list", "nova.asset.inspect", "nova.texture.inspect",
        "nova.animation.inspect", "nova.model.inspect", "nova.pack.validate", "nova.assets.context",
        "nova.assets.inspect_batch", "nova.workflow.prepare", "nova.workflow.validate_changes",
        "nova.workflow.plan", "nova.edit.capabilities", "nova.edit.preview", "nova.asset.create_preview",
        "nova.asset.preview_image", "nova.guide.list", "nova.guide.get", "nova.drafts.list",
        "nova.vanilla.list", "nova.vanilla.texture", "nova.asset.relationships", "nova.texture.read",
        "nova.texture.analyze", "nova.pack.migrate_plan"};
    return readOnlyTools.contains(tool);
}
Service::Service(std::function<bool(Snapshot &, const QString &)> provider, QObject *parent)
    : QObject(parent), snapshot(std::move(provider)) {
    server.setSocketOptions(QLocalServer::UserAccessOption);
    server.setListenBacklogSize(1);
    server.setMaxPendingConnections(1);
    connect(&server, &QLocalServer::newConnection, this, &Service::accept);
    for (auto timer : {&handshake, &deadline})
        timer->setSingleShot(true);
    connect(&handshake, &QTimer::timeout, this, [this] {
        fail("A connection did not authenticate in time.");
        closeSocket();
        emit changed();
    });
    connect(&deadline, &QTimer::timeout, this, [this] {
        cancel->store(true);
        if (!suppress)
            send(toolReply(pendingId, toolError("operation_canceled", "The operation exceeded its deadline.")));
        suppress = true;
    });
}
Service::~Service() { shutdown(); }

bool Service::authorize(const QString &project, bool allowEditing) {
    if (shuttingDown || project.isEmpty())
        return false;
    if (review.project != project) {
        review = {};
        lastValidation.clear();
        validationFindings.clear();
    }
    revoke();
    ++serial;
    lastError.clear();
    const Scope scope(project);
    rootIdentity = scope.identity();
    if (rootIdentity.isEmpty()) {
        fail("This project directory cannot be authorized safely.");
        return false;
    }
    relationships = std::make_shared<RelationshipCache>();
    root = project;
    generation = randomToken();
    projectId = randomToken();
    idKey = randomToken().toLatin1();
    grant = randomToken();
    if (!server.listen("nova-mcp-" + grant.left(32))) {
        grant.clear();
        root.clear();
        fail("The local MCP endpoint could not be opened.");
        return false;
    }
    editing = allowEditing;
    state = "Waiting for client";
    // Offer the waiting grant to the next agent that starts nova-mcp.exe (see handoff.h). The offer
    // does not expire: access lasts until Revoke, a project change or shutdown.
    offerFailure.clear();
    if (handoff::publish({grant, QFileInfo(project).fileName(), 0}, &offerFailure))
        offered = grant;
    emit changed();
    return true;
}
void Service::withdrawOffer() {
    if (!offered.isEmpty())
        handoff::withdraw(std::exchange(offered, QString{}));
}
void Service::revoke() {
    taskTargets.clear();
    clientFilter = nullptr;
    editing = false;
    withdrawOffer();
    server.close();
    grant.clear();
    closeSocket();
    root.clear();
    relationships.reset();
    lastEdit.clear();
    stale = false;
    state = "Disabled";
    emit changed();
}
// A connected client went away. The authorization is a user decision that outlives one agent
// process, so unless the project changed or Nova is closing, offer the same project and permission
// again under a fresh single-use code and wait for the next bridge. The used code stays invalid
// because the pipe is named after the new code, and a client filter keeps restricting who may
// connect. Revoke, a project change and shutdown still end the access.
void Service::dropConnection() {
    if (!authenticated)
        return closeSocket();
    closeSocket();
    if (shuttingDown || root.isEmpty() || stale)
        revoke();
    else
        rearm();
}
void Service::rearm() {
    if (shuttingDown || root.isEmpty() || stale || socket || !grant.isEmpty())
        return;
    grant = randomToken();
    if (!server.listen("nova-mcp-" + grant.left(32))) {
        grant.clear();
        revoke();
        fail("The local MCP endpoint could not be reopened.");
        return;
    }
    state = "Waiting for client";
    offerFailure.clear();
    if (handoff::publish({grant, QFileInfo(root).fileName(), 0}, &offerFailure))
        offered = grant;
    emit changed();
}
void Service::shutdown() {
    if (shuttingDown)
        return;
    shuttingDown = true;
    revoke();
}
void Service::projectChanged() {
    taskTargets.clear();
    review = {};
    lastValidation.clear();
    validationFindings.clear();
    if (root.isEmpty()) {
        emit changed();
        return;
    }
    if (!authenticated) {
        revoke();
        fail("The active project changed. Authorize the new project to connect.");
        return;
    }
    stale = true;
    relationships.reset();
    lastEdit.clear();
    lastValidation.clear();
    editing = false;
    if (pendingEdit) {
        const auto error = toolError("stale_project", "The authorized project has changed.");
        if (workflow && publishingEdit == editSequence) {
            workflow->stopReason = error;
        } else {
            pendingEdit = false;
            ++editSequence;
            send(toolReply(pendingId, workflow ? workflowResult("stopped", error) : error,
                           workflow && workflow->fullText));
            workflow.reset();
        }
    }
    state = "Project changed";
    if (cancel)
        cancel->store(true);
    if (worker && !suppress) {
        send(toolReply(pendingId, toolError("stale_project", "The authorized project has changed.")));
        suppress = true;
    }
    emit changed();
}
void Service::fail(const QString &message) {
    lastError = message;
    emit changed();
}
void Service::closeSocket() {
    handshake.stop();
    if (cancel)
        cancel->store(true);
    suppress = true;
    authenticated = false;
    if (pendingEdit && reviewingEdit)
        stopReview("connection_closed");
    pendingEdit = false;
    workflow.reset();
    queued.clear();
    ++editSequence;
    if (socket) {
        auto connection = std::exchange(socket, nullptr);
        connection->disconnect(this);
        connection->abort();
        connection->deleteLater();
    }
}
void Service::accept() {
    while (auto incoming = server.nextPendingConnection()) {
        if (socket || grant.isEmpty()) {
            incoming->abort();
            incoming->deleteLater();
            continue;
        }
        socket = incoming;
        socket->setReadBufferSize(RequestLimit + 1);
        protocol = Protocol{};
        handshake.start(5000);
        connect(socket, &QLocalSocket::readyRead, this, &Service::receive);
        connect(socket, &QLocalSocket::disconnected, this, [this] { dropConnection(); });
        receive();
    }
}
void Service::send(const QJsonObject &message) {
    if (!socket)
        return;
    QElapsedTimer queue;
    queue.start();
    auto line = QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n';
    if (line.size() > ResponseLimit)
        line = QJsonDocument(toolReply(message["id"],
            toolError("response_limit", "The result exceeded the response budget.")))
            .toJson(QJsonDocument::Compact) + '\n';
    if (socket->bytesToWrite() + line.size() > ResponseLimit * 2 || socket->write(line) < 0)
        dropConnection();
    emit responseQueued(queue);
    // Every operation ends with a reply (or, when canceled, with its worker finishing), so a
    // queued call is considered after each one.
    scheduleDrain();
}
void Service::scheduleDrain() {
    if (queued.isEmpty() || drainScheduled)
        return;
    drainScheduled = true;
    QTimer::singleShot(0, this, &Service::drain);
}
void Service::drain() {
    drainScheduled = false;
    QScopedValueRollback scope(draining, true);
    while (!pendingEdit && !worker && !queued.isEmpty() && socket && authenticated)
        dispatch(queued.takeFirst());
}
void Service::sendProgress(const QJsonValue &token, int progress, int total, const QString &message) {
    if (!token.isNull() && !token.isUndefined() && socket && authenticated)
        send(progressNotification(token, progress, total, message));
}
void Service::receive() {
    // Yield after a small batch so malformed traffic cannot monopolize the GUI.
    for (int i = 0; i < 16 && socket; ++i) {
        if (!socket->canReadLine() && socket->bytesAvailable() <= RequestLimit)
            return;
        const auto line = socket->readLine(RequestLimit + 2);
        if (!authenticated) {
            if (line != grant.mid(32).toLatin1() + '\n') {
                fail("A connection supplied an invalid code.");
                closeSocket();
                return;
            }
            ULONG client = 0;
            if (clientFilter && (!GetNamedPipeClientProcessId(HANDLE(socket->socketDescriptor()), &client) ||
                                 !clientFilter(qint64(client)))) {
                fail("A connection from a process outside this agent session was refused.");
                closeSocket();
                return;
            }
            authenticated = true;
            handshake.stop();
            withdrawOffer();
            grant.clear();
            server.close();
            lastError.clear();
            state = "Connected";
            emit changed();
            continue;
        }
        if (line.size() > RequestLimit || !line.endsWith('\n')) {
            send(rpcError(QJsonValue(), -32600, "Request exceeds the framing limit"));
            if (socket)
                socket->disconnectFromServer();
            return;
        }
        const auto previousClient = protocol.clientName();
        QElapsedTimer parsing;
        parsing.start();
        const auto request = protocol.receive(line);
        if (request.tool == "nova.animation.edit" || request.tool == "nova.edit.batch" ||
            request.tool == "nova.edit.undo" || request.tool == "nova.edit.redo" ||
            request.tool == "nova.asset.create" || request.tool == "nova.texture.create_png" ||
            request.tool == "nova.asset.preview_image" ||
            request.tool == "nova.workflow.execute" || request.tool == "nova.workflow.plan" ||
            request.tool == "nova.model.edit" || request.tool == "nova.uv.edit" ||
            !compactTextureCommand(request.tool).isEmpty())
            emit requestParsed(parsing);
        if (protocol.clientName() != previousClient)
            emit changed();
        if (!request.cancelId.isNull()) {
            const auto waiting = std::find_if(queued.begin(), queued.end(),
                                              [&](const Request &item) { return item.id == request.cancelId; });
            if (waiting != queued.end()) {
                // Never started: drop it without a reply, as for a canceled read.
                queued.erase(waiting);
            } else if (pendingEdit && request.cancelId == pendingId) {
                // Publication is synchronous and must report its actual outcome.
                if (publishingEdit != editSequence) {
                    pendingEdit = false;
                    ++editSequence;
                    const auto error = toolError("operation_canceled", "Publication stopped at the next document boundary.");
                    if (reviewingEdit)
                        stopReview("operation_canceled");
                    send(toolReply(pendingId, workflow ? workflowResult("stopped", error) : error,
                                   workflow && workflow->fullText));
                    workflow.reset();
                    emit changed();
                } else if (workflow) {
                    workflow->stopReason = toolError("operation_canceled", "Publication stopped at a document boundary.");
                }
            } else if (worker && request.cancelId == pendingId) {
                cancel->store(true);
                suppress = true;
            }
        } else if (!request.response.isEmpty()) {
            send(request.response);
        } else if (!request.resource.isEmpty()) {
            readResource(request);
        } else if (!request.tool.isEmpty()) {
            dispatch(request);
        }
    }
    if (socket && (socket->canReadLine() || socket->bytesAvailable() > RequestLimit))
        QTimer::singleShot(0, this, &Service::receive);
}
void Service::beginReview(const Request &request) {
    review = {randomToken(), root, clientName(), request.tool, "Preparing", {}, {}};
    auto stages = request.arguments["stages"].toArray();
    if (request.tool == "nova.texture.adjust_bulk")
        stages = request.arguments["targets"].toArray();
    if (stages.isEmpty())
        stages.append(request.arguments);
    for (const auto &value : stages) {
        const auto args = value.toObject();
        ReviewStage stage;
        stage.assetId = args["assetId"].toString();
        auto operations = args["operations"].toArray();
        if (request.tool == "nova.texture.adjust_bulk")
            operations = request.arguments["operations"].toArray();
        if (args.contains("operation"))
            operations.append(args["operation"]);
        if (args.contains("parameters"))
            operations.append(args["parameters"]);
        for (const auto &operation : operations)
            stage.operations << operation.toObject()["command"].toString().left(48);
        if (stage.operations.isEmpty())
            stage.operations << request.tool.section('.', -1);
        review.stages.append(stage);
    }
}
void Service::updateReviewStage(qsizetype index, const QString &stageState, const QJsonObject &result) {
    if (index < 0 || index >= review.stages.size())
        return;
    auto &stage = review.stages[index];
    stage.state = stageState;
    if (stageState == "Rejected")
        stage.message = result["error"].toObject()["message"].toString().left(600);
    const auto path = result["changeSummary"].toObject()["assetPath"].toString();
    if (!path.isEmpty())
        stage.path = path;
    stage.revision = result["revision"].toString(result["document"].toObject()["revision"].toString());
    stage.changed = result["changed"].toBool();
    if (result.contains("assetId"))
        stage.assetId = result["assetId"].toString();
    if (stageState == "Committed" && (review.tool == "nova.texture.create_png" || review.tool == "nova.asset.create")) {
        stage.outcome = result["status"] == "saved" ? "Saved" : "Draft created";
        stage.operations = {review.tool == "nova.texture.create_png" ? "Create pixel art" : "Create asset"};
    }
}
void Service::finishReview(const QJsonObject &result) {
    const auto error = result["error"].toObject();
    const auto code = error["code"].toString();
    const auto details = error["details"].toObject();
    if (review.tool == "nova.drafts.save" || review.tool == "nova.drafts.save_all") {
        const auto response = code.isEmpty() ? result : details;
        const auto saved = response["saved"].toArray(), failed = response["failed"].toArray();
        if (code.isEmpty() || !failed.isEmpty() || !saved.isEmpty()) {
            review.stages.clear();
            const auto append = [this](const QJsonArray &rows, bool success) {
                for (const auto &value : rows) {
                    const auto row = value.toObject();
                    ReviewStage stage;
                    stage.path = row["path"].toString();
                    stage.revision = row["revision"].toString();
                    stage.state = success ? "Committed" : "Rejected";
                    stage.outcome = success ? "Saved" : "Draft kept";
                    stage.message = row["message"].toString();
                    review.stages.append(stage);
                }
            };
            append(failed, false);
            append(saved, true);
            review.state = review.stages.isEmpty() ? "Nothing to save" :
                QString("%1 saved · %2 not saved").arg(saved.size()).arg(failed.size());
            review.error = code;
            return;
        }
    }
    if (review.tool == "nova.texture.create_png" && details["draftPreserved"].toBool()) {
        auto &stage = review.stages.first();
        stage.path = details["path"].toString();
        stage.assetId = details["assetId"].toString();
        stage.revision = details["revision"].toString();
        stage.state = "Committed";
        stage.changed = true;
        stage.outcome = "Draft kept";
        stage.message = error["message"].toString();
        stage.operations.clear();
        review.state = "Save incomplete";
        review.error = code;
    } else if (!code.isEmpty())
        stopReview(code, code != "operation_canceled" && code != "stale_project");
    else if (review.tool == "nova.workflow.plan")
        review.state = "Ready";
    else {
        updateReviewStage(0, "Committed", result);
        review.state = "Completed";
        review.error.clear();
    }
}
void Service::stopReview(const QString &code, bool rejected) {
    if (review.state != "Preparing" && review.state != "Prepared" && review.state != "Executing")
        return;
    review.error = code;
    // Stages after a rejected stage were never attempted; they were not interrupted.
    const auto stopped = code == "operation_canceled" ? QString("Canceled")
                         : rejected                   ? QString("Not run")
                                                      : QString("Interrupted");
    bool committed = false;
    for (auto &stage : review.stages) {
        if (stage.state == "Committed") {
            committed = true;
        } else if (stage.state == "Rejected") {
            continue;
        } else if (rejected && (stage.state == "Pending" || stage.state == "Executing")) {
            stage.state = "Rejected";
            rejected = false;
        } else {
            stage.state = stopped;
        }
    }
    const bool hasRejection = std::any_of(review.stages.begin(), review.stages.end(),
                                         [](const auto &stage) { return stage.state == "Rejected"; });
    review.state = committed ? "Partially committed" : hasRejection ? QString("Rejected") : stopped;
}
QJsonObject Service::workflowResult(const QString &status, const QJsonObject &failure) const {
    if (!workflow->bulkTargets.isEmpty()) {
        auto results = workflow->results;
        for (qsizetype i = results.size(); i < workflow->bulkTargets.size(); ++i) {
            results.append(QJsonObject{{"assetId", workflow->bulkTargets.at(i).toObject()["assetId"]},
                                       {"status", "not_run"}});
        }
        QJsonObject result{{"status", status}, {"results", results}, {"committed", workflow->committed},
                           {"rejected", workflow->results.size() - workflow->committed}};
        if (!failure.isEmpty())
            result["failure"] = failure["error"];
        return result;
    }
    QJsonObject result{{"status", status}, {"stages", workflow->results}, {"totalStages", workflow->total}};
    const auto code = failure["error"].toObject()["code"].toString();
    if (!failure.isEmpty())
        result["failure"] = failure["error"];
    QJsonArray outcomes;
    for (int i = 0; i < workflow->total; ++i) {
        const auto state = i < workflow->results.size() ? QString("committed") :
            code == "operation_canceled" ? QString("canceled") :
            i == workflow->results.size() && code != "stale_project" ? QString("rejected") :
            QString("interrupted");
        outcomes.append(QJsonObject{{"stage", i}, {"prepared", true}, {"status", state}});
    }
    result["stageOutcomes"] = outcomes;
    return result;
}

void Service::appendBulkPreview(const Snapshot &scope, const Workflow &progress, QJsonObject &response) {
    QJsonArray ids, revisions;
    for (const auto &value : progress.results) {
        const auto row = value.toObject();
        if (row["status"] != "committed")
            continue;
        ids.append(row["assetId"]);
        revisions.append(row["revision"]);
        if (ids.size() == 16)
            break;
    }
    if (ids.isEmpty())
        return;
    // An optional image must never hide the outcomes of already committed edits.
    try {
        Commit unused;
        Request request{pendingId, "nova.asset.preview_image", {{"assetIds", ids}, {"maxEdge", 64}}};
        auto preview = editHandler(scope, request, false, unused);
        if (preview.contains("error")) {
            response["previewError"] = preview["error"];
            return;
        }
        const auto tiles = preview["assets"].toArray();
        for (int i = 0; i < ids.size(); ++i)
            if (i >= tiles.size() || tiles.at(i)["assetId"] != ids.at(i) || tiles.at(i)["revision"] != revisions.at(i)) {
                response["previewError"] = toolError("revision_conflict", "A texture changed before preview.")["error"];
                return;
            }
        const auto image = preview.take("_pngImage");
        preview["truncated"] = progress.committed > ids.size();
        auto withImage = response;
        withImage["preview"] = preview;
        withImage["_pngImage"] = image;
        const auto reply = toolReply(pendingId, withImage, progress.fullText);
        if (image.isString() && QJsonDocument(reply).toJson(QJsonDocument::Compact).size() < ResponseLimit) {
            response = std::move(withImage);
            return;
        }
    } catch (...) {
        // The edits and undo history are independent of the preview renderer.
    }
    response["previewError"] = toolError("preview_unavailable", "Use nova.asset.preview_image for a smaller group.")["error"];
}

void Service::publishBulk(quint64 sequence, const std::shared_ptr<Workflow> &progress,
                          const std::shared_ptr<Snapshot> &scope, const QJsonArray &operations) {
    if (socket && socket->canReadLine())
        receive();
    if (!pendingEdit || sequence != editSequence)
        return;
    auto canContinue = [&] {
        if (progress->elapsed.hasExpired(30000) && progress->stopReason.isEmpty())
            progress->stopReason = toolError("operation_canceled", "The bulk edit exceeded its 30-second deadline.");
        return pendingEdit && sequence == editSequence && progress->stopReason.isEmpty();
    };
    if (!progress->lookup.remaining.isEmpty() && canContinue()) {
        if (!progress->lookup.advance(*scope)) {
            QTimer::singleShot(0, this, [this, sequence, progress, scope, operations] {
                publishBulk(sequence, progress, scope, operations);
            });
            return;
        }
        for (auto &stage : review.stages)
            if (stage.path.isEmpty())
                stage.path = scope->resolvedTargets.value(stage.assetId);
    }
    const auto index = progress->results.size();
    const auto target = progress->bulkTargets.at(index).toObject();
    const auto asset = target["assetId"].toString();
    const auto reviewId = review.id;
    if (canContinue()) {
        review.state = "Executing";
        updateReviewStage(index, "Executing");
        auto args = target;
        args["generation"] = scope->generation;
        args["projectId"] = scope->projectId;
        bool opened = false;
        QString path;
        QJsonObject result;
        try {
            QScopedValueRollback publication(publishingEdit, sequence);
            result = [&]() -> QJsonObject {
                if (args["expectedRevision"] == "current") {
                    auto openArgs = args;
                    openArgs.remove("expectedRevision");
                    Commit open;
                    const auto preflight = editHandler(*scope, Request{pendingId, "nova.asset.open", openArgs}, true, open);
                    if (!open)
                        return preflight;
                    const auto document = open();
                    if (document.contains("error"))
                        return document;
                    opened = document["opened"].toBool();
                    path = document["path"].toString();
                    args["expectedRevision"] = document["revision"];
                }
                auto checkpoint = [&] {
                    if (socket && socket->canReadLine())
                        receive();
                    return canContinue();
                };
                if (!checkpoint())
                    return {};
                args["operations"] = operations;
                args["include"] = "summary";
                Commit edit;
                const Request request{pendingId, "nova.edit.batch", args, {}, {}, false, checkpoint};
                const auto preflight = editHandler(*scope, request, true, edit);
                if (!checkpoint())
                    return {};
                return edit ? edit() : preflight;
            }();
        } catch (...) {
            result = toolError("internal_failure", "Nova could not complete this asset's edit.");
        }
        if (!result.isEmpty()) {
            const bool rejected = result.contains("error");
            if (review.id == reviewId && !reviewId.isEmpty()) {
                if (review.stages[index].path.isEmpty())
                    review.stages[index].path = path;
                updateReviewStage(index, rejected ? "Rejected" : "Committed", result);
            }
            if (!rejected && result["changed"].toBool()) {
                validationFindings.clear();
                lastValidation = "Edited documents have not been validated.";
            }
            if (!pendingEdit || sequence != editSequence) {
                emit changed();
                return;
            }
            QJsonObject row{{"assetId", asset}, {"opened", opened}, {"status", rejected ? "rejected" : "committed"}};
            if (rejected) {
                row["error"] = result["error"];
            } else {
                ++progress->committed;
                path = result["changeSummary"].toObject()["assetPath"].toString(path);
                for (const auto key : {"revision", "dirty", "changed", "undoAvailable"})
                    row[key] = result[key];
            }
            if (path.isEmpty() && review.id == reviewId && !reviewId.isEmpty())
                path = review.stages[index].path;
            if (!path.isEmpty())
                row["path"] = path;
            progress->results.append(row);
            sendProgress(progress->progressToken, int(progress->results.size()), progress->total,
                         QString("%1 %2").arg(rejected ? "Rejected" : "Committed", path.isEmpty() ? asset : path));
        }
    }
    if (!pendingEdit || sequence != editSequence)
        return;
    const bool complete = progress->results.size() == progress->total;
    lastEdit = QString("Bulk adjustment · %1/%2 committed").arg(progress->committed).arg(progress->total);
    if (complete || !canContinue()) {
        pendingEdit = false;
        if (complete) {
            if (!review.id.isEmpty())
                review.state = progress->committed == progress->total ? "Completed" : "Completed with failures";
        } else {
            stopReview(progress->stopReason["error"].toObject()["code"].toString());
        }
        auto response = workflowResult(complete ? "complete" : "stopped", complete ? QJsonObject{} : progress->stopReason);
        if (complete && progress->returnPreview)
            appendBulkPreview(*scope, *progress, response);
        workflow.reset();
        send(toolReply(pendingId, response, progress->fullText));
    }
    emit changed();
    if (pendingEdit && sequence == editSequence)
        QTimer::singleShot(0, this, [this, sequence, progress, scope, operations] {
            publishBulk(sequence, progress, scope, operations);
        });
}

void Service::publishWorkflow(quint64 sequence, const std::shared_ptr<Workflow> &progress,
                              const std::shared_ptr<QList<Commit>> &commits) {
    if (socket && socket->canReadLine())
        receive();
    if (!pendingEdit || sequence != editSequence)
        return;
    const auto index = progress->results.size();
    const auto reviewId = review.id;
    if (!reviewId.isEmpty()) {
        review.state = "Executing";
        updateReviewStage(index, "Executing");
        emit changed();
    }
    QJsonObject result;
    try {
        QScopedValueRollback publication(publishingEdit, sequence);
        result = commits->at(index)();
    } catch (...) {
        result = toolError("internal_failure", "The native operation failed.");
    }
    const bool failed = result.contains("error");
    if (!pendingEdit || sequence != editSequence) {
        // A native signal can deliver disconnect after the commit has started.
        if (!failed && !reviewId.isEmpty() && review.id == reviewId) {
            updateReviewStage(index, "Committed", result);
            review.state = index + 1 == progress->total ? "Completed" : "Partially committed";
            if (review.state == "Completed")
                review.error.clear();
            emit changed();
        }
        return;
    }
    if (!failed) {
        progress->results.append(result);
        updateReviewStage(index, "Committed", result);
        sendProgress(progress->progressToken, int(progress->results.size()), progress->total,
                     "Committed " + result["changeSummary"].toObject()["assetPath"].toString());
    }
    lastEdit = QString("Workflow · %1/%2 stages completed").arg(progress->results.size()).arg(progress->total);
    const auto path = result["changeSummary"].toObject()["assetPath"].toString();
    if (!path.isEmpty())
        lastEdit += " · " + path.left(100);
    if (!failed && result["changed"].toBool()) {
        validationFindings.clear();
        lastValidation = "Edited documents have not been validated.";
    }
    const bool complete = progress->results.size() == progress->total;
    if (failed || !progress->stopReason.isEmpty() || complete) {
        if (!complete)
            lastEdit += " · Stopped";
        pendingEdit = false;
        const auto failure = failed ? result : complete ? QJsonObject{} : progress->stopReason;
        if (!review.id.isEmpty()) {
            if (complete)
                review.state = "Completed";
            else
                stopReview(failure["error"].toObject()["code"].toString(), failed);
        }
        const auto response = workflowResult(complete ? "complete" : "stopped", failure);
        workflow.reset();
        send(toolReply(pendingId, response, progress->fullText));
    }
    emit changed();
    if (pendingEdit && sequence == editSequence)
        QTimer::singleShot(0, this, [this, sequence, progress, commits] { publishWorkflow(sequence, progress, commits); });
}

void Service::readResource(const Request &request) {
    // Only the style notes reach the service; guides are static and answered by the protocol.
    const QJsonObject data{{"uri", request.resource}};
    if (shuttingDown)
        return send(rpcError(request.id, -32002, "Nova Studio is closing.", data));
    if (stale || root.isEmpty())
        return send(rpcError(request.id, -32002, "Style notes are unavailable: the active project changed after this "
                             "connection was authorized. Ask the user to authorize the current project.", data));
    Snapshot current;
    current.root = root;
    current.rootIdentity = rootIdentity;
    current.idKey = idKey;
    current.projectId = projectId;
    current.generation = generation;
    if (!snapshot(current, "resources/read"))
        return send(rpcError(request.id, -32002, "The live project is not ready. Try again shortly.", data));
    send(resourceReply(request.id, request.resource, "application/json",
                       QString::fromUtf8(QJsonDocument(current.styleNotes).toJson(QJsonDocument::Indented))));
}
void Service::dispatch(const Request &request) {
    auto reject = [&](const QString &code, const QString &message) {
        send(toolReply(request.id, toolError(code, message)));
    };
    if (shuttingDown)
        return reject("application_shutting_down", "Nova Studio is closing.");
    if (stale)
        return reject("stale_project", "The active project changed after this connection was authorized. Ask the "
                                       "user to authorize the current project in Nova.");
    if (request.tool != "nova.project.info" && request.arguments["generation"] != generation)
        return reject("stale_project", "The generation does not match this connection. Call nova.project.info "
                                       "and use its generation.");
    // Waiting calls go first: a new call joins the queue until it is empty.
    if (pendingEdit || worker || (!queued.isEmpty() && !draining)) {
        // A duplicate outstanding ID, running or queued, cannot be answered unambiguously.
        if (((pendingEdit || !suppress) && request.id == pendingId) ||
            std::any_of(queued.cbegin(), queued.cend(), [&](const Request &item) { return item.id == request.id; })) {
            revoke();
            return;
        }
        if (queued.size() >= QueueLimit)
            return reject("busy", QString("%1 earlier MCP operations of this connection are still running or "
                                          "waiting; retry after one of them replies.").arg(queued.size() + 1));
        queued.append(request);
        return;
    }
    // Draft listing and adoption read live editor state synchronously, like capabilities.
    const bool adopt = request.tool == "nova.drafts.adopt";
    const bool capability = request.tool == "nova.edit.capabilities" || request.tool == "nova.drafts.list" || adopt;
    const bool save = request.tool == "nova.drafts.save" || request.tool == "nova.drafts.save_all";
    const bool plan = request.tool == "nova.workflow.plan";
    const bool execute = request.tool == "nova.workflow.execute";
    const bool bulk = request.tool == "nova.texture.adjust_bulk";
    const bool preview = request.tool == "nova.edit.preview" || plan || request.tool == "nova.asset.preview_image" ||
        request.tool == "nova.asset.create_preview";
    const bool prepare = request.tool == "nova.workflow.prepare";
    const bool validate = request.tool == "nova.workflow.validate_changes";
    // Anything not explicitly read-only needs editing permission. Adopt is gated below without being a mutation.
    const bool mutation = !adopt && !readOnlyTool(request.tool);
    if ((mutation || adopt) && !editing)
        return reject("permission_denied", save || adopt
            ? "This connection has read-only access. Saving and adopting documents need the user to choose "
              "Allow editing in Nova."
            : "This connection has read-only access.");
    if (request.arguments.contains("projectId") && request.arguments["projectId"] != projectId)
        return reject("stale_project", "The projectId does not belong to this connection. Call nova.project.info "
                                       "and use its projectId.");
    if (bulk) {
        QSet<QString> targets;
        const auto rows = request.arguments["targets"].toArray();
        for (const auto &row : rows) {
            const auto asset = row.toObject()["assetId"].toString();
            if (targets.contains(asset))
                return reject("invalid_arguments", "Use each assetId once per bulk edit.");
            targets.insert(asset);
        }
    }
    Snapshot data;
    data.root = root;
    data.rootIdentity = rootIdentity;
    data.idKey = idKey;
    data.projectId = projectId;
    data.generation = generation;
    data.relationships = relationships;
    if (request.tool == "nova.project.info")
        for (const auto &item : request.arguments["textures"].toArray()) {
            const auto path = projectTexturePath(item.toString());
            if (!path.isEmpty())
                data.textureTargets.insert(assetIdentifier(data, path));
        }
    if (request.tool == "nova.texture.read" || request.tool == "nova.texture.analyze") {
        if (request.arguments.contains("assetId"))
            data.textureTargets.insert(request.arguments["assetId"].toString());
        for (const QJsonValue &asset : request.arguments["assetIds"].toArray())
            data.textureTargets.insert(asset.toString());
    }
    if (!mutation && !preview && !snapshot(data, request.tool))
        return reject("validation_unavailable", "The project index is updating (for example after a save or a file change). Retry shortly.");
    if (mutation || capability || preview) {
        if (!editHandler)
            return reject("editing_unavailable", "No editor is available for this project.");
        if (capability) {
            Commit unused;
            send(toolReply(request.id, editHandler(data, request, editing, unused), request.arguments["verbosity"] == "full"));
            return;
        }
        pendingEdit = true;
        pendingId = request.id;
        const auto sequence = ++editSequence;
        reviewingEdit = mutation || plan;
        if (reviewingEdit) {
            beginReview(request);
            emit changed();
        }
        QTimer::singleShot(0, this, [this, request, sequence, preview, plan, execute, mutation, bulk] {
            if (!pendingEdit || sequence != editSequence)
                return;
            auto finish = [this, request, sequence, mutation, plan](const QJsonObject &result) {
                if (!pendingEdit || sequence != editSequence)
                    return;
                pendingEdit = false;
                const auto replyGeneration = generation;
                if ((mutation || plan) && !review.id.isEmpty())
                    finishReview(result);
                if (mutation && request.tool.startsWith("nova.drafts.save")) {
                    const auto error = result.value("error").toObject()["code"].toString();
                    const auto details = result.value("error").toObject()["details"].toObject();
                    const auto saved = error.isEmpty() ? result["saved"].toArray() : details["saved"].toArray();
                    const auto failed = error.isEmpty() ? result["failed"].toArray() : details["failed"].toArray();
                    lastEdit = QString("%1 · %2 saved · %3 not saved").arg(request.tool).arg(saved.size())
                                   .arg(error.isEmpty() || !failed.isEmpty() ? failed.size() : 1);
                    if (!error.isEmpty())
                        lastEdit += " · " + error;
                } else if (mutation) {
                    const auto error = result.value("error").toObject()["code"].toString();
                    const auto summary = result["changeSummary"].toObject();
                    lastEdit = request.tool + (error.isEmpty()
                        ? QString(" · %1 · %2 · %3").arg(summary["assetPath"].toString().left(100),
                            result["changed"].toBool() ? "Applied" : "No change",
                            result["undoAvailable"].toBool() ? "Undo available at edit" : "No undo at edit")
                        : " · " + error);
                    if (error.isEmpty() && result["changed"].toBool()) {
                        validationFindings.clear();
                        lastValidation = "Edited document has not been validated.";
                        if (request.tool == "nova.texture.create_png")
                            emit pngCreated(result["path"].toString(), result["documentId"].toString());
                    }
                }
                if (mutation || plan)
                    emit changed();
                if (authenticated && generation == replyGeneration)
                    send(toolReply(request.id, result, request.arguments["verbosity"] == "full"));
            };
            if (stale || (!editing && !preview))
                return finish(toolError("stale_project", "Editing authorization expired."));
            Snapshot current;
            current.root = root;
            current.rootIdentity = rootIdentity;
            current.idKey = idKey;
            current.projectId = projectId;
            current.generation = generation;
            QElapsedTimer dispatchSnapshot;
            dispatchSnapshot.start();
            if (!snapshot(current, request.tool))
                return finish(toolError("validation_unavailable", "The project index is updating (for example after a save or a file change). Retry shortly."));
            emit editSnapshotTaken(dispatchSnapshot);
            if (mutation || plan)
                for (auto &stage : review.stages)
                    stage.path = current.openAssetPaths.value(stage.assetId);
            try {
                if (bulk) {
                    // Fail before the first commit rather than at the target that finds no free tab.
                    int opening = 0;
                    for (const auto &value : request.arguments["targets"].toArray()) {
                        const auto row = value.toObject();
                        opening += row["expectedRevision"] == "current" && !current.openAssetPaths.contains(row["assetId"].toString());
                    }
                    if (current.freeDocumentSlots >= 0 && opening > current.freeDocumentSlots)
                        return finish(toolError("open_limit", QString("%1 targets are not open, but only %2 more "
                            "documents can be opened. Close documents without unsaved changes (nova.asset.close) or "
                            "send fewer targets.").arg(opening).arg(current.freeDocumentSlots),
                            {{"closedTargets", opening}, {"freeDocumentSlots", current.freeDocumentSlots}}));
                    const auto progress = std::make_shared<Workflow>();
                    progress->fullText = request.arguments["verbosity"] == "full";
                    progress->bulkTargets = request.arguments["targets"].toArray();
                    progress->returnPreview = request.arguments["returnPreview"].toBool();
                    for (auto &stage : review.stages) {
                        const auto &id = stage.assetId;
                        if (!stage.path.isEmpty())
                            continue;
                        // A prepared task or project lookup supplied the handles. Recheck against this
                        // snapshot, then leave file containment and revision checks to the editor.
                        const auto path = taskTargets.value(id);
                        if (!path.isEmpty() && current.index.records.contains(path) && logicalAsset(path) &&
                            assetIdentifier(current, path) == id) {
                            current.resolvedTargets.insert(id, path);
                            stage.path = path;
                        } else
                            progress->lookup.remaining.insert(id);
                    }
                    progress->total = int(progress->bulkTargets.size());
                    progress->progressToken = request.progressToken;
                    progress->elapsed.start();
                    workflow = progress;
                    publishBulk(sequence, progress, std::make_shared<Snapshot>(std::move(current)),
                                request.arguments["operations"].toArray());
                    return;
                }
                if (plan || execute) {
                    const auto stages = request.arguments["stages"].toArray();
                    QSet<QString> targets;
                    QJsonArray previews;
                    auto commits = std::make_shared<QList<Commit>>();
                    const auto continuePreparation = [this, sequence] {
                        emit preparationCheckpoint();
                        // Poll only the transport. Dispatch remains guarded by pendingEdit,
                        // and no nested GUI event loop runs while a draft is being built.
                        if (socket && !socket->canReadLine())
                            socket->waitForReadyRead(0);
                        if (socket && socket->canReadLine())
                            receive();
                        return pendingEdit && sequence == editSequence && !stale;
                    };
                    for (const auto &value : stages) {
                        auto args = value.toObject();
                        const auto asset = args["assetId"].toString();
                        if (targets.contains(asset))
                            return finish(toolError("invalid_arguments", "Use one stage per document."));
                        targets.insert(asset);
                        args["generation"] = current.generation;
                        args["projectId"] = current.projectId;
                        if (request.arguments.contains("include"))
                            args["include"] = request.arguments["include"];
                        Commit commit;
                        const Request stage{request.id, plan ? "nova.edit.preview" : "nova.edit.batch",
                                            args, {}, {}, execute, continuePreparation};
                        const auto result = editHandler(current, stage, editing, commit);
                        if (!pendingEdit || sequence != editSequence)
                            return;
                        if (result.contains("error"))
                            return finish(result);
                        updateReviewStage(commits->size() + previews.size(), plan ? "Ready" : "Prepared");
                        if (plan)
                            previews.append(result);
                        else if (!commit)
                            return finish(toolError("internal_failure", "A workflow stage could not be prepared."));
                        else
                            commits->append(std::move(commit));
                    }
                    if (plan)
                        return finish({{"status", "ready"}, {"stages", previews}, {"totalStages", stages.size()}});
                    auto state = std::make_shared<Workflow>();
                    state->fullText = request.arguments["verbosity"] == "full";
                    state->total = int(stages.size());
                    state->progressToken = request.progressToken;
                    workflow = state;
                    review.state = "Prepared";
                    lastEdit = QString("Workflow · %1 stages prepared").arg(state->total);
                    emit changed();
                    emit editPrepared();
                    QTimer::singleShot(0, this, [this, sequence, state, commits] {
                        publishWorkflow(sequence, state, commits);
                    });
                    return;
                }
                Commit commit;
                const auto result = editHandler(current, request, editing, commit);
                if (!commit)
                    return finish(result);
                if (mutation) {
                    review.state = "Prepared";
                    updateReviewStage(0, "Prepared");
                    emit changed();
                }
                emit editPrepared();
                // Let Qt deliver disconnect, cancellation, and editor events before publishing.
                QTimer::singleShot(0, this, [this, sequence, finish, mutation, commit = std::move(commit)] {
                    if (socket && socket->canReadLine())
                        receive();
                    if (!pendingEdit || sequence != editSequence)
                        return;
                    try {
                        QScopedValueRollback publication(publishingEdit, sequence);
                        if (mutation && !review.id.isEmpty()) {
                            review.state = "Executing";
                            updateReviewStage(0, "Executing");
                            emit changed();
                        }
                        const auto reviewId = review.id;
                        const auto result = commit();
                        if (mutation && (!pendingEdit || sequence != editSequence) &&
                            !reviewId.isEmpty() && review.id == reviewId && !result.contains("error")) {
                            finishReview(result);
                            emit changed();
                        }
                        finish(result);
                    } catch (...) {
                        finish(toolError("internal_failure", "Nova could not complete the operation."));
                    }
                });
            } catch (...) {
                finish(toolError("internal_failure", "Nova could not prepare the operation."));
            }
        });
        return;
    }
    cancel = std::make_shared<std::atomic_bool>(false);
    pendingId = request.id;
    suppress = false;
    worker = new QFutureWatcher<QJsonObject>(this);
    auto active = worker;
    connect(active, &QFutureWatcherBase::finished, this,
            [this, active, prepare, validate, revisions = data.revisions,
             records = validate ? data.diskRecords : QMap<QString, AssetIdentity>{},
             version = data.version, provisional = data.provisional, request] {
        deadline.stop();
        worker = nullptr;
        cancel.reset();
        if (!suppress) {
            QJsonObject result;
            try {
                result = active->result();
            } catch (...) {
                result = toolError("internal_failure", "Nova could not complete the operation.");
            }
            if (request.tool == "nova.project.info" && result.contains("targets")) {
                taskTargets.clear();
                for (const QJsonValue row : result["textures"].toArray())
                    taskTargets.insert(row["assetId"].toString(), row["path"].toString());
            }
            if (prepare) {
                beginReview(request);
                review.stages.clear();
                const auto rows = result["results"].toArray();
                for (const auto &value : rows) {
                    const auto row = value.toObject();
                    ReviewStage stage;
                    stage.path = row["path"].toString();
                    stage.assetId = row["assetId"].toString();
                    stage.state = row["documentOpen"].toBool() ? "Prepared" : "Unavailable";
                    review.stages.append(stage);
                }
                if (result.contains("error"))
                    stopReview(result["error"].toObject()["code"].toString(), true);
                else {
                    result["permission"] = editing ? "editing" : "read_only";
                    review.state = "Prepared";
                }
                emit changed();
            }
            if (validate) {
                if (!result.contains("error")) {
                    Snapshot current;
                    current.root = root;
                    current.idKey = idKey;
                    if (!snapshot(current, "validation_revision_check") || current.version != version ||
                        !current.diskRecords.isSharedWith(records) || current.provisional != provisional ||
                        current.revisions != revisions)
                        result = toolError("revision_conflict", "The editor state changed during validation.");
                }
                const auto error = result.value("error").toObject()["code"].toString();
                const auto counts = result.value("counts").toObject();
                lastValidation = error.isEmpty()
                    ? QString("Last validation · %1 errors · %2 warnings")
                        .arg(counts["Error"].toInt()).arg(counts["Warning"].toInt())
                    : "Validation · " + error;
                validationFindings.clear();
                for (const auto &finding : result["diagnostics"].toArray()) {
                    if (validationFindings.size() >= 32) {
                        validationFindings << "Additional findings were omitted.";
                        break;
                    }
                    const auto item = finding.toObject();
                    validationFindings << QString("%1 · %2 · %3")
                        .arg(item["severity"].toString(), item["code"].toString(),
                             item["message"].toString().left(256));
                }
                emit changed();
            }
            send(toolReply(pendingId, result, request.arguments["verbosity"] == "full"));
        }
        active->deleteLater();
        scheduleDrain(); // a canceled read ends without a reply
    });
    // Relationship and cache requests may resolve a full vanilla resource stack (thousands of JSON files).
    const bool sourced = request.tool == "nova.asset.relationships" || request.tool == "nova.texture.analyze" ||
        request.tool.startsWith("nova.vanilla.") || (request.tool == "nova.texture.read" &&
            request.arguments["assetId"].toString().startsWith("vanilla:"));
    deadline.start(validate || request.tool == "nova.pack.validate" ? 60000 : sourced ? 30000 : 10000);
    worker->setFuture(QtConcurrent::run(
        [data = std::move(data), tool = request.tool, args = request.arguments, cancellation = cancel] {
            return inspect(data, tool, args, cancellation);
        }));
}
}
