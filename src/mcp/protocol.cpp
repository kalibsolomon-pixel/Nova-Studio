// SPDX-License-Identifier: GPL-3.0-or-later
#include "protocol.h"
#include "build_identity.h"
#include "guides.h"
#include "imageops.h"
#include <QHash>
#include <QJsonDocument>
#include <QMap>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSet>
#include <QStringConverter>
#include <cmath>

namespace nova::mcp {
namespace {
constexpr auto Version = "2025-11-25";

QJsonObject reply(const QJsonValue &id, const QJsonObject &result) {
    return {{"jsonrpc", "2.0"}, {"id", id}, {"result", result}};
}
QJsonObject stringField(int max, const QString &pattern = {}) {
    QJsonObject field{{"type", "string"}, {"maxLength", max}};
    if (!pattern.isEmpty())
        field["pattern"] = pattern;
    return field;
}
QJsonObject textureAssetField() {
    return stringField(264, "^(?:[a-f0-9]{64}|vanilla:[a-z0-9_./-]+\\.png)$");
}
QJsonObject described(QJsonObject field, const QString &description) {
    field["description"] = description;
    return field;
}
QJsonObject integerField(int min, int max) {
    return {{"type", "integer"}, {"minimum", min}, {"maximum", max}};
}
QJsonObject objectSchema(const QJsonObject &properties, const QJsonArray &required) {
    return {{"type", "object"}, {"properties", properties}, {"required", required},
            {"additionalProperties", false}};
}
QJsonObject outputSchema(const QString &name) {
    QJsonObject fields;
    QJsonArray required;
    auto add = [&](const char *key, QJsonValue type) {
        fields[key] = QJsonObject{{"type", type}};
        required.append(key);
    };
    if (name == "nova.project.info") {
        for (auto key : {"projectId", "generation", "name", "minecraftVersion"})
            add(key, "string");
        add("assetCount", "integer");
        add("indexRevision", "string");
        add("namespaces", "array");
        add("validationAvailable", "boolean");
        for (auto key : {"packFormat", "minFormat", "maxFormat"})
            add(key, QJsonArray{"integer", "array", "null"});
        add("styleNotes", "object");
        add("unsavedCount", "integer");
        for (auto key : {"textures", "targets"})
            fields[key] = QJsonObject{{"type", "array"}};
    } else if (name == "nova.guide.list") {
        for (auto key : {"guideVersions", "novaVersions", "topics"})
            add(key, "array");
        add("uriTemplate", "string");
        add("index", "string");
    } else if (name == "nova.guide.get") {
        for (auto key : {"uri", "topic", "version", "title", "mimeType", "text"})
            add(key, "string");
    } else if (name == "nova.drafts.list") {
        add("projectId", "string");
        add("generation", "string");
        add("unsavedCount", "integer");
        add("hiddenCount", "integer");
        add("drafts", "array");
    } else if (name == "nova.drafts.adopt") {
        for (auto key : {"documentId", "assetId", "path", "type", "revision", "draftRevision"})
            add(key, "string");
        for (auto key : {"dirty", "adopted", "undoAvailable"})
            add(key, "boolean");
    } else if (name == "nova.drafts.save" || name == "nova.drafts.save_all") {
        add("projectId", "string");
        add("status", "string");
        add("saved", "array");
        add("failed", "array");
        add("unsavedCount", "integer");
    } else if (name == "nova.assets.list") {
        add("generation", "string");
        add("assets", "array");
        add("nextOffset", QJsonArray{"integer", "null"});
    } else if (name == "nova.assets.inspect_batch" || name == "nova.workflow.prepare") {
        add("generation", "string");
        add("projectId", "string");
        add("results", "array");
        if (name == "nova.workflow.prepare") {
            add("permission", "string");
            add("constraints", "object");
        }
    } else if (name == "nova.assets.context") {
        add("generation", "string");
        add("projectId", "string");
        add("assets", "array");
        add("references", "array");
        add("warnings", "array");
        add("truncated", "boolean");
    } else if (name == "nova.edit.preview") {
        for (auto key : {"assetId", "revision", "permission"})
            add(key, "string");
        add("operations", "array");
        add("undoAvailable", "boolean");
        add("validationRequired", "boolean");
    } else if (name == "nova.pack.validate" || name == "nova.workflow.validate_changes") {
        if (name == "nova.workflow.validate_changes") {
            add("projectId", "string");
            add("revisions", "array");
            add("validationSources", "object");
        }
        if (name == "nova.pack.validate") {
            add("drafts", "object");
            add("minecraftVersion", "string");
            add("sources", "object");
            add("limitations", "array");
        }
        add("generation", "string");
        add("diagnostics", "array");
        add("counts", "object");
        for (auto key : {"files", "inspected", "milliseconds"})
            add(key, "integer");
        add("truncated", "boolean");
    } else if (name == "nova.vanilla.list" || name == "nova.vanilla.texture") {
        for (auto key : {"projectId", "generation", "version", "identity", "selection", "cached", "projectVersion"})
            add(key, "string");
        add("matchesProjectVersion", "boolean");
        add("provenance", "object");
        add("verification", "object");
        if (name == "nova.vanilla.list") {
            add("textures", "array");
            add("matched", "integer");
            add("entryFiles", "integer");
            add("nextOffset", QJsonArray{"integer", "null"});
        } else {
            for (auto key : {"path", "sha256", "origin", "mimeType"})
                add(key, "string");
            add("bytes", "integer");
            add("width", QJsonArray{"integer", "null"});
            add("height", QJsonArray{"integer", "null"});
            add("imageIncluded", "boolean");
            add("projectOverride", "boolean");
            add("limits", "object");
            add("animationMetadata", QJsonArray{"object", "null"});
            fields["preview"] = QJsonObject{{"type", "object"}}; // only with maxEdge or pixelGrid
        }
    } else if (name == "nova.pack.bootstrap") {
        add("created", "boolean");
        add("changed", "boolean");
        add("createdDirectories", "array");
        add("minecraftVersion", "string");
        add("packFormat", QJsonArray{"integer", "null"});
        add("changeSummary", "object");
    } else if (name == "nova.pack.migrate_plan") {
        for (auto key : {"generation", "from", "to", "planId"})
            add(key, "string");
        add("baselineUsed", "boolean");
        add("truncated", "boolean");
        for (auto key : {"actions", "notes"})
            add(key, "array");
        add("counts", "object");
        add("automatic", "integer");
        add("filesInspected", "integer");
    } else if (name == "nova.pack.migrate") {
        for (auto key : {"from", "to"})
            add(key, "string");
        for (auto key : {"applied", "changed"})
            add(key, "boolean");
        add("journal", QJsonArray{"string", "null"});
        add("counts", "object");
        add("files", "array");
        add("changeSummary", "object");
    } else if (name == "nova.pack.fix") {
        for (auto key : {"dryRun", "applied", "changed"})
            add(key, "boolean");
        for (auto key : {"fixes", "skipped", "files"})
            add(key, "array");
        add("counts", "object");
        add("changeSummary", "object");
        add("journal", QJsonArray{"string", "null"});
    } else if (name == "nova.asset.open") {
        for (auto key : {"assetId", "path", "documentId", "revision"})
            add(key, "string");
        add("opened", "boolean");
        add("document", "object");
        add("changeSummary", "object");
    } else if (name == "nova.asset.close") {
        for (auto key : {"assetId", "path"})
            add(key, "string");
        add("closed", "boolean");
        add("changed", "boolean");
        add("openDocuments", "integer");
        add("changeSummary", "object");
    } else if (name == "nova.texture.read") {
        for (auto key : {"assetId", "path", "source", "encoding"})
            add(key, "string");
        add("revision", QJsonArray{"string", "null"});
        add("layer", QJsonArray{"string", "null"});
        add("frame", QJsonArray{"integer", "null"});
        add("colorCount", "integer");
        add("paletteSummary", "array");
        add("paletteSummaryTruncated", "boolean");
        add("pixels", "object");
    } else if (name == "nova.texture.analyze") {
        add("assets", "array");
        add("diagnostics", "array");
        add("counts", "object");
        add("comparedPairs", "integer");
    } else if (name == "nova.asset.relationships") {
        for (auto key : {"generation", "projectId", "path", "kind", "minecraftVersion", "versionSource"})
            add(key, "string");
        add("found", "boolean");
        add("providers", "array");
        add("relationships", "array");
        add("detail", "object");
        add("sources", "object");
        add("limitations", "array");
        add("truncated", "boolean");
    } else {
        for (auto key : {"assetId", "path", "type", "format", "category", "namespace"})
            add(key, "string");
        add("bytes", "integer");
        add("metadata", "object");
        add("warnings", "array");
    }
    return objectSchema(fields, required);
}
QJsonObject arrayField(const QJsonObject &item, int min, int max) {
    return {{"type", "array"}, {"items", item}, {"minItems", min}, {"maxItems", max}};
}
QJsonObject commandSchema(const QString &name, QJsonObject fields) {
    fields["command"] = QJsonObject{{"type", "string"}, {"enum", QJsonArray{name}}};
    return objectSchema(fields, QJsonArray::fromStringList(fields.keys()));
}
const QStringList &nativeTextureCommands() {
    // Registry operations an agent can name. The registry's own "fill" is left out: the fill
    // command is the flood fill.
    static const QStringList commands{"hue_saturation", "levels", "colorize", "quantize", "palette_map",
        "outline", "directional_shading", "resize_image", "seamless", "gen_stone", "gen_bricks",
        "gen_tiles", "gen_wood", "gen_ore", "gen_metal", "gen_gui_panel", "gen_item", "gen_noise",
        "brightness_contrast", "temperature_tint", "curves", "replace_color", "grayscale", "invert", "posterize",
        "alpha_threshold", "transparency_cleanup", "hsv_noise", "gradient", "box_blur", "gaussian_blur", "sharpen",
        "noise", "pixelate", "normal_map", "flip", "rotate", "offset", "align_content", "image_rotate",
        "image_flip", "resize_canvas", "crop", "trim"};
    return commands;
}
QJsonObject nativeTextureSchema(const QString &command, const QJsonObject &uuid) {
    const auto &info = *ops::find(command);
    const auto color = stringField(9, "^#[A-Fa-f0-9]{6}([A-Fa-f0-9]{2})?$");
    QJsonObject params;
    QJsonArray requiredParams;
    for (const auto &param : info.params) {
        const auto &key = param.key;
        if (info.generator && (key == "width" || key == "height"))
            continue;
        switch (param.type) {
        case ops::ParamType::Int:
            params[key] = integerField(int(param.minimum), info.changesSize ? 256 : int(param.maximum));
            if (info.changesSize)
                requiredParams.append(key);
            break;
        case ops::ParamType::Double:
            params[key] = QJsonObject{{"type", "number"}, {"minimum", param.minimum}, {"maximum", param.maximum}};
            break;
        case ops::ParamType::Bool:
            params[key] = QJsonObject{{"type", "boolean"}};
            break;
        case ops::ParamType::Color:
            params[key] = color;
            break;
        case ops::ParamType::Choice: {
            auto choices = param.choices;
            if (command == "directional_shading" && key == "palette_mode")
                choices.removeAll("Active palette");
            params[key] = QJsonObject{{"type", "string"}, {"enum", QJsonArray::fromStringList(choices)}};
            break;
        }
        case ops::ParamType::Palette:
            params[key] = arrayField(color, 1, 256);
            requiredParams.append(key);
            break;
        }
    }
    auto parameters = objectSchema(params, requiredParams);
    if (requiredParams.isEmpty())
        parameters.remove("required"); // about 60 commands; an empty list says nothing
    QJsonObject fields{{"command", QJsonObject{{"enum", QJsonArray{command}}}}, {"params", parameters}};
    if (!info.changesSize) {
        fields["layer"] = uuid;
        fields["region"] = objectSchema({{"x", integerField(0, 255)}, {"y", integerField(0, 255)},
            {"width", integerField(1, 256)}, {"height", integerField(1, 256)}}, {"x", "y", "width", "height"});
    }
    if (command == "directional_shading" || command == "normal_map")
        fields["mapLayer"] = uuid;
    auto schema = objectSchema(fields, requiredParams.isEmpty() ? QJsonArray{"command"} : QJsonArray{"command", "params"});
    schema["description"] = info.description;
    return schema;
}
QJsonObject editOutputSchema(bool capabilities) {
    QJsonObject fields;
    auto add = [&](const QString &name, const char *type) { fields[name] = QJsonObject{{"type", type}}; };
    add("revision", "string");
    for (const auto key : {"dirty", "undoAvailable", "redoAvailable"})
        add(key, "boolean");
    const auto common = QJsonArray::fromStringList(fields.keys());
    for (const auto key : {"width", "height", "elementCount", "frameCount", "playbackCount", "defaultTicks"})
        add(key, "integer");
    for (const auto key : {"activeFrame", "activeLayer"})
        add(key, "string");
    for (const auto key : {"layers", "frames"})
        add(key, "array");
    add("animated", "boolean");
    add("interpolate", "boolean");
    add("selection", "object");
    if (capabilities) {
        const auto document = objectSchema(fields, common);
        fields = {};
        for (const auto key : {"projectId", "generation", "permission"})
            add(key, "string");
        for (const auto key : {"schemaVersion", "maxOperations", "maxDimension", "maxPixelBytes"})
            add(key, "integer");
        add("assetTypes", "array");
        add("tools", "array");
        const auto required = QJsonArray::fromStringList(fields.keys());
        fields["document"] = document;
        return objectSchema(fields, required);
    }
    add("changeSummary", "object");
    add("transactionId", "string");
    add("appliedOperations", "integer");
    add("changed", "boolean");
    add("warnings", "array");
    add("preview", "object");
    auto required = common;
    for (const auto key : {"transactionId", "appliedOperations", "changed", "warnings"})
        required.append(key);
    return objectSchema(fields, required);
}
void addEditingTools(QJsonArray &list, const QJsonObject &token, const QJsonArray &compact) {
    const auto uuid = stringField(36, "^[a-f0-9]{8}-[a-f0-9]{4}-[a-f0-9]{4}-[a-f0-9]{4}-[a-f0-9]{12}$");
    const auto color = stringField(7, "^#[A-Fa-f0-9]{6}$");
    const auto name = stringField(128, "^.*\\S.*$");
    const auto coord = integerField(0, 255);
    const auto boolean = QJsonObject{{"type", "boolean"}};
    QJsonArray texture{
        commandSchema("fill_rect", {{"layer", uuid}, {"x", coord}, {"y", coord},
            {"width", integerField(1, 256)}, {"height", integerField(1, 256)},
            {"color", color}, {"opacity", integerField(1, 255)}}),
        commandSchema("stroke", {{"layer", uuid}, {"points", arrayField(arrayField(coord, 2, 2), 1, 16)},
                                 {"color", color}, {"size", integerField(1, 8)}, {"opacity", integerField(1, 255)}}),
        commandSchema("fill", {{"layer", uuid}, {"x", coord}, {"y", coord}, {"color", color},
                               {"tolerance", integerField(0, 255)}, {"contiguous", boolean},
                               {"opacity", integerField(1, 255)}})};
    // The selection clips every pixel command; it is part of the document and of its history.
    const auto selectMode = QJsonObject{{"type", "string"}, {"enum", QJsonArray{"replace", "add", "subtract", "intersect"}}};
    auto selectCommand = [&](const QString &command, QJsonObject fields, QJsonArray required) {
        if (!fields.isEmpty()) // a shape combines with the current selection (default replace)
            fields["mode"] = selectMode;
        fields["command"] = QJsonObject{{"type", "string"}, {"enum", QJsonArray{command}}};
        required.append("command");
        return objectSchema(fields, required);
    };
    const QJsonObject area{{"x", coord}, {"y", coord}, {"width", integerField(1, 256)}, {"height", integerField(1, 256)}};
    texture.append(selectCommand("select_rect", area, {"x", "y", "width", "height"}));
    texture.append(selectCommand("select_ellipse", area, {"x", "y", "width", "height"}));
    texture.append(selectCommand("select_polygon", {{"points", arrayField(arrayField(
        QJsonObject{{"type", "number"}, {"minimum", 0}, {"maximum", 256}}, 2, 2), 3, 64)}}, {"points"}));
    texture.append(selectCommand("select_color", {{"x", coord}, {"y", coord}, {"tolerance", integerField(0, 255)},
                                                  {"contiguous", boolean}}, {"x", "y"}));
    for (const auto command : {"select_all", "deselect", "invert_selection"})
        texture.append(selectCommand(command, {}, {}));
    for (const auto &command : nativeTextureCommands())
        texture.append(nativeTextureSchema(command, uuid));
    const QJsonArray layers{
        commandSchema("layer_add", {{"layer", uuid}, {"name", name}}),
        commandSchema("layer_duplicate", {{"layer", uuid}}),
        commandSchema("layer_rename", {{"layer", uuid}, {"name", name}}),
        commandSchema("layer_move", {{"layer", uuid}, {"value", integerField(0, 63)}}),
        commandSchema("layer_visibility", {{"layer", uuid}, {"value", integerField(0, 1)}}),
        commandSchema("layer_opacity", {{"layer", uuid}, {"value", integerField(0, 255)}}),
        commandSchema("layer_remove", {{"layer", uuid}}),
        // Drawing commands paint the active layer only; this makes another layer active.
        commandSchema("layer_select", {{"layer", uuid}})};
    const QJsonArray animation{
        commandSchema("frame_add", {{"frame", uuid}}),
        commandSchema("frame_duplicate", {{"frame", uuid}}),
        commandSchema("frame_remove", {{"frame", uuid}}),
        commandSchema("frame_move", {{"frame", uuid}, {"value", integerField(0, 1023)}}),
        commandSchema("animation_timing", {{"ticks", integerField(1, 32767)}, {"interpolate", boolean}}),
        commandSchema("animation_duration", {{"entry", integerField(0, 16383)}, {"ticks", integerField(0, 32767)}})};
    const auto element = integerField(0, 4095);
    const auto face = QJsonObject{{"type", "string"},
        {"enum", QJsonArray{"up", "down", "north", "south", "east", "west"}}};
    const auto ref = stringField(256, "^[#a-z0-9_.:/-]+$");
    auto number = [](int minimum, int maximum) {
        return QJsonObject{{"type", "number"}, {"minimum", minimum}, {"maximum", maximum}};
    };
    const auto rotation = QJsonObject{{"oneOf", QJsonArray{
        objectSchema({{"enabled", QJsonObject{{"enum", QJsonArray{false}}}}}, {"enabled"}),
        objectSchema({{"enabled", QJsonObject{{"enum", QJsonArray{true}}}},
                      {"origin", arrayField(number(-10000, 10000), 3, 3)},
                      {"angles", arrayField(number(-36000, 36000), 3, 3)}, {"rescale", boolean}},
                     {"enabled", "origin", "angles", "rescale"})}}};
    const auto bounds = arrayField(number(-16, 32), 3, 3);
    const QJsonArray model{
        commandSchema("model_add", {{"texture", ref}}),
        commandSchema("model_remove", {{"element", element}}),
        commandSchema("model_transform", {{"element", element}, {"from", bounds}, {"to", bounds},
                                          {"rotation", rotation}}),
        commandSchema("model_face", {{"element", element}, {"face", face}, {"texture", ref},
            {"tint", integerField(-1, 255)}, {"cullface", QJsonObject{{"type", "string"},
                {"enum", QJsonArray{"", "up", "down", "north", "south", "east", "west"}}}}}),
        commandSchema("model_label", {{"element", element}, {"name", name}}),
        commandSchema("model_texture", {{"alias", stringField(128, "^[a-z0-9_.-]+$")}, {"texture", ref}})};
    const auto uvCoord = QJsonObject{{"type", "number"}, {"minimum", -4096}, {"maximum", 4096}};
    const QJsonArray uv{
        commandSchema("uv_set", {{"element", element}, {"face", face},
                                 {"uv", arrayField(uvCoord, 4, 4)},
                                 {"rotation", QJsonObject{{"type", "integer"}, {"enum", QJsonArray{0, 90, 180, 270}}}}}),
        commandSchema("uv_mirror_u", {{"element", element}, {"face", face}}),
        commandSchema("uv_mirror_v", {{"element", element}, {"face", face}}),
        commandSchema("uv_rotate", {{"element", element}, {"face", face}})};
    auto add = [&](const QString &tool, const QString &description, const QJsonObject &properties,
                   const QJsonArray &required, bool readOnly = false) {
        list.append(QJsonObject{{"name", tool}, {"description", description},
            {"inputSchema", objectSchema(properties, required)},
            {"outputSchema", editOutputSchema(readOnly)},
            {"annotations", QJsonObject{{"readOnlyHint", readOnly}, {"openWorldHint", false}}}});
    };
    add("nova.edit.capabilities", "Describe permissions and optionally obtain an open document revision.",
        {{"generation", token}, {"assetId", token}}, {"generation"}, true);
    const QJsonObject target{{"generation", token}, {"projectId", token}, {"assetId", token},
                             {"expectedRevision", token}};
    const auto required = QJsonArray::fromStringList(target.keys());
    auto single = [&](const QString &tool, const QJsonArray &variants) {
        auto fields = target;
        fields["returnPreview"] = boolean;
        fields["operation"] = QJsonObject{{"oneOf", variants}};
        auto keys = required;
        keys.append("operation");
        add(tool, "Apply one native in-memory edit (schema v1).", fields, keys);
    };
    single("nova.texture.edit", texture);
    single("nova.layer.edit", layers);
    single("nova.animation.edit", animation);
    single("nova.model.edit", model);
    single("nova.uv.edit", uv);
    QJsonArray commands;
    for (const auto &group : {texture, layers, animation, model, uv})
        for (const auto &command : group)
            commands.append(command);
    for (const QJsonValue &tool : compact) {
        const auto input = tool["inputSchema"].toObject();
        auto fields = input["properties"].toObject();
        auto keys = input["required"].toArray();
        for (const auto key : {"generation", "projectId", "assetId", "expectedRevision", "returnPreview"})
            fields.remove(key);
        for (qsizetype i = keys.size(); i > 0; --i)
            if (!fields.contains(keys.at(i - 1).toString()))
                keys.removeAt(i - 1);
        const auto name = compactTextureCommand(tool["name"].toString());
        fields["command"] = QJsonObject{{"type", "string"}, {"enum", QJsonArray{name}}};
        keys.append("command");
        commands.append(objectSchema(fields, keys));
    }
    auto batch = target;
    batch["operations"] = arrayField(QJsonObject{{"oneOf", commands}}, 1, 8);
    auto stage = batch;
    stage.remove("generation");
    stage.remove("projectId");
    const QJsonObject workflow{{"generation", token}, {"projectId", token},
        {"stages", arrayField(objectSchema(stage, QJsonArray::fromStringList(stage.keys())), 2, 4)}};
    for (const auto &tool : {"nova.workflow.plan", "nova.workflow.execute"}) {
        const bool plan = QString(tool).endsWith(".plan");
        list.append(QJsonObject{{"name", tool},
            {"description", plan ? "Preflight ordered batches on distinct open documents." :
                "Apply ordered batches on distinct open documents. Earlier commits survive later failures."},
            {"inputSchema", objectSchema(workflow, {"generation", "projectId", "stages"})},
            {"annotations", QJsonObject{{"readOnlyHint", plan}, {"openWorldHint", false}}}});
    }
    const QStringList adjustments{"palette_remap", "gradient_map", "harmonize_palette", "hue_saturation", "levels", "colorize",
                                  "palette_map", "quantize", "brightness_contrast", "temperature_tint", "curves",
                                  "replace_color", "grayscale", "invert", "posterize", "alpha_threshold",
                                  "transparency_cleanup"};
    QJsonArray bulkCommands;
    for (const QJsonValue &variant : commands) {
        auto fields = variant["properties"].toObject();
        if (!adjustments.contains(fields["command"].toObject()["enum"].toArray().at(0).toString()))
            continue;
        fields.remove("layer"); // Each asset uses its own active layer.
        bulkCommands.append(objectSchema(fields, variant["required"].toArray()));
    }
    const auto bulkTarget = objectSchema({{"assetId", token},
        {"expectedRevision", described(stringField(64, "^(?:[a-f0-9]{64}|current)$"),
            "Use a live revision, or 'current' to open if needed and edit the revision current at preparation.")}},
        {"assetId", "expectedRevision"});
    list.append(QJsonObject{{"name", "nova.texture.adjust_bulk"},
        {"description", "Apply shared colour adjustments to up to 64 pack textures, in order. Each asset has "
                        "its own atomic undo step and result. Targets use their active layer and frame. "
                        "returnPreview=true adds a labelled contact sheet of the first 16 successful targets."},
        {"inputSchema", objectSchema({{"generation", token}, {"projectId", token},
            {"returnPreview", boolean},
            {"targets", arrayField(bulkTarget, 1, 64)},
            {"operations", arrayField(QJsonObject{{"oneOf", bulkCommands}}, 1, 8)}},
            {"generation", "projectId", "targets", "operations"})},
        {"annotations", QJsonObject{{"readOnlyHint", false}, {"openWorldHint", false}}}});
    const auto choice = [](QJsonArray values) {
        return QJsonObject{{"type", "string"}, {"enum", values}};
    };
    const QJsonObject raster{{"width", integerField(1, 256)}, {"height", integerField(1, 256)},
        {"pixelFormat", choice({"rgba8888"})}, {"layerName", name},
        {"fill", stringField(11, "^(transparent|#[a-fA-F0-9]{6})$")}};
    auto animationProperties = raster;
    animationProperties["frames"] = integerField(1, 15);
    animationProperties["ticks"] = integerField(1, 32767);
    animationProperties["interpolate"] = boolean;
    const auto resource = stringField(200, "^([a-z0-9_.-]+:)?[a-z0-9_./-]+$");
    const auto modelCreation = objectSchema({{"command", choice({"model"})},
        {"parent", resource}, {"cubeTexture", resource}}, {"command"});
    const QJsonObject creation{{"projectId", token}, {"generation", token}, {"indexRevision", token},
        {"namespace", stringField(64, "^[a-z0-9_.-]+$")},
        {"path", stringField(200, "^[a-z0-9_./-]+$")}, {"conflictPolicy", choice({"reject"})},
        {"source", described(textureAssetField(), "Copy this pack texture or cached vanilla:<path>, including animation.")},
        {"parameters", QJsonObject{{"oneOf", QJsonArray{
            commandSchema("texture", raster), commandSchema("animation", animationProperties), modelCreation}}}}};
    const QJsonObject pixelArt{
        {"projectId", token}, {"generation", token}, {"indexRevision", token},
        {"namespace", creation["namespace"]}, {"path", creation["path"]},
        {"palette", arrayField(stringField(9, "^#[a-fA-F0-9]{6}([a-fA-F0-9]{2})?$"), 1, 62)},
        {"rows", arrayField(stringField(256, "^[0-9A-Za-z.]+$"), 1, 256)},
        {"pngBase64", stringField(61440)}, {"save", boolean}, {"returnPreview", boolean}};
    list.append(QJsonObject{{"name", "nova.texture.create_png"},
        {"description", "Create a complete new texture in one call. Use namespace and path (e.g. item/ruby, "
                        "no extension) in an existing textures folder. Supply equal-width rows and a palette "
                        "(#RRGGBB or #RRGGBBAA, indices 0-9 a-z A-Z, . transparent), OR a static pngBase64 "
                        "without a data URL. Up to 256x256, 64 KiB request. Opens an unsaved draft unless "
                        "save=true. Never overwrites. returnPreview=true adds an enlarged image. Optional "
                        "indexRevision rejects a changed index."},
        {"inputSchema", objectSchema(pixelArt, {"generation", "projectId", "namespace", "path"})},
        {"annotations", QJsonObject{{"readOnlyHint", false}, {"openWorldHint", false}}}});
    auto creationKeys = creation.keys();
    creationKeys.removeAll("source");
    creationKeys.removeAll("parameters");
    for (const auto &tool : {"nova.asset.create_preview", "nova.asset.create"})
        list.append(QJsonObject{{"name", tool},
            {"description", "Preflight or create a managed unsaved asset. Supply parameters for a new document, "
                            "or source to copy a texture and its animation."},
            {"inputSchema", objectSchema(creation, QJsonArray::fromStringList(creationKeys))},
            {"annotations", QJsonObject{{"readOnlyHint", QString(tool).endsWith("_preview")},
                                        {"openWorldHint", false}}}});
    auto image = target;
    image["frameId"] = uuid;
    image["view"] = choice({"model", "uv"});
    image["faceIndex"] = integerField(0, 1535);
    image["maxEdge"] = described(integerField(16, 512), "Longest edge in pixels for a texture or each comparison panel. "
                                "Defaults to 256 for one texture, 128 per contact-sheet tile (maximum 192).");
    image["pixelGrid"] = described(boolean, "Draw boundaries between source texels when the image is enlarged.");
    image["compare"] = described(boolean, "Show before and after the last edit of the requested revision.");
    image["assetIds"] = described(arrayField(textureAssetField(), 1, 16), "Texture IDs or vanilla:<path> for a "
                                 "labelled contact sheet. Supply this or assetId with expectedRevision.");
    list.append(QJsonObject{{"name", "nova.asset.preview_image"},
        {"description", "Return a readable PNG of a live texture, animation frame, model viewport or UV. Supports "
                        "before/after comparison and labelled texture contact sheets."},
        {"inputSchema", objectSchema(image, {"generation", "projectId"})},
        {"annotations", QJsonObject{{"readOnlyHint", true}, {"openWorldHint", false}}}});
    auto batchKeys = required;
    batchKeys.append("operations");
    auto editBatch = batch;
    editBatch["returnPreview"] = boolean;
    add("nova.edit.batch", "Apply up to eight compatible operations as one history step (schema v1).",
        editBatch, batchKeys);
    list.append(QJsonObject{{"name", "nova.edit.preview"},
        {"description", "Preflight a native batch against an isolated draft."},
        {"inputSchema", objectSchema(batch, batchKeys)},
        {"outputSchema", outputSchema("nova.edit.preview")},
        {"annotations", QJsonObject{{"readOnlyHint", true}, {"openWorldHint", false}}}});
    auto history = target;
    history["returnPreview"] = boolean;
    history["steps"] = described(integerField(1, 32), "History entries to move (default 1). Stops early at an entry "
                                 "this connection did not make; stepsApplied reports how many moved.");
    for (const auto &name : {"undo", "redo"}) {
        add(QString("nova.edit.") + name, "Move only through this connection's contiguous edits.",
            history, required);
        auto tool = list.last().toObject();
        auto output = tool["outputSchema"].toObject();
        auto results = output["properties"].toObject();
        results["stepsApplied"] = QJsonObject{{"type", "integer"}};
        output["properties"] = results;
        tool["outputSchema"] = output;
        list.replace(list.size() - 1, tool);
    }
}
// MCP Phase 2: compact texture edits. Each call is one native in-memory edit of an open texture
// (one history step), committed like nova.texture.edit; the runtime checks that need the canvas
// (region bounds, row widths, palette indices, stop order) report the same JSON pointers.
void addCompactTextureTools(QJsonArray &list, const QJsonObject &token) {
    const auto uuid = described(stringField(36, "^[a-f0-9]{8}-[a-f0-9]{4}-[a-f0-9]{4}-[a-f0-9]{4}-[a-f0-9]{12}$"),
                                "A layer id from the document state; defaults to the active layer.");
    const auto color = described(stringField(9, "^#[A-Fa-f0-9]{6}([A-Fa-f0-9]{2})?$"),
                                 "A colour #RRGGBB (opaque) or #RRGGBBAA (straight alpha, CSS order).");
    const auto choice = [](const QJsonArray &values, const QString &description) {
        return QJsonObject{{"type", "string"}, {"enum", values}, {"description", description}};
    };
    const QJsonObject rect{{"x", integerField(0, 255)}, {"y", integerField(0, 255)},
                           {"width", integerField(1, 256)}, {"height", integerField(1, 256)}};
    const auto region = described(objectSchema(rect, {"x", "y", "width", "height"}),
                                  "A rectangle inside the canvas; x + width and y + height may not exceed its size.");
    auto output = editOutputSchema(false);
    auto fields = output["properties"].toObject();
    auto required = output["required"].toArray();
    for (const auto key : {"documentId", "path", "assetId", "layer"}) {
        fields[key] = QJsonObject{{"type", "string"}};
        required.append(key);
    }
    fields["region"] = objectSchema({{"x", QJsonObject{{"type", "integer"}}}, {"y", QJsonObject{{"type", "integer"}}},
                                     {"width", QJsonObject{{"type", "integer"}}}, {"height", QJsonObject{{"type", "integer"}}}},
                                    {"x", "y", "width", "height"});
    fields["changedBounds"] = QJsonObject{{"oneOf", QJsonArray{fields["region"], QJsonObject{{"type", "null"}}}}};
    fields["pixelsChanged"] = QJsonObject{{"type", "integer"}};
    for (const auto key : {"region", "changedBounds", "pixelsChanged"})
        required.append(key);
    output = objectSchema(fields, required);
    auto add = [&](const QString &tool, const QString &description, QJsonObject properties, QJsonArray keys) {
        for (const auto key : {"generation", "projectId", "assetId", "expectedRevision"}) {
            properties[key] = token;
            keys.append(key);
        }
        properties["layer"] = uuid;
        properties["returnPreview"] = described(QJsonObject{{"type", "boolean"}},
                                                  "Append an upscaled PNG of the result.");
        list.append(QJsonObject{{"name", tool}, {"description", description},
            {"inputSchema", objectSchema(properties, keys)}, {"outputSchema", output},
            {"annotations", QJsonObject{{"readOnlyHint", false}, {"openWorldHint", false}}}});
    };
    add("nova.texture.put_pixels",
        "Write one rectangle on the active layer. Supply a static pngBase64 matching width and height OR "
        "palette and rows (indices 0-9a-zA-Z, '.' keeps a pixel). PNG transparency clears pixels in replace "
        "mode. Use over to composite. One unsaved edit.",
        {{"x", rect["x"]}, {"y", rect["y"]}, {"width", rect["width"]}, {"height", rect["height"]},
         {"pngBase64", stringField(61440)},
         {"palette", described(arrayField(color, 1, 62), "Up to 62 colours #RRGGBB or #RRGGBBAA.")},
         {"rows", described(arrayField(stringField(256, "^[0-9A-Za-z.]+$"), 1, 256),
                            "One string per pixel row, top to bottom; height rows of width characters.")},
         {"mode", choice({"replace", "over"}, "replace (default): write RGBA. over: composite onto existing pixels.")}},
        {"x", "y", "width", "height"});
    add("nova.texture.palette_remap",
        "Replace colours in one edit; unmatched pixels are unchanged and each pixel is matched against its original "
        "colour (the first matching mapping wins). #RRGGBB keeps each pixel's alpha. Edits the open document in "
        "memory; it is not saved.",
        {{"mappings", described(arrayField(objectSchema({{"from", color}, {"to", color}}, {"from", "to"}), 1, 64),
                                "from #RRGGBB matches visible pixels of that RGB at any alpha; from #RRGGBBAA also "
                                "matches alpha (fully transparent pixels compare as #00000000). to #RRGGBB keeps the "
                                "pixel's alpha; to #RRGGBBAA sets it.")},
         {"tolerance", described(integerField(0, 255), "Largest allowed per-channel difference, 0 (default) for exact.")},
         {"region", region}},
        {"mappings"});
    add("nova.texture.gradient_map",
        "Recolour pixels by luma through a gradient in one edit. Luma is (2126 R + 7152 G + 722 B) / 10000 on encoded "
        "8-bit sRGB, 0-255. Fully transparent pixels are unchanged. Edits the open document in memory; it is not "
        "saved.",
        {{"stops", described(arrayField(objectSchema({{"position", integerField(0, 255)}, {"color", color}},
                                                     {"position", "color"}), 2, 16),
                             "2-16 stops with strictly increasing luma positions; luma outside them takes the end colour.")},
         {"interpolation", choice({"linear", "step"}, "linear (default): rounded integer interpolation of encoded "
                                                      "channels between stops; step: the colour of the last stop at or "
                                                      "below the luma.")},
         {"alpha", choice({"preserve", "multiply"}, "preserve (default): keep each pixel's alpha, stops are #RRGGBB; "
                                                    "multiply: pixel alpha * stop alpha / 255.")},
         {"source", choice({"luma709"}, "The source value; only luma709 is supported.")}, {"region", region}},
        {"stops"});
    add("nova.texture.harmonize_palette",
        "Pull the colours of a texture toward a master palette in one edit, keeping alpha, transparent pixels and (by default "
        "80%) each pixel's own lightness, so shading survives. Each pixel depends only on its own colour, so every frame of an "
        "animated strip is treated alike. Take the palette from a hero texture (nova.texture.read paletteSummary) or from the "
        "user's style notes. Edits the open document in memory; it is not saved.",
        {{"palette", described(arrayField(color, 1, 64), "1-64 master colours #RRGGBB; alpha is ignored.")},
         {"strength", described(integerField(0, 100), "How far each colour moves to its nearest palette colour, 100 (default) fully.")},
         {"preserve_luminance", described(integerField(0, 100), "How much of each pixel's own lightness is kept, 80 (default); "
                                          "100 changes only hue and chroma.")},
         {"region", region}},
        {"palette"});
    add("nova.texture.erase",
        "Make a region of the active layer transparent in one edit, clipped by the selection, like Nova's eraser: "
        "alpha * (255 - coverage) / 255; pixels reaching zero alpha are stored as #00000000. Never deletes files or "
        "layers. Edits the open document in memory; it is not saved.",
        {{"region", region},
         {"strength", described(integerField(1, 255), "Eraser coverage, 255 (default) for fully transparent.")}},
        {"region"});
}
QJsonObject mapSchemaChildren(QJsonObject schema, const std::function<QJsonObject(const QJsonObject &)> &visit) {
    if (schema.contains("properties")) {
        auto fields = schema["properties"].toObject();
        for (auto it = fields.begin(); it != fields.end(); ++it)
            it.value() = visit(it.value().toObject());
        schema["properties"] = fields;
    }
    if (schema.contains("items"))
        schema["items"] = visit(schema["items"].toObject());
    if (schema.contains("oneOf")) {
        QJsonArray choices;
        for (const QJsonValue &value : schema["oneOf"].toArray())
            choices.append(visit(value.toObject()));
        schema["oneOf"] = choices;
    }
    return schema;
}
QJsonObject shareSchemaNodes(const QJsonObject &schema) {
    const auto encoded = [](const QJsonObject &node) { return QJsonDocument(node).toJson(QJsonDocument::Compact); };
    QMap<QByteArray, int> counts;
    const std::function<QJsonObject(const QJsonObject &)> count = [&](const QJsonObject &node) {
        ++counts[encoded(node)];
        return mapSchemaChildren(node, count);
    };
    mapSchemaChildren(schema, count);
    QMap<QByteArray, QString> references;
    for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
        const auto name = 's' + QString::number(references.size(), 36);
        const qsizetype referenceBytes = 18 + name.size(); // {"$ref":"#/$defs/<name>"}
        const auto saved = (it.value() - 1) * it.key().size() - it.value() * referenceBytes;
        if (saved > name.size() + 4)
            references.insert(it.key(), name);
    }
    QJsonObject shared;
    const std::function<QJsonObject(const QJsonObject &)> replace = [&](const QJsonObject &node) {
        const auto name = references.value(encoded(node));
        if (name.isEmpty())
            return mapSchemaChildren(node, replace);
        shared[name] = node;
        return QJsonObject{{"$ref", "#/$defs/" + name}};
    };
    auto compact = mapSchemaChildren(schema, replace);
    if (!shared.isEmpty())
        compact["$defs"] = shared;
    return encoded(compact).size() < encoded(schema).size() ? compact : schema;
}
QHash<QString, QJsonObject> &briefSchemas() {
    static QHash<QString, QJsonObject> schemas;
    return schemas;
}
// A command-only operation form. The listing names the accepted commands and points at
// nova.edit.batch, whose listing carries every command's fields; fields are not re-checked here.
QJsonObject briefOperationSchema(const QJsonArray &variants, const QString &description) {
    QJsonArray names;
    for (const QJsonValue &variant : variants)
        names.append(variant.toObject()["properties"].toObject()["command"].toObject()["enum"].toArray().at(0));
    return QJsonObject{{"type", "object"}, {"required", QJsonArray{"command"}},
        {"properties", QJsonObject{{"command", QJsonObject{{"type", "string"}, {"enum", names}}}}},
        {"description", description}};
}
// Drops $defs entries that no $ref names any more (a listing replaced the branch that used them).
void pruneSchemaDefs(QJsonObject &schema) {
    const auto defs = schema["$defs"].toObject();
    if (defs.isEmpty())
        return;
    QSet<QString> referenced;
    const std::function<void(const QJsonObject &)> visit = [&](const QJsonObject &node) {
        const auto ref = node["$ref"].toString();
        if (ref.startsWith("#/$defs/"))
            referenced.insert(ref.mid(8));
        for (auto it = node.begin(); it != node.end(); ++it) {
            if (it.key() == "$ref")
                continue;
            const auto value = it.value();
            if (value.isObject())
                visit(value.toObject());
            else if (value.isArray())
                for (const auto &item : value.toArray())
                    if (item.isObject())
                        visit(item.toObject());
        }
    };
    visit(schema);
    QJsonObject kept;
    for (auto it = defs.begin(); it != defs.end(); ++it)
        if (referenced.contains(it.key()))
            kept.insert(it.key(), it.value());
    if (kept.isEmpty())
        schema.remove("$defs");
    else
        schema["$defs"] = kept;
}
// Human-readable names for clients that show tools (annotations.title).
QString toolTitle(const QString &name) {
    static const QHash<QString, QString> titles{
        {"nova.project.info", "Project information"}, {"nova.assets.list", "List pack assets"},
        {"nova.asset.inspect", "Inspect asset"}, {"nova.texture.inspect", "Inspect texture"},
        {"nova.animation.inspect", "Inspect animation"}, {"nova.model.inspect", "Inspect model"},
        {"nova.pack.validate", "Validate pack"}, {"nova.assets.context", "Asset relationship graph"},
        {"nova.assets.inspect_batch", "Inspect several assets"}, {"nova.workflow.prepare", "Prepare workflow"},
        {"nova.workflow.validate_changes", "Validate edited assets"}, {"nova.edit.capabilities", "Edit capabilities"},
        {"nova.texture.edit", "Edit texture"}, {"nova.layer.edit", "Edit layers"},
        {"nova.animation.edit", "Edit animation"}, {"nova.model.edit", "Edit model"}, {"nova.uv.edit", "Edit UVs"},
        {"nova.workflow.plan", "Plan multi-document edit"}, {"nova.workflow.execute", "Run multi-document edit"},
        {"nova.texture.adjust_bulk", "Adjust many textures"}, {"nova.asset.create_preview", "Preview asset creation"},
        {"nova.asset.create", "Create asset"}, {"nova.asset.preview_image", "Preview image"},
        {"nova.edit.batch", "Edit batch"}, {"nova.edit.preview", "Preview edit batch"}, {"nova.edit.undo", "Undo"},
        {"nova.edit.redo", "Redo"}, {"nova.guide.list", "List guides"}, {"nova.guide.get", "Read guide"},
        {"nova.drafts.list", "List open documents"}, {"nova.drafts.adopt", "Adopt open document"},
        {"nova.drafts.save", "Save document"}, {"nova.drafts.save_all", "Save all documents"},
        {"nova.texture.create_png", "Create PNG texture"},
        {"nova.texture.put_pixels", "Put pixels"}, {"nova.texture.palette_remap", "Remap colours"},
        {"nova.texture.gradient_map", "Gradient map"}, {"nova.texture.harmonize_palette", "Harmonize palette"}, {"nova.texture.erase", "Erase region"},
        {"nova.vanilla.list", "List vanilla textures"}, {"nova.vanilla.texture", "Vanilla texture image"},
        {"nova.asset.relationships", "Explain asset use"}, {"nova.texture.read", "Read texture pixels"},
        {"nova.asset.open", "Open asset"}, {"nova.asset.close", "Close document"},
        {"nova.pack.bootstrap", "Initialize pack"}, {"nova.texture.analyze", "Analyze textures"},
        {"nova.pack.fix", "Fix pack problems"}, {"nova.pack.migrate_plan", "Plan pack version migration"},
        {"nova.pack.migrate", "Migrate pack version"}};
    return titles.value(name, name);
}
const QJsonArray &tools() {
    static const auto definitions = [] {
        QJsonArray list;
        auto add = [&](const QString &name, const QString &description, QJsonObject fields,
                       QJsonArray required) {
            list.append(QJsonObject{{"name", name}, {"description", description},
                {"inputSchema", objectSchema(fields, required)},
                {"outputSchema", outputSchema(name)},
                {"annotations", QJsonObject{{"readOnlyHint", true}, {"openWorldHint", false}}}});
        };
        const auto generation = stringField(64, "^[a-f0-9]{64}$");
        const auto asset = stringField(64, "^[a-f0-9]{64}$");
        add("nova.project.info", "Describe the authorized pack. Optional textures resolves up to 64 exact names "
            "in order, including assetId and open document revision, layer and selection. When all are ready, "
            "pass targets directly to nova.texture.adjust_bulk. No files are opened in the editor.",
            {{"textures", described(arrayField(stringField(284, "^[a-z0-9_:./-]+$"), 1, 64),
                "Unique Minecraft texture IDs (nova:item/gem) or pack paths (assets/nova/textures/item/gem.png).")}}, {});
        add("nova.assets.list", "Page through indexed resource pack assets.",
            {{"generation", generation},
             {"category", QJsonObject{{"type", "string"}, {"enum", QJsonArray::fromStringList(categories())}}},
             {"namespace", stringField(64, "^[a-z0-9_.-]+$")}, {"search", stringField(128)},
             {"offset", integerField(0, 60000)}, {"limit", integerField(1, 100)}}, {"generation"});
        for (const QString name : {"asset", "texture", "animation", "model"})
            add("nova." + name + ".inspect", "Inspect authorized " + name + " metadata.",
                {{"generation", generation}, {"assetId", asset}}, {"generation", "assetId"});
        add("nova.pack.validate", "Run read-only validation of saved files and open unsaved drafts. References resolve "
            "through the project, the resource stack the user configured, and Nova's verified vanilla baseline "
            "(textures, plus vanilla models when the baseline holds them); each finding has a rule, source, evidence and next step. Never downloads.",
            {{"generation", generation}, {"assetId", asset}, {"limit", integerField(1, 200)}},
            {"generation"});
        QJsonObject targets{{"generation", generation}, {"projectId", generation},
                            {"assetIds", arrayField(asset, 1, 8)}};
        const auto targetKeys = QJsonArray::fromStringList(targets.keys());
        auto choice = [](const QJsonArray &values) {
            return QJsonObject{{"type", "string"}, {"enum", values}};
        };
        auto context = targets;
        context["depth"] = integerField(0, 3);
        context["relationships"] = arrayField(choice({"parent", "texture", "animation", "model", "alias"}), 1, 5);
        add("nova.assets.context", "Traverse direct and reverse resource-pack relationships.", context, targetKeys);
        auto batch = targets;
        batch["types"] = arrayField(choice({"texture", "animation", "model", "resource"}), 1, 4);
        batch["detail"] = choice({"summary", "metadata"});
        add("nova.assets.inspect_batch", "Inspect up to eight authorized assets with per-asset results.", batch, targetKeys);
        add("nova.workflow.prepare", "Read document availability, revisions and native edit constraints.", targets, targetKeys);
        targets["scope"] = choice({"assets", "animation_sidecars"});
        targets["limit"] = integerField(1, 200);
        targets["expectedRevisions"] = arrayField(
            objectSchema({{"assetId", asset}, {"revision", generation}}, {"assetId", "revision"}), 1, 8);
        add("nova.workflow.validate_changes", "Validate selected assets and reject results for stale revisions.", targets, targetKeys);
        QJsonArray compact;
        addCompactTextureTools(compact, generation);
        addEditingTools(list, generation, compact);
        auto define = [&](const QString &name, const QString &description, QJsonObject fields,
                          QJsonArray required, bool readOnly) {
            list.append(QJsonObject{{"name", name}, {"description", description},
                {"inputSchema", objectSchema(fields, required)}, {"outputSchema", outputSchema(name)},
                {"annotations", QJsonObject{{"readOnlyHint", readOnly}, {"openWorldHint", false}}}});
        };
        define("nova.guide.list", "List Nova's resource-pack guide topics and the Minecraft versions they cover.",
               {}, {}, true);
        define("nova.guide.get", "Read a versioned Nova guide; the same text as resource nova://rules/{version}/{topic}.",
               {{"topic", described(stringField(32, "^[a-z][a-z0-9_-]*$"), "A guide topic from nova.guide.list, such as items.")},
                {"version", described(stringField(16, "^[0-9]{1,3}(\\.[0-9]{1,3}){1,2}$"),
                                      "A Minecraft Java version such as 1.21.11.")}},
               {"topic", "version"}, true);
        const auto project = described(generation, "The projectId from nova.project.info.");
        const auto current = described(generation, "The generation from nova.project.info.");
        const auto documentId = described(stringField(32, "^[a-f0-9]{32}$"), "A documentId from nova.drafts.list.");
        define("nova.drafts.list", "List this project's open documents with their saved state and revisions.",
               {{"generation", current}, {"projectId", project}}, {"generation", "projectId"}, true);
        define("nova.drafts.adopt", "Reconnect to a document that is still open in Nova; returns this connection's handles.",
               {{"generation", current}, {"projectId", project}, {"documentId", documentId},
                {"path", described(stringField(256, "^assets/[a-z0-9_.-]+/[a-z0-9_./-]+$"),
                                   "The document's resource-pack path from nova.drafts.list, such as "
                                   "assets/minecraft/textures/block/stone.png.")},
                {"draftRevision", described(stringField(32, "^[a-f0-9]{32}$"), "The draftRevision from nova.drafts.list.")}},
               {"generation", "projectId", "documentId", "path", "draftRevision"}, true);
        define("nova.drafts.save", "Save one open document to its own resource path in the pack.",
               {{"generation", current}, {"projectId", project}, {"documentId", documentId},
                {"expectedRevision", described(generation, "The document's current revision for this connection.")}},
               {"generation", "projectId", "documentId", "expectedRevision"}, false);
        define("nova.drafts.save_all", "Save every unsaved open document of this project; reports each result.",
               {{"generation", current}, {"projectId", project}}, {"generation", "projectId"}, false);
        for (const auto &tool : std::as_const(compact))
            list.append(tool);
        // MCP Phase 3: read-only vanilla texture cache access and asset relationships.
        const auto version = described(stringField(16, "^[0-9]{1,3}(\\.[0-9]{1,3}){1,2}$"),
                                       "A Minecraft Java version such as 1.21.11.");
        const auto identity = described(stringField(64, "^[a-f0-9]{64}$"),
                                        "A cache entry identity from nova.vanilla.list; defaults to the project's baseline "
                                        "entry for that version, else the newest verified one.");
        define("nova.vanilla.list",
               "List textures in Nova's verified local vanilla texture cache for one Minecraft version: path, size, "
               "SHA-256 and dimensions. Textures only (no models). Never downloads; reports vanilla_not_cached instead.",
               {{"generation", current}, {"projectId", project}, {"version", version}, {"identity", identity},
                {"prefix", described(stringField(128, "^[a-z0-9_./-]*$"),
                                     "Only paths under assets/minecraft/textures/<prefix>, such as block/ or item/.")},
                {"search", described(stringField(64, "^[a-z0-9_./-]+$"), "Only paths containing this text.")},
                {"animated", described(QJsonObject{{"type", "boolean"}}, "Only textures with .png.mcmeta animation metadata.")},
                {"offset", integerField(0, 100000)}, {"limit", integerField(1, 200)}},
               {"generation", "projectId", "version"}, true);
        define("nova.vanilla.texture",
               "Return one texture from Nova's verified local vanilla texture cache as a PNG image block, with its "
               "SHA-256 (checked on read), dimensions, animation metadata and provenance. Never downloads.",
               {{"generation", current}, {"projectId", project}, {"version", version}, {"identity", identity},
                {"path", described(stringField(256, "^assets/minecraft/textures/[a-z0-9_./-]+\\.png$"),
                                   "A cached texture path from nova.vanilla.list, such as "
                                   "assets/minecraft/textures/block/stone.png.")},
                {"include", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"image", "metadata"}},
                    {"description", "image (default): include the PNG (at most 262144 bytes); metadata: omit it."}}},
                {"maxEdge", described(integerField(16, 512), "Return a copy fitted to this longest edge (nearest "
                                      "neighbour, so 16 px textures stay sharp) instead of the cached file.")},
                {"pixelGrid", described(QJsonObject{{"type", "boolean"}}, "Draw texel boundaries on an enlarged copy "
                                        "(maxEdge defaults to 256).")}},
               {"generation", "projectId", "version", "path"}, true);
        define("nova.asset.relationships",
               "Explain how one resource-pack asset is selected and used: item definitions and blockstates, model parent "
               "chains, texture variables, faces and UVs, display contexts, animation metadata and companion assets, each "
               "with its source (project, open draft, resource stack) and evidence. Unresolvable links are reported, "
               "never guessed.",
               {{"generation", current}, {"projectId", project},
                {"path", described(stringField(256, "^assets/[a-z0-9_.-]+/[a-z0-9_./-]+$"),
                                   "A resource-pack path such as assets/minecraft/textures/item/diamond_sword.png.")},
                {"version", described(version, "The Minecraft version; must be the project's target version (the default).")}},
               {"generation", "projectId", "path"}, true);
        const auto readRegion = objectSchema({{"x", integerField(0, 4095)}, {"y", integerField(0, 4095)},
            {"width", integerField(1, 256)}, {"height", integerField(1, 256)}}, {"x", "y", "width", "height"});
        add("nova.texture.read",
            "Read exact pixels from an open texture draft, a pack PNG, or the verified local vanilla cache. "
            "Copy indexed pixels (x, y, width, height, palette and rows) into put_pixels; over 62 colours "
            "returns rows of concatenated 8-digit RRGGBBAA hex pixels. encoding=png gives put_pixels-ready "
            "pngBase64 up to 45 KiB decoded. Palette summary is sorted by luma.",
            {{"generation", generation}, {"projectId", generation},
             {"encoding", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"auto", "png"}}}},
             {"assetId", described(textureAssetField(),
                                   "A pack texture assetId or vanilla:<path> from nova.vanilla.list.")},
             {"region", described(readRegion, "Read a rectangle inside the selected image, at most 256 by 256.")},
             {"layer", described(stringField(36, "^[a-f0-9]{8}(-[a-f0-9]{4}){3}-[a-f0-9]{12}$"),
                                "A layer UUID in an open draft. Defaults to the visible composite.")},
             {"frame", described(integerField(0, 1023), "Zero-based source frame index. Defaults to the active "
                                 "frame of an open draft or the whole saved spritesheet.")},
             {"version", version}, {"identity", identity}}, {"generation", "assetId"});
        define("nova.asset.open",
            "Open an indexed pack texture, animation or model in an editor tab and obtain its edit revision. "
            "Requires editing permission. Reuses an existing open document when possible.",
            {{"generation", current}, {"projectId", project}, {"assetId", asset}},
            {"generation", "projectId", "assetId"}, false);
        define("nova.asset.close",
            "Close the editor tab of a texture, animation or model that has no unsaved changes, freeing one of the "
            "32 document slots. Refuses a document with unsaved changes (document_dirty); never discards edits.",
            {{"generation", current}, {"projectId", project}, {"assetId", asset}},
            {"generation", "projectId", "assetId"}, false);
        define("nova.pack.bootstrap",
            "Initialize an authorized folder as a Java 1.21.11 resource pack. Creates pack.mcmeta and the "
            "standard Minecraft texture folders if metadata is absent. Requires editing permission.",
            {{"generation", current}, {"projectId", project}, {"indexRevision", generation}, {"description", stringField(128)}},
            {"generation", "projectId", "indexRevision"}, false);
        define("nova.pack.fix",
            "Repair the pack problems that nova.pack.validate marks with an autofix: UVs outside 0-16, invalid "
            "animation frame indices, a missing or malformed pack.mcmeta, backslashes in resource references and "
            "(only with safe_only=false) unused texture variables. Edits saved files atomically and journals every "
            "original so the user can undo; files with an open unsaved document are skipped. Use dry_run to preview. "
            "Requires editing permission.",
            {{"generation", current}, {"projectId", project},
             {"dry_run", described(QJsonObject{{"type", "boolean"}}, "Report what would change without writing anything.")},
             {"safe_only", described(QJsonObject{{"type", "boolean"}}, "true (default): apply only fixes marked safe.")},
             {"fix_ids", described(arrayField(stringField(48, "^[a-z_]+$"), 1, 8), "Only these autofix ids, for example clamp_uv.")},
             {"paths", described(arrayField(stringField(256, "^(pack\\.mcmeta|assets/[a-z0-9_.-]+/[a-z0-9_./-]+)$"), 1, 32),
                                 "Only these saved pack files; defaults to the whole pack.")}},
            {"generation", "projectId"}, false);
        const auto migrateVersion = described(stringField(16, R"(^[0-9]{1,3}(\.[0-9]{1,3}){1,2}$)"),
                                              "A Minecraft Java version from Nova's registry, such as 26.1.");
        const QJsonObject migrateFields{{"generation", current}, {"projectId", project},
            {"target_version", migrateVersion},
            {"source_version", described(migrateVersion, "The version the pack is written for; defaults to the one pack.mcmeta declares.")},
            {"extend_range", described(QJsonObject{{"type", "boolean"}}, "Keep the lowest format the pack declares and extend the "
                                       "range up to the target, instead of declaring only the target.")}};
        define("nova.pack.migrate_plan",
            "Dry run of moving the pack to another Minecraft version: pack.mcmeta format changes, version rules (such as "
            "26.3 removing element shade), vanilla paths renamed between cached baselines with the references to them, and "
            "files that need manual review. Writes nothing. Returns a planId for nova.pack.migrate.",
            migrateFields, {"generation", "projectId", "target_version"}, true);
        auto migrateApply = migrateFields;
        migrateApply["plan_id"] = described(stringField(64, "^[a-f0-9]{64}$"), "The planId from nova.pack.migrate_plan of the same arguments.");
        define("nova.pack.migrate",
            "Apply exactly the plan nova.pack.migrate_plan returned (same arguments and planId). Each changed file is "
            "journaled first, a failed step restores the pack, and the user can roll the run back in Nova. Files with an open "
            "unsaved document are never changed. Requires editing permission.",
            migrateApply, {"generation", "projectId", "target_version", "plan_id"}, false);
        add("nova.texture.analyze",
            "Check visible colours, luminance ramps, block tile edges and the frame layout against locally cached "
            "vanilla. Compare up to 16 pack textures for near duplicates. Uses the active draft frame or first "
            "saved source frame. Findings are advisory.",
            {{"generation", current}, {"projectId", project}, {"assetId", asset}, {"assetIds", arrayField(asset, 1, 16)}},
            {"generation", "projectId"});
        // nova.edit.preview, both workflow tools, nova.texture.edit and nova.texture.adjust_bulk
        // repeat command schemas from nova.edit.batch (the full set is about 23 KB), and $defs
        // cannot be shared across tools. tools/list names their operations by command only
        // (listedTools()); calls are still checked against the full schemas here.
        QJsonArray commandNames;
        for (const QJsonValue &tool : list)
            if (tool["name"] == "nova.edit.batch")
                for (const QJsonValue &variant : tool["inputSchema"]["properties"]["operations"]["items"]["oneOf"].toArray())
                    commandNames.append(variant["properties"]["command"]["enum"].toArray().at(0));
        const QJsonObject briefOperation{{"type", "object"}, {"required", QJsonArray{"command"}},
            {"properties", QJsonObject{{"command", QJsonObject{{"type", "string"}, {"enum", commandNames}}}}},
            {"description", "One operation exactly as in nova.edit.batch operations; that schema lists each "
                            "command's fields."}};
        auto shorten = [&](QJsonObject fields) {
            auto operations = fields["operations"].toObject();
            operations["items"] = briefOperation;
            fields["operations"] = operations;
            return fields;
        };
        for (qsizetype i = 0; i < list.size(); ++i) {
            auto tool = list.at(i).toObject();
            const auto name = tool["name"].toString();
            auto schema = tool["inputSchema"].toObject();
            auto properties = schema["properties"].toObject();
            properties["verbosity"] = QJsonObject{{"enum", QJsonArray{"summary", "full"}}};
            if (name.endsWith(".edit") || name == "nova.edit.batch" || name == "nova.edit.undo" ||
                name == "nova.edit.redo" || name == "nova.workflow.execute" || !compactTextureCommand(name).isEmpty())
                properties["include"] = QJsonObject{{"enum", QJsonArray{"document", "summary"}},
                    {"description", "summary omits document dimensions, layers, frames and other editor state."}};
            schema["properties"] = properties;
            if (name == "nova.edit.preview" || name == "nova.workflow.plan" || name == "nova.workflow.execute") {
                auto brief = schema;
                auto fields = brief["properties"].toObject();
                if (fields.contains("stages")) {
                    auto stages = fields["stages"].toObject();
                    auto stage = stages["items"].toObject();
                    stage["properties"] = shorten(stage["properties"].toObject());
                    stages["items"] = stage;
                    fields["stages"] = stages;
                } else {
                    fields = shorten(fields);
                }
                brief["properties"] = fields;
                briefSchemas().insert(name, brief);
            }
            if (name.endsWith(".edit") || name == "nova.edit.batch" || name == "nova.edit.preview" ||
                name == "nova.workflow.plan" || name == "nova.workflow.execute" || name == "nova.texture.adjust_bulk")
                schema = shareSchemaNodes(schema);
            tool["inputSchema"] = schema;
            // Edits change open documents in memory and are undoable, so only the two saves, which
            // overwrite pack files, are destructive. Every mutation except adjust_bulk is pinned to a
            // revision (or rejects an existing destination), so repeating the call changes nothing more.
            auto annotations = tool["annotations"].toObject();
            annotations["title"] = toolTitle(name);
            if (!annotations["readOnlyHint"].toBool()) {
                annotations["destructiveHint"] = name.startsWith("nova.drafts.save");
                annotations["idempotentHint"] = name != "nova.texture.adjust_bulk";
            }
            tool["annotations"] = annotations;
            list.replace(i, tool);
        }
        return list;
    }();
    return definitions;
}
// What tools/list publishes. Differs from tools() in three measured ways, none of which changes
// how calls are checked (that always uses the full schemas in tools()):
// - preview, workflow, nova.texture.edit and nova.texture.adjust_bulk operations, and
//   nova.asset.create_preview parameters, are listed by command only; nova.edit.batch's and
//   nova.asset.create's listings carry the fields.
// - the optional outputSchema is omitted (MCP 2025-11-25 allows a listing without one; clients
//   such as the official SDKs then pass structuredContent through without validating it).
// - $defs left unreferenced by the brief forms are pruned.
const QJsonArray &listedTools() {
    static const auto listing = [] {
        auto list = tools();
        for (qsizetype i = 0; i < list.size(); ++i) {
            auto tool = list.at(i).toObject();
            const auto name = tool["name"].toString();
            if (const auto brief = briefSchemas().value(name); !brief.isEmpty())
                tool["inputSchema"] = brief;
            tool.remove("outputSchema");
            auto schema = tool["inputSchema"].toObject();
            auto fields = schema["properties"].toObject();
            if (name == "nova.texture.edit") {
                fields["operation"] = briefOperationSchema(fields["operation"].toObject()["oneOf"].toArray(),
                    "One texture operation with the fields it has in nova.edit.batch operations; "
                    "only these texture commands are accepted here.");
                schema["properties"] = fields;
            } else if (name == "nova.texture.adjust_bulk") {
                auto operations = fields["operations"].toObject();
                operations["items"] = briefOperationSchema(operations["items"].toObject()["oneOf"].toArray(),
                    "One colour adjustment with the fields it has in nova.edit.batch operations, "
                    "without layer; only these adjustment commands are accepted here.");
                fields["operations"] = operations;
                schema["properties"] = fields;
            } else if (name == "nova.asset.create_preview") {
                fields["parameters"] = briefOperationSchema(
                    fields["parameters"].toObject()["oneOf"].toArray(),
                    "Creation parameters exactly as in nova.asset.create; only these creation "
                    "commands are accepted.");
                schema["properties"] = fields;
            }
            if (schema != tool["inputSchema"].toObject()) {
                pruneSchemaDefs(schema);
                tool["inputSchema"] = schema;
            }
            list.replace(i, tool);
        }
        return list;
    }();
    return listing;
}
QString escapePointer(QString key) {
    return key.left(64).replace('~', "~0").replace('/', "~1");
}
QString expected(const QJsonObject &schema, const QString &fallback) {
    const auto description = schema["description"].toString();
    return description.isEmpty() ? fallback : "expected " + description.left(1).toLower() + description.mid(1);
}
// Same acceptance rules as before; on failure it names the JSON pointer and the rule.
SchemaError check(const QJsonValue &value, const QJsonObject &schema, const QString &pointer, const QJsonObject &defs) {
    auto fail = [&](const QString &why) {
        return SchemaError{pointer, QString("Invalid argument at %1: %2").arg(pointer.isEmpty() ? "/" : pointer, why)};
    };
    if (schema.contains("$ref")) {
        const auto ref = schema["$ref"].toString();
        const auto target = defs[ref.mid(8)].toObject();
        if (!ref.startsWith("#/$defs/") || target.isEmpty())
            return fail("the server schema reference could not be resolved.");
        return check(value, target, pointer, defs);
    }
    if (schema.contains("oneOf")) {
        const auto options = schema["oneOf"].toArray();
        // Command forms are told apart by their constant command, so only that form can match.
        // Any other oneOf (or a command shared by several forms) checks every form.
        if (const auto command = value.toObject().value("command"); command.isString()) {
            QJsonObject only;
            int named = 0;
            bool discriminated = true;
            for (const auto &option : options) {
                auto form = option.toObject();
                if (form.contains("$ref"))
                    form = defs[form["$ref"].toString().mid(8)].toObject();
                auto field = form["properties"].toObject()["command"].toObject();
                if (field.contains("$ref"))
                    field = defs[field["$ref"].toString().mid(8)].toObject();
                const auto names = field["enum"].toArray();
                if (names.isEmpty() || !form["required"].toArray().contains("command")) {
                    discriminated = false;
                    break;
                }
                if (names.contains(command) && ++named == 1)
                    only = form;
            }
            if (discriminated && named == 0)
                return fail(QString("unknown command \"%1\".").arg(command.toString().left(48)));
            if (discriminated && named == 1)
                return check(value, only, pointer, defs);
        }
        int matches = 0;
        for (const auto &option : options)
            matches += check(value, option.toObject(), pointer, defs).isEmpty();
        if (matches == 1)
            return {};
        if (matches > 1)
            return fail("the value matches more than one allowed form.");
        // Commands: explain the variant that has the same command name.
        const auto command = value.toObject().value("command");
        for (const auto &option : options) {
            const auto names = option.toObject()["properties"].toObject()["command"].toObject()["enum"].toArray();
            if (command.isString() && names.contains(command))
                return check(value, option.toObject(), pointer, defs);
        }
        if (command.isString())
            return fail(QString("unknown command \"%1\".").arg(command.toString().left(48)));
        return fail("the value does not match any allowed form.");
    }
    if (schema.contains("enum")) {
        const auto values = schema["enum"].toArray();
        if (values.contains(value))
            return {};
        QStringList names;
        for (const auto &option : values)
            names << QString::fromUtf8(QJsonDocument(QJsonArray{option}).toJson(QJsonDocument::Compact)).mid(1).chopped(1);
        return fail("expected one of " + names.join(", ") + '.');
    }
    const auto type = schema["type"];
    if (type == "object") {
        if (!value.isObject())
            return fail("expected an object.");
        const auto args = value.toObject();
        const auto properties = schema["properties"].toObject();
        for (const auto &key : schema["required"].toArray())
            if (!args.contains(key.toString())) {
                const auto child = pointer + '/' + escapePointer(key.toString());
                return {child, QString("Missing required argument %1.").arg(child)};
            }
        for (auto it = args.begin(); it != args.end(); ++it) {
            const auto child = pointer + '/' + escapePointer(it.key());
            if (!properties.contains(it.key()))
                return {child, QString("Unknown argument %1. Allowed: %2.").arg(child,
                                   properties.isEmpty() ? QString("none") : properties.keys().join(", "))};
            if (const auto error = check(it.value(), properties[it.key()].toObject(), child, defs); !error.isEmpty())
                return error;
        }
        return {};
    }
    if (type == "array") {
        const auto values = value.toArray();
        const int min = schema["minItems"].toInt(), max = schema["maxItems"].toInt();
        if (!value.isArray())
            return fail("expected an array.");
        if (values.size() < min || values.size() > max)
            return fail(QString("expected %1 to %2 items.").arg(min).arg(max));
        for (qsizetype i = 0; i < values.size(); ++i)
            if (const auto error = check(values[i], schema["items"].toObject(), pointer + '/' + QString::number(i), defs);
                !error.isEmpty())
                return error;
        return {};
    }
    if (type == "boolean")
        return value.isBool() ? SchemaError{} : fail("expected true or false.");
    if (type == "integer" || type == "number") {
        const auto n = value.toDouble();
        const auto range = QString("from %1 to %2").arg(schema["minimum"].toDouble()).arg(schema["maximum"].toDouble());
        if (!value.isDouble() || (type == "integer" && n != std::floor(n)))
            return fail(QString(type == "integer" ? "expected an integer %1." : "expected a number %1.").arg(range));
        if (n < schema["minimum"].toDouble() || n > schema["maximum"].toDouble())
            return fail(QString("expected a value %1.").arg(range));
        return {};
    }
    const auto string = value.toString();
    if (!value.isString())
        return fail(expected(schema, "expected a string."));
    if (string.size() < schema["minLength"].toInt() || string.size() > schema["maxLength"].toInt())
        return fail(expected(schema, QString("expected at most %1 characters.").arg(schema["maxLength"].toInt())));
    if (!schema.contains("pattern"))
        return {};
    // Compiling a pattern costs far more than matching it; the schemas use a few dozen.
    thread_local QHash<QString, QRegularExpression> compiled;
    const auto source = schema["pattern"].toString();
    auto pattern = compiled.find(source);
    if (pattern == compiled.end())
        pattern = compiled.insert(source, QRegularExpression(source));
    const auto match = pattern->match(string);
    if (match.hasMatch() && match.capturedLength() == string.size())
        return {};
    return fail(expected(schema, "expected a value of the form " + schema["pattern"].toString() + '.'));
}
// Workflow starters (prompts/list, prompts/get): user-chosen task templates that name the tools in
// the order that works best. They grant nothing; every call they lead to is checked as usual.
struct Prompt {
    QString name, title, description;
    QStringList arguments; // all optional
    QString text;          // {argument} placeholders are replaced
};
const QList<Prompt> &prompts() {
    static const QList<Prompt> list{
        {"pixel-art", "Create pixel art",
         "Draw a new texture in a single Nova call and return a preview of the draft.",
         {"asset", "goal"},
         "Create pixel art for {asset}. Goal: {goal}. Use nova.project.info once for projectId and generation "
         "if unknown. Call nova.texture.create_png with namespace, path without extension, palette and rows "
         "or a generated pngBase64. Set returnPreview=true. Leave the new texture as an unsaved draft for review."},
        {"retexture", "Retexture an asset",
         "Edit one pack texture in Nova, checking it against vanilla and validating before saving.",
         {"asset", "goal"},
         "Retexture {asset} in the authorized Nova resource pack. Goal: {goal}.\n"
         "1. nova.project.info with textures for the exact ID or pack path, generation, projectId and style notes.\n"
         "2. Use the returned assetId and revision. Use nova.assets.list for a search, nova.asset.open only if closed.\n"
         "3. Compare with vanilla: nova.asset.preview_image with assetIds [assetId, \"vanilla:<path>\"], "
         "pixelGrid true; nova.texture.read for exact pixels.\n"
         "4. Edit with nova.edit.batch (select_* to limit the area, layer_select for the layer) or "
         "nova.texture.put_pixels; pass returnPreview true to see each result.\n"
         "5. nova.workflow.validate_changes, then ask the user before nova.drafts.save."},
        {"audit-pack", "Audit the pack",
         "Validate the pack and summarize problems with their next steps, without editing anything.",
         {"focus"},
         "Audit the authorized Nova resource pack{focus}. Use nova.pack.validate, then nova.asset.relationships "
         "and nova.texture.analyze for the assets with findings. Report each problem with its rule, evidence and "
         "next step; do not edit or save."},
        {"recolor-set", "Recolour a set of textures",
         "Apply one colour adjustment to several textures as separate undoable edits.",
         {"search", "adjustment"},
         "Recolour the pack textures matching \"{search}\": {adjustment}.\n"
         "1. nova.project.info, then nova.assets.list with that search.\n"
         "2. Use nova.texture.adjust_bulk with returnPreview=true and expectedRevision \"current\" "
         "for up to 64 targets. Send _meta.progressToken to follow progress. Each target is its own undo step.\n"
         "3. Check the contact sheet and each result. Use nova.asset.preview_image for any remaining "
         "targets and nova.workflow.validate_changes to check the edits."}};
    return list;
}
bool validId(const QJsonValue &value) {
    if (value.isString())
        return value.toString().size() <= 256;
    const auto n = value.toDouble();
    return value.isDouble() && std::floor(n) == n && std::abs(n) <= 9007199254740991.0;
}
}

