// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "inspection.h"
#include "protocol.h"
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QLocalServer>
#include <QLocalSocket>
#include <QTimer>
#include <functional>
#include <optional>

namespace nova::mcp {
constexpr int MaxOpenTextureDocuments = 32;
struct PixelOverlay {
    QString revision;
    QUuid layer, frame;
    QSize size;
    QJsonObject pixelArguments(const QJsonObject &drawing) const;
};
// True only for tools that never change the project or an open document. Everything else,
// including a tool not listed anywhere, needs editing permission.
bool readOnlyTool(const QString &tool);
struct ReviewStage {
    QString path, assetId, state = "Pending", revision;
    QStringList operations;
    bool changed = false;
    QString outcome, message;
};
struct WorkflowReview {
    QString id, project, client, tool, state, error;
    QList<ReviewStage> stages;
};
class Service : public QObject {
    Q_OBJECT
    QLocalServer server;
    QLocalSocket *socket = nullptr;
    QTimer handshake, deadline;
    Protocol protocol;
    QString grant, root, generation, projectId, state = "Disabled", lastError;
    QString offered, offerFailure; // the code currently offered to agents through the handoff file
    void withdrawOffer();
    QByteArray rootIdentity, idKey;
    bool editing = false;
    QString lastEdit, lastValidation;
    QStringList validationFindings;
    WorkflowReview review;
    void beginReview(const Request &request);
    void updateReviewStage(qsizetype index, const QString &state, const QJsonObject &result = {});
    void finishReview(const QJsonObject &result);
    void stopReview(const QString &code, bool rejected = false);
    std::shared_ptr<RelationshipCache> relationships;
    QHash<QString, QString> taskTargets;
    bool pendingEdit = false, reviewingEdit = false;
    quint64 editSequence = 0;
    quint64 publishingEdit = 0;
  public:
    using Commit = std::function<QJsonObject()>;
  private:
    using EditHandler = std::function<QJsonObject(const Snapshot &, const Request &, bool, Commit &)>;
    EditHandler editHandler;
    bool authenticated = false, stale = false, shuttingDown = false;
    QFutureWatcher<QJsonObject> *worker = nullptr;
    std::shared_ptr<std::atomic_bool> cancel;
    QJsonValue pendingId;
    bool suppress = false;
    std::function<bool(Snapshot &, const QString &)> snapshot;
    std::function<bool(qint64)> clientFilter;
    quint64 serial = 0;
    void accept();
    void receive();
    void send(const QJsonObject &message);
    void closeSocket();
    // A connected client went away without the authorization ending: re-offer the grant with a
    // fresh single-use code (agents restart their MCP server process often). Stale projects,
    // shutdown and a missing root still revoke.
    void dropConnection();
    void rearm();
    void fail(const QString &message);
    void dispatch(const Request &request);
    void readResource(const Request &request);
    // Calls that arrive while another operation runs wait here and are dispatched in order when it
    // finishes, so an agent's parallel calls are not refused. Beyond QueueLimit they get "busy".
    static constexpr qsizetype QueueLimit = 4;
    QList<Request> queued;
    bool drainScheduled = false, draining = false;
    void scheduleDrain();
    void drain();
    void sendProgress(const QJsonValue &token, int progress, int total, const QString &message);
    struct Workflow {
        QJsonArray results;
        int total = 0;
        QJsonObject stopReason;
        QJsonArray bulkTargets;
        bool returnPreview = false;
        TargetLookup lookup;
        QElapsedTimer elapsed;
        int committed = 0;
        bool fullText = false;
        QJsonValue progressToken; // the call's _meta.progressToken; null when progress was not requested
    };
    std::shared_ptr<Workflow> workflow;
    QJsonObject workflowResult(const QString &status, const QJsonObject &failure = {}) const;
    void appendBulkPreview(const Snapshot &scope, const Workflow &progress, QJsonObject &response);
    void publishWorkflow(quint64 sequence, const std::shared_ptr<Workflow> &state,
                         const std::shared_ptr<QList<Commit>> &commits);
    void publishBulk(quint64 sequence, const std::shared_ptr<Workflow> &state,
                     const std::shared_ptr<Snapshot> &scope, const QJsonArray &operations);
  public:
    explicit Service(std::function<bool(Snapshot &, const QString &)> snapshot, QObject *parent);
    ~Service() override;
    bool authorize(const QString &project, bool allowEditing = false);
    // Restricts the current grant to clients whose process the filter accepts (by process id), for
    // example only bridges started by an agent Nova launched. A refused client does not consume the
    // grant. Cleared by revoke() and by the next authorize(); a re-armed grant keeps the filter, so
    // only that agent session's processes may reconnect.
    void setClientFilter(std::function<bool(qint64 pid)> filter) { clientFilter = std::move(filter); }
    // Changes with every authorize(), so a caller can tell whether the grant it made is still current.
    quint64 grantSerial() const { return serial; }
    bool clientConnected() const { return authenticated; }
    // Only handles that this client can already obtain through the Nova tools.
    QJsonObject agentContext(const QString &asset, const QStringList &targets = {});
    // Explicit user action on a reviewed ACP drawing. Never saves or replaces a file.
    QString openPixelDraft(quint64 grantSerial, const QString &destination, const QJsonObject &drawing,
                           const std::optional<PixelOverlay> &overlay = {});
    void setEditHandler(EditHandler handler) { editHandler = std::move(handler); }
    QString permission() const {
        return root.isEmpty() || stale ? "Disabled" : editing ? "Editing allowed" : "Read-only";
    }
    void revoke();
    void projectChanged();
    void shutdown();
    QString connectionCode() const { return grant; }
    // True while the waiting grant is offered to the next agent that starts nova-mcp.exe.
    bool offeredToAgents() const { return !offered.isEmpty(); }
    QString offerProblem() const { return offerFailure; }
    QString authorizedProject() const { return root; }
    QString status() const { return state; }
    QString clientName() const { return authenticated ? protocol.clientName() : QString{}; }
    const WorkflowReview &workflowReview() const { return review; }
    QString editActivity() const { return lastEdit; }
    QStringList reviewValidationFindings() const { return validationFindings; }
    QString validationActivity() const { return lastValidation; }
    QString error() const { return lastError; }
  signals:
    void changed();
    void pngCreated(const QString &path, const QString &documentId);
    void editPrepared();
    void preparationCheckpoint();
    void requestParsed(const QElapsedTimer &timer);
    void responseQueued(const QElapsedTimer &timer);
    void editSnapshotTaken(const QElapsedTimer &timer);
};
}
