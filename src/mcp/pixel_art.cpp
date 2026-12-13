// SPDX-License-Identifier: GPL-3.0-or-later
#include "pixel_art.h"
#include "protocol.h"
#include "texture_edit.h"
#include <QJsonArray>

namespace nova::mcp {
// Accept a complete drawing, never a path to a file outside the project. Reuse
// put_pixels so index characters and straight-alpha colours have one meaning.
QJsonObject pixelArtImage(const QJsonObject &args, QImage &result) {
    auto invalid = [](const QString &pointer, const QString &message) {
        return toolError("invalid_arguments", message, {{"pointer", pointer}});
    };
    if (args.contains("pngBase64")) {
        if (args.contains("palette") || args.contains("rows"))
            return invalid("/pngBase64", "Supply either /pngBase64 or /palette and /rows.");
        const auto failure = texture::decodePng(args["pngBase64"].toString(), result);
        return failure.ok() ? QJsonObject{} : invalid(failure.pointer, failure.message);
    }
    if (!args.contains("palette") || !args.contains("rows"))
        return invalid(args.contains("rows") ? "/palette" : "/rows", "Supply /palette and /rows or a /pngBase64 image.");
    const auto palette = args["palette"].toArray();
    if (palette.isEmpty() || palette.size() > 62)
        return invalid("/palette", "Use 1 to 62 palette colours.");
    const auto rows = args["rows"].toArray();
    const int width = rows.isEmpty() ? 0 : rows.first().toString().size(), height = rows.size();
    if (width < 1 || height < 1 || width > texture::MaxSide || height > texture::MaxSide)
        return invalid("/rows", "Use 1 to 256 /rows of 1 to 256 pixels each.");
    QImage blank(width, height, QImage::Format_RGBA8888);
    blank.fill(Qt::transparent);
    const QJsonObject draw{{"x", 0}, {"y", 0}, {"width", width}, {"height", height},
                           {"palette", args["palette"]}, {"rows", rows}};
    const auto failure = texture::apply("put_pixels", draw, blank, {}, &result);
    return failure.ok() ? QJsonObject{} : invalid(failure.pointer, failure.message);
}

} // namespace nova::mcp
