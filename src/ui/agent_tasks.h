// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <QStringList>
#include <QSize>
#include <QJsonObject>
#include <QJsonArray>
#include <QImage>
#include <QSet>
#include <QUuid>
#include <functional>
#include <memory>
#include <vector>
class QWidget;

namespace nova {
class AssetModel;
class Document;
bool agentTextureFolder(const QString &path);
struct AgentTaskContext {
    QString asset, preferredFolder;
    QStringList folders, files, openAssets;
    QHash<QString, std::weak_ptr<Document>> openTextures;
    AssetModel *previews = nullptr;
    std::vector<QRgb> colours;
    std::function<QImage(const QString &)> referenceImage;
    QJsonObject styleNotes;
    bool editing = false;
    bool acceptsImages = false;
    bool chatOnly = false;
    std::function<bool(const QString &)> occupied;
};
struct AgentTask {
    enum Kind { Draw, Retexture, Recolour, Related, Audit };
    Kind kind = Draw;
    QString message, asset, instructions;
    QString path, output;
    QSize size;
    QUuid documentId, layer, frame;
    QJsonArray palette;
    QString referencePath;
    QJsonObject referencePixels;
    QImage previewReference; // an explicitly selected earlier chat reply
    QJsonObject styleNotes;
    QStringList targets;
    QString summary() const;
    bool chatPreview() const {
        return kind == Draw && output == "review" && styleNotes.isEmpty() && referencePath.isEmpty();
    }
    bool matches(const QString &text) const {
        // Keep the context when the user edits their brief below the task instructions.
        return !message.isEmpty() && text.section('\n', 0, targets.size()) == message.section('\n', 0, targets.size());
    }
};
// Only active for an explicit Review in chat turn. Never follows links or reads paths.
struct ArtworkReply {
    QString path;
    QSize size;
    QString text, png;
    QJsonArray palette;
    bool overflow = false;
    void append(const QString &chunk);
    void attach(const QJsonObject &content);
    QString decode(QJsonObject &drawing, QImage &pixels) const;
};
// Returns an editable message. Opening or accepting this dialog never sends a turn.
AgentTask prepareAgentTask(QWidget *parent, const QString &brief, const AgentTaskContext &context,
                           const AgentTask &previous);
} // namespace nova