QStringList categories() {
    return {"Animations", "Blocks", "Items", "Entities", "GUI", "Particles", "Environment",
            "Models", "Blockstates", "Fonts", "Sounds", "Other assets"};
}
QString randomToken() {
    QByteArray bytes(32, '\0');
    for (qsizetype i = 0; i < bytes.size(); i += 4) {
        const auto word = QRandomGenerator::system()->generate();
        for (int j = 0; j < 4; ++j)
            bytes[i + j] = char(word >> (8 * j));
    }
    return QString::fromLatin1(bytes.toHex());
}
QJsonObject rpcError(const QJsonValue &id, int code, const QString &message, const QJsonValue &data) {
    QJsonObject error{{"code", code}, {"message", message}};
    if (!data.isUndefined() && !data.isNull())
        error["data"] = data;
    return {{"jsonrpc", "2.0"}, {"id", id}, {"error", error}};
}
QJsonObject toolError(const QString &code, const QString &message, const QJsonObject &details) {
    QJsonObject error{{"code", code}, {"message", message}};
    if (!details.isEmpty())
        error["details"] = details;
    return {{"error", error}};
}
QJsonObject progressNotification(const QJsonValue &token, int progress, int total, const QString &message) {
    QJsonObject params{{"progressToken", token}, {"progress", progress}, {"total", total}};
    if (!message.isEmpty())
        params["message"] = message.left(200);
    return {{"jsonrpc", "2.0"}, {"method", "notifications/progress"}, {"params", params}};
}
QJsonObject resourceReply(const QJsonValue &id, const QString &uri, const QString &mimeType, const QString &text) {
    return reply(id, {{"contents", QJsonArray{QJsonObject{{"uri", uri}, {"mimeType", mimeType}, {"text", text}}}}});
}
SchemaError checkArguments(const QJsonValue &value, const QJsonObject &schema) {
    return check(value, schema, {}, schema["$defs"].toObject());
}
const QJsonArray &toolDefinitions() { return tools(); }
QString toolDisplayName(const QString &tool) { return toolTitle(tool); }
const QJsonArray &toolListing() { return listedTools(); }
bool nativeTextureCommand(const QString &command) { return nativeTextureCommands().contains(command); }
QString compactTextureCommand(const QString &tool) {
    for (const auto name : {"put_pixels", "palette_remap", "gradient_map", "harmonize_palette", "erase"})
        if (tool == QString("nova.texture.") + name)
            return name;
    return {};
}
namespace {
QJsonObject humanSummaryFields(const QJsonObject &payload) {
    QJsonObject summary;
    for (const auto key : {"assetId", "path", "documentId", "draftRevision", "revision", "generation", "projectId",
                           "indexRevision", "name", "type", "source", "version", "minecraftVersion", "status",
                           "identity", "nextOffset", "changed", "opened", "dirty", "undoAvailable", "redoAvailable",
                           "pixelsChanged", "encoding", "layer", "frame", "found", "truncated", "committed", "rejected",
                           "error", "failure"})
        if (payload.contains(key))
            summary[key] = payload[key];
    const auto edit = payload["changeSummary"].toObject();
    if (!summary.contains("assetId") && edit.contains("assetId"))
        summary["assetId"] = edit["assetId"];
    if (!summary.contains("path") && edit.contains("assetPath"))
        summary["path"] = edit["assetPath"];
    return summary;
}
QJsonObject humanSummary(const QJsonObject &payload) {
    auto summary = humanSummaryFields(payload);
    if (payload.contains("targets") && payload.contains("textures"))
        summary["targets"] = payload["targets"];
    for (const auto key : {"pixels", "colorCount", "visiblePixels", "text", "counts", "saved", "failed", "stageOutcomes"})
        if (payload.contains(key))
            summary[key] = payload[key];
    for (const auto key : {"assets", "drafts", "results", "stages", "textures", "topics"}) {
        const auto rows = payload[key].toArray();
        if (rows.isEmpty())
            continue;
        QJsonArray items;
        for (const QJsonValue &value : rows) {
            auto row = humanSummaryFields(value.toObject());
            for (const auto field : {"topic", "title", "uri", "documentOpen", "animated", "colorCount", "texture"})
                if (value.toObject().contains(field))
                    row[field] = value[field];
            if (!row.isEmpty())
                items.append(row);
        }
        summary[key] = items;
    }
    if (payload["document"].isObject())
        summary["document"] = humanSummaryFields(payload["document"].toObject());
    if (summary == payload)
        return summary;
    const auto change = payload["changed"];
    const QString headline = change.isBool() ? (change.toBool() ? "Changes applied. " : "No changes applied. ") : "";
    summary["summary"] = headline + "Use verbosity full for the complete result.";
    return summary;
}
} // namespace
QJsonObject toolReply(const QJsonValue &id, const QJsonObject &payload, bool fullText) {
    auto metadata = payload;
    const auto image = metadata.take("_pngImage").toString();
    const bool error = payload.contains("error");
    const auto json = QJsonDocument(fullText || error ? metadata : humanSummary(metadata)).toJson(QJsonDocument::Compact);
    QJsonObject result{{"content", QJsonArray{QJsonObject{{"type", "text"},
                        {"text", QString::fromUtf8(json)}}}}};
    // Output schemas describe successful results, and clients may validate any structured
    // content against them. A tool error is therefore reported in its text block only.
    if (error)
        result["isError"] = true;
    else
        result["structuredContent"] = metadata;
    if (!image.isEmpty()) {
        auto content = result["content"].toArray();
        content.append(QJsonObject{{"type", "image"}, {"mimeType", "image/png"}, {"data", image}});
        result["content"] = content;
    }
    return reply(id, result);
}

Request Protocol::receive(const QByteArray &line) {
    Request result;
    auto fail = [&](int code, const QString &message) {
        result.response = rpcError(result.id, code, message);
        return result;
    };
    if (line.size() > RequestLimit)
        return fail(-32600, "Request exceeds the framing limit");
    QStringDecoder utf8(QStringDecoder::Utf8);
    const QString decoded = utf8(line);
    Q_UNUSED(decoded);
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(line, &error);
    if (utf8.hasError())
        return fail(-32700, "Invalid UTF-8");
    if (error.error != QJsonParseError::NoError) {
        // Qt's document parser rejects valid scalar JSON. JSON-RPC rejects its shape.
        QJsonParseError scalarError;
        QJsonDocument::fromJson("[" + line + "]", &scalarError);
        return scalarError.error == QJsonParseError::NoError
            ? fail(-32600, "Expected a JSON-RPC object") : fail(-32700, "Invalid JSON");
    }
    const auto message = document.object();
    const auto method = message["method"].toString();
    const bool notification = !message.contains("id");
    if (!notification && validId(message["id"]))
        result.id = message["id"];
    if (message["jsonrpc"] != "2.0" || method.isEmpty() || (!notification && result.id.isNull()) ||
        message.contains("result") || message.contains("error"))
        return fail(-32600, "Invalid JSON-RPC request");
    if (message.contains("params") && !message["params"].isObject())
        return notification ? result : fail(-32602, "Expected object params");
    const auto params = message["params"].toObject();
    if (notification) {
        if (method == "notifications/initialized" && state == State::AwaitingNotification)
            state = State::Ready;
        if (method == "notifications/cancelled" && state == State::Ready && validId(params["requestId"]))
            result.cancelId = params["requestId"];
        return result;
    }
    if (method == "initialize") {
        if (state != State::Initial)
            return fail(-32600, "Session already initialized");
        const auto info = params["clientInfo"].toObject();
        if (params["protocolVersion"].toString().isEmpty() || !params["capabilities"].isObject() ||
            info["name"].toString().isEmpty() || info["version"].toString().isEmpty())
            return fail(-32602, "Invalid initialization parameters");
        client = info["name"].toString().left(80).simplified();
        state = State::AwaitingNotification;
        result.response = reply(result.id, {{"protocolVersion", Version},
            {"capabilities", QJsonObject{{"tools", QJsonObject{}}, {"resources", QJsonObject{}},
                                         {"prompts", QJsonObject{}}, {"completions", QJsonObject{}}}},
            {"serverInfo", QJsonObject{{"name", "Nova Studio"}, {"version", nova::AppVersion}}},
            {"instructions", guides::instructions()}});
    } else if (method == "ping") {
        result.response = reply(result.id, {});
    } else if (method != "tools/list" && method != "tools/call" && method != "resources/list" &&
               method != "resources/read" && method != "resources/templates/list" && method != "prompts/list" &&
               method != "prompts/get" && method != "completion/complete") {
        return fail(-32601, "Method not found");
    } else if (state != State::Ready) {
        return fail(-32002, "Initialize the session first");
    } else if (method == "prompts/list") {
        if (params.contains("cursor"))
            return fail(-32602, "Unknown prompts cursor");
        QJsonArray list;
        for (const auto &prompt : prompts()) {
            QJsonArray arguments;
            for (const auto &argument : prompt.arguments)
                arguments.append(QJsonObject{{"name", argument}, {"required", false}});
            list.append(QJsonObject{{"name", prompt.name}, {"title", prompt.title},
                                    {"description", prompt.description}, {"arguments", arguments}});
        }
        result.response = reply(result.id, {{"prompts", list}});
    } else if (method == "prompts/get") {
        const auto name = params["name"].toString();
        const auto found = std::find_if(prompts().cbegin(), prompts().cend(),
                                        [&](const Prompt &prompt) { return prompt.name == name; });
        if (found == prompts().cend())
            return fail(-32602, "Unknown prompt; prompts/list names them");
        static const QHash<QString, QString> unset{{"asset", "the texture the user names"},
            {"goal", "as the user describes"}, {"search", "the user's choice"}, {"adjustment", "as the user describes"}};
        const auto values = params["arguments"].toObject();
        auto text = found->text;
        for (const auto &argument : found->arguments) {
            auto value = values[argument].toString().left(200).simplified();
            if (argument == "focus")
                value = value.isEmpty() ? QString() : ", focusing on " + value;
            else if (value.isEmpty())
                value = unset.value(argument);
            text.replace('{' + argument + '}', value);
        }
        result.response = reply(result.id, {{"description", found->description},
            {"messages", QJsonArray{QJsonObject{{"role", "user"},
                {"content", QJsonObject{{"type", "text"}, {"text", text}}}}}}});
    } else if (method == "completion/complete") {
        // Completes the nova://rules/{version}/{topic} template and prompt arguments that have a
        // fixed set of values. Anything else completes to nothing.
        const auto ref = params["ref"].toObject();
        const auto argument = params["argument"].toObject();
        const auto prefix = argument["value"].toString().left(64);
        QStringList candidates;
        if (ref["type"] == "ref/resource" && ref["uri"] == "nova://rules/{version}/{topic}") {
            if (argument["name"] == "version")
                candidates = guides::guideVersions();
            else if (argument["name"] == "topic")
                candidates = guides::topics();
        }
        QJsonArray values;
        for (const auto &candidate : std::as_const(candidates))
            if (candidate.startsWith(prefix, Qt::CaseInsensitive) && values.size() < 100)
                values.append(candidate);
        result.response = reply(result.id, {{"completion", QJsonObject{{"values", values},
            {"total", values.size()}, {"hasMore", false}}}});
    } else if (method == "resources/list" || method == "resources/templates/list") {
        if (params.contains("cursor"))
            return fail(-32602, "Unknown resources cursor");
        result.response = method == "resources/list" ? reply(result.id, {{"resources", guides::resources()}})
                                                     : reply(result.id, {{"resourceTemplates", guides::resourceTemplates()}});
    } else if (method == "resources/read") {
        const auto uri = params["uri"].toString();
        if (!params["uri"].isString() || uri.isEmpty() || uri.size() > 256)
            return fail(-32602, "Expected params.uri: a Nova resource URI from resources/list");
        QString version, topic;
        if (uri == guides::IndexUri) {
            result.response = resourceReply(result.id, uri, "text/markdown", guides::indexText());
        } else if (guides::parseUri(uri, &version, &topic)) {
            const auto found = guides::guide(version, topic);
            result.response = found.code.isEmpty()
                ? resourceReply(result.id, uri, "text/markdown", found.guide.text)
                : rpcError(result.id, -32002, found.message,
                           QJsonObject{{"uri", uri}, {"reason", found.code}, {"details", found.details}});
        } else if (uri == guides::StyleNotesUri) {
            result.resource = uri;
        } else {
            result.response = rpcError(result.id, -32002,
                "Resource not found. Nova resources are listed by resources/list; guides use "
                "nova://rules/{version}/{topic}.", QJsonObject{{"uri", uri}});
        }
    } else if (method == "tools/list") {
        if (params.contains("cursor"))
            return fail(-32602, "Unknown tools cursor");
        result.response = reply(result.id, {{"tools", listedTools()}});
    } else {
        const auto name = params["name"].toString();
        for (const auto &entry : tools()) {
            const auto def = entry.toObject();
            if (def["name"] != name)
                continue;
            const auto args = params["arguments"].toObject();
            const auto invalid = params.contains("arguments") && !params["arguments"].isObject()
                ? SchemaError{"", "Invalid argument at /: expected an object of named arguments."}
                : checkArguments(args, def["inputSchema"].toObject());
            if (!invalid.isEmpty()) {
                result.response = toolReply(result.id, toolError("invalid_arguments", invalid.message,
                                                                 {{"pointer", invalid.pointer}}));
                return result;
            }
            if (name == "nova.guide.list") {
                result.response = toolReply(result.id, guides::catalog(), args["verbosity"] == "full");
                return result;
            }
            if (name == "nova.guide.get") {
                const auto found = guides::guide(args["version"].toString(), args["topic"].toString());
                result.response = toolReply(result.id, found.code.isEmpty()
                    ? QJsonObject{{"uri", found.guide.uri}, {"topic", found.guide.topic},
                                  {"version", found.guide.version}, {"title", found.guide.title},
                                  {"mimeType", "text/markdown"}, {"text", found.guide.text}}
                    : toolError(found.code, found.message, found.details), args["verbosity"] == "full");
                return result;
            }
            result.tool = name;
            result.arguments = args;
            if (const auto token = params["_meta"].toObject()["progressToken"]; validId(token))
                result.progressToken = token;
            return result;
        }
        return fail(-32602, "Unknown tool");
    }
    return result;
}
}
