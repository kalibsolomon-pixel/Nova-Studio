// SPDX-License-Identifier: GPL-3.0-or-later
#include "inspection.h"
#include "migration_tool.h"
#include "relationships.h"
#include "scope.h"
#include "sources.h"
#include "vanilla/cache.h"
#include "vanilla_access.h"
#include <QBuffer>
#include <QElapsedTimer>
#include "protocol.h"
#include "validation.h"
#include "minecraft_animation.h"
#include "project.h"
#include "texture_edit.h"
#include "imageops.h"
#include <QFileInfo>
#include <QImageReader>
#include <QJsonDocument>
#include <QMessageAuthenticationCode>
#include <QRegularExpression>
#include <algorithm>
#include <array>

namespace nova::mcp {
QString projectTexturePath(const QString &reference) {
    if (reference.contains(':'))
        return creationAssetPath(reference.section(':', 0, 0), reference.section(':', 1), false);
    if (!reference.startsWith("assets/") || reference.section('/', 2, 2) != "textures" || !reference.endsWith(".png"))
        return {};
    const auto path = creationAssetPath(reference.section('/', 1, 1), reference.section('/', 3).chopped(4), false);
    return path == reference ? path : QString{};
}
QString assetIdentifier(const Snapshot &s, const QString &path) {
    return QString::fromLatin1(QMessageAuthenticationCode::hash(
        path.toUtf8(), s.idKey, QCryptographicHash::Sha256).toHex());
}
QString resolveAssetPath(const Snapshot &s, const QString &assetId, const std::atomic_bool *cancel) {
    if (cancel && cancel->load())
        return {};
    if (const auto it = s.resolvedTargets.constFind(assetId); it != s.resolvedTargets.cend())
        return it.value();
    if (const auto it = s.openAssetPaths.constFind(assetId); it != s.openAssetPaths.cend() && logicalAsset(it.value()))
        return it.value();
    for (const auto &path : s.index.files) {
        if (cancel && cancel->load())
            break;
        if (logicalAsset(path) && assetIdentifier(s, path) == assetId)
            return path;
    }
    return {};
}
bool TargetLookup::advance(Snapshot &snapshot) {
    const auto &files = std::as_const(snapshot.index.files);
    QElapsedTimer slice;
    slice.start();
    while (!remaining.isEmpty() && next < files.size()) {
        const auto &path = files.at(next++);
        const auto id = assetIdentifier(snapshot, path);
        if (remaining.contains(id) && logicalAsset(path)) {
            snapshot.resolvedTargets.insert(id, path);
            remaining.remove(id);
        }
        if (next % 128 == 0 && slice.elapsed() >= 4)
            return false;
    }
    for (const auto &id : std::as_const(remaining))
        snapshot.resolvedTargets.insert(id, {});
    remaining.clear();
    return true;
}
namespace {
constexpr int AssetLimit = 60000;
constexpr int JsonLimit = 2 * 1024 * 1024;
QString kind(const QString &path) {
    if (path.endsWith(".png"))
        return "texture";
    if (path.endsWith(".png.mcmeta"))
        return "animation";
    if (!mc::Location::fromAsset(path, "models").isEmpty())
        return "model";
    return "resource";
}
QJsonObject entry(const Snapshot &s, const QString &path) {
    const auto &a = s.index.records.value(path);
    return {{"assetId", assetIdentifier(s, path)}, {"path", path}, {"type", kind(path)},
            {"format", QFileInfo(path).suffix().left(24)}, {"category", a.category},
            {"namespace", a.nameSpace}, {"bytes", a.size}};
}
QJsonObject json(QIODevice *file) {
    if (!file || file->size() > JsonLimit)
        return {};
    const auto doc = QJsonDocument::fromJson(file->read(JsonLimit + 1));
    return doc.isObject() ? doc.object() : QJsonObject{};
}
QJsonObject canceled() { return toolError("operation_canceled", "The operation was canceled."); }
bool provisionalAvailable(const Snapshot &s, Scope &scope, const QString &path) {
    return s.provisional.contains(path) && scope.vacant(path) &&
        (path.endsWith(".json") || scope.vacant(path + ".mcmeta"));
}
QJsonObject unsafe() { return toolError("unsafe_asset", "The indexed asset is missing or cannot be opened safely."); }
QJsonObject readArgument(const char *field, const QString &message) {
    const auto pointer = QString("/") + field;
    return toolError("invalid_arguments", QString("Invalid argument at %1: %2").arg(pointer, message),
                     {{"pointer", pointer}});
}
QJsonObject decodeTexture(QIODevice *file, QImage &image) {
    if (file->size() > 16 * 1024 * 1024)
        return toolError("texture_too_large", "PNG exceeds the 16 MiB texture read limit.");
    QImageReader reader(file, "PNG");
    reader.setAutoDetectImageFormat(false);
    const auto size = reader.size();
    if (size.width() > Document::MaxDimension || size.height() > Document::MaxDimension)
        return toolError("texture_too_large", "PNG exceeds the 4096-pixel texture read dimension limit.");
    if (!size.isEmpty())
        image = reader.read();
    return image.isNull() ? toolError("texture_unavailable", "Could not decode the texture PNG.") : QJsonObject{};
}
// Only copy pixels. Embedded metadata and layer names are never part of a reference.
QString referencePng(const QImage &image) {
    if (image.isNull() || image.width() > texture::MaxSide || image.height() > texture::MaxSide)
        return {};
    const auto input = image.convertToFormat(QImage::Format_RGBA8888);
    QImage pixels(input.size(), QImage::Format_RGBA8888);
    if (input.isNull() || pixels.isNull())
        return {};
    for (int row = 0; row < input.height(); ++row)
        std::copy_n(input.constScanLine(row), input.width() * 4, pixels.scanLine(row));
    QBuffer png;
    if (!png.open(QIODevice::WriteOnly) || !pixels.save(&png, "PNG") || png.size() > 46080)
        return {};
    return QString::fromLatin1(png.data().toBase64());
}
QJsonObject encodePixels(QImage image, const QRect &rect, const std::atomic_bool &cancel, bool png = false);
QJsonObject texturePixels(const Snapshot &s, Scope &scope, const QString &path, const QJsonObject &args,
                         const std::atomic_bool &cancel) {
    const auto id = args["assetId"].toString();
    const bool vanilla = id.startsWith("vanilla:");
    const auto doc = s.textureDocuments.value(path);
    const auto layerId = args["layer"].toString();
    const int requestedFrame = args["frame"].toInt(-1);
    int frame = requestedFrame;
    if (!vanilla && kind(path) != "texture")
        return toolError("invalid_asset_type", "Reading pixels requires a texture.");
    auto file = vanilla || s.provisional.contains(path) ? nullptr : scope.open(path);
    if (!vanilla && !file && !provisionalAvailable(s, scope, path))
        return unsafe();
    if (s.busyTextures.contains(path))
        return toolError("document_busy", "Finish the current stroke before reading the texture.");
    QImage image;
    QJsonObject meta;
    QString version = s.version;
    QString sourcePath = path;
    if (doc) {
        if (requestedFrame >= 0 && !doc->animated())
            return readArgument("frame", "the document has no animation frames.");
        auto layers = &doc->layers();
        auto frameId = doc->activeFrame();
        AnimationState animation;
        if (doc->animated()) {
            animation = doc->animationState();
            if (requestedFrame >= int(animation.frames.size()))
                return readArgument("frame", "the source frame index is out of range.");
            if (requestedFrame >= 0) {
                const auto &selected = animation.frames[size_t(requestedFrame)];
                frameId = selected.id;
                layers = &selected.layers;
            } else {
                const auto it = std::find_if(animation.frames.begin(), animation.frames.end(),
                    [frameId](const auto &candidate) { return candidate.id == frameId; });
                if (it != animation.frames.end())
                    frame = int(it - animation.frames.begin());
            }
        }
        if (!layerId.isEmpty()) {
            const auto it = std::find_if(layers->begin(), layers->end(),
                [layer = QUuid(layerId)](const auto &candidate) { return candidate.id == layer; });
            if (it == layers->end())
                return readArgument("layer", "the layer does not belong to the selected frame.");
            image = it->pixels;
        } else {
            image = frameId == doc->activeFrame() ? doc->image : doc->frameComposite(frameId);
        }
    } else {
        if (!layerId.isEmpty())
            return readArgument("layer", "only an open draft has editable layers.");
        if (vanilla) {
            version = args["version"].toString(s.version);
            sourcePath = vanillaTexturePath(id);
            VanillaTextureData data;
            const auto result = vanillaTexture(s, {{"path", sourcePath}, {"version", version},
                                                   {"identity", args["identity"]}}, &data);
            if (result.contains("error"))
                return result;
            QBuffer buffer(&data.png);
            buffer.open(QIODevice::ReadOnly);
            if (const auto error = decodeTexture(&buffer, image); !error.isEmpty())
                return error;
            if (requestedFrame >= 0)
                meta = result["animationMetadata"].toObject()["json"].toObject();
        } else {
            if (!file)
                return unsafe();
            if (const auto error = decodeTexture(file.get(), image); !error.isEmpty())
                return error;
            if (requestedFrame >= 0 && s.index.records.contains(path + ".mcmeta"))
                meta = json(scope.open(path + ".mcmeta").get());
        }
        if (requestedFrame >= 0) {
            AnimationState animation;
            if (!parseAnimation(image, meta, version, &animation, nullptr))
                return readArgument("frame", "no valid animation metadata is available for this PNG.");
            if (requestedFrame >= int(animation.frames.size()))
                return readArgument("frame", "the source frame index is out of range.");
            image = animation.frames[size_t(requestedFrame)].layers.front().pixels;
        }
    }
    if (image.isNull())
        return toolError("texture_unavailable", "The selected image has no pixels.");
    const auto region = args["region"].toObject();
    const QRect rect = region.isEmpty() ? image.rect() :
        QRect(region["x"].toInt(), region["y"].toInt(), region["width"].toInt(), region["height"].toInt());
    if (!image.rect().contains(rect))
        return readArgument("region", "the rectangle must fit inside the selected image.");
    if (rect.width() > texture::MaxSide || rect.height() > texture::MaxSide)
        return toolError("texture_too_large", "Select a region no larger than 256 by 256 pixels.");
    auto result = encodePixels(image, rect, cancel, args["encoding"] == "png");
    if (!result.contains("error")) {
        result["assetId"] = id;
        result["path"] = sourcePath;
        result["source"] = vanilla ? "vanilla" : doc ? "live" : "disk";
        result["revision"] = doc ? QJsonValue(s.revisions.value(path)) : QJsonValue();
        result["layer"] = layerId.isEmpty() ? QJsonValue() : QJsonValue(layerId);
        result["frame"] = frame < 0 ? QJsonValue() : QJsonValue(frame);
    }
    return result;
}
QJsonObject encodePixels(QImage image, const QRect &rect, const std::atomic_bool &cancel, bool png) {
    image = image.copy(rect).convertToFormat(QImage::Format_ARGB32);
    if (image.isNull())
        return toolError("texture_unavailable", "Could not allocate the selected region.");
    QHash<QRgb, int> counts;
    for (int y = 0; y < image.height(); ++y) {
        if (cancel.load())
            return canceled();
        const auto *row = reinterpret_cast<const QRgb *>(image.constScanLine(y));
        for (int x = 0; x < image.width(); ++x)
            ++counts[row[x]];
    }
    const bool indexed = counts.size() <= texture::MaxPalette;
    // Eight ASCII digits per pixel, duplicated by toolReply, with room for metadata and JSON framing.
    if (!png && !indexed && qint64(image.width()) * image.height() > 27000)
        return toolError("texture_too_large", "Exact hex rows exceed the response budget. Use PNG encoding or read a smaller region.",
                         {{"colorCount", qint64(counts.size())}, {"maxRegionPixels", 27000}});
    auto hex = [](QRgb color, bool alpha) {
        const auto rgb = color & 0xffffffu;
        return alpha ? QString("%1").arg((rgb << 8) | uint(qAlpha(color)), 8, 16, QLatin1Char('0'))
                     : QString("%1").arg(rgb, 6, 16, QLatin1Char('0'));
    };
    auto sorted = counts.keys();
    const auto end = sorted.begin() + std::min<qsizetype>(texture::MaxPalette, sorted.size());
    std::partial_sort(sorted.begin(), end, sorted.end(), [](QRgb a, QRgb b) {
        const auto left = ops::luma(a), right = ops::luma(b);
        return left != right ? left < right : a < b;
    });
    QJsonArray summary, palette, rows;
    QHash<QRgb, QChar> indices;
    for (auto it = sorted.begin(); it != end; ++it) {
        const auto color = *it;
        const auto value = '#' + hex(color, qAlpha(color) != 255);
        summary.append(QJsonObject{{"color", value}, {"luma", ops::luma(color)}, {"pixels", counts.value(color)}});
        if (indexed && !png) {
            indices.insert(color, QLatin1Char(texture::Alphabet[palette.size()]));
            palette.append(value);
        }
    }
    if (png) {
        const auto encoded = referencePng(image);
        if (encoded.isEmpty())
            return toolError("texture_too_large", "The PNG exceeds 45 KiB. Read a smaller region.");
        return {{"encoding", "png"}, {"colorCount", qint64(counts.size())}, {"paletteSummary", summary},
                {"paletteSummaryTruncated", !indexed},
                {"pixels", QJsonObject{{"x", rect.x()}, {"y", rect.y()}, {"width", rect.width()},
                                       {"height", rect.height()}, {"pngBase64", encoded}}}};
    }
    for (int y = 0; y < image.height(); ++y) {
        if (cancel.load())
            return canceled();
        QString symbols;
        symbols.reserve(image.width() * (indexed ? 1 : 8));
        const auto *row = reinterpret_cast<const QRgb *>(image.constScanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            if (indexed)
                symbols += indices.value(row[x]);
            else
                symbols += hex(row[x], true);
        }
        rows.append(symbols);
    }
    QJsonObject pixels{{"x", rect.x()}, {"y", rect.y()}, {"width", rect.width()}, {"height", rect.height()},
                       {"rows", rows}};
    if (indexed)
        pixels["palette"] = palette;
    return {{"encoding", indexed ? "indexed" : "hex"},
            {"colorCount", qint64(counts.size())}, {"paletteSummary", summary},
            {"paletteSummaryTruncated", !indexed}, {"pixels", pixels}};
}
struct FrameLayout {
    QSize sheet, frame;
    int columns = 1, rows = 1;
    bool animated = false;
    QJsonObject json() const {
        return {{"width", sheet.width()}, {"height", sheet.height()}, {"animated", animated},
                {"frameWidth", frame.width()}, {"frameHeight", frame.height()},
                {"columns", columns}, {"rows", rows}, {"sourceFrames", columns * rows}};
    }
    bool operator==(const FrameLayout &) const = default;
};
FrameLayout frameLayout(QSize sheet, const QJsonObject &metadata) {
    if (!metadata.contains("animation"))
        return {sheet, sheet};
    if (!metadata["animation"].isObject())
        return {};
    const auto frame = minecraftFrameSize(sheet, metadata["animation"].toObject());
    return frame.isEmpty() ? FrameLayout{} :
        FrameLayout{sheet, frame, sheet.width() / frame.width(), sheet.height() / frame.height(), true};
}
FrameLayout verifiedLayout(const vanilla::BaselineEntry &entry, const QString &path) {
    auto read = [&](const QString &resource, qint64 limit, QByteArray &bytes) {
        const auto file = entry.files.constFind(resource);
        return file != entry.files.cend() && file->size <= limit &&
            vanilla::BaselineCache(entry.root).readVerified(entry, resource, &bytes);
    };
    QByteArray png;
    if (!read(path, 16 * 1024 * 1024, png))
        return {};
    QBuffer buffer(&png);
    buffer.open(QIODevice::ReadOnly);
    const auto size = QImageReader(&buffer, "PNG").size();
    const auto companion = path + ".mcmeta";
    if (!entry.contains(companion))
        return frameLayout(size, {});
    QByteArray bytes;
    if (!read(companion, VanillaMetadataLimit, bytes))
        return {};
    const auto metadata = QJsonDocument::fromJson(bytes);
    return metadata.isObject() ? frameLayout(size, metadata.object()) : FrameLayout{};
}

// The inputs are premultiplied. Transparent RGB cannot create a seam or a false difference.
int visibleDifference(QRgb a, QRgb b) {
    return std::abs(qRed(a) - qRed(b)) + std::abs(qGreen(a) - qGreen(b)) +
           std::abs(qBlue(a) - qBlue(b)) + std::abs(qAlpha(a) - qAlpha(b));
}
QJsonObject tileEdgeCheck(const QImage &image, bool horizontal, bool &warn) {
    const int span = horizontal ? image.width() : image.height();
    const int count = horizontal ? image.height() : image.width();
    int mismatched = 0, wrapped = 0, interior = 0;
    for (int i = 0; i < count; ++i) {
        auto pixel = [&](int d) { return horizontal ? image.pixel(d, i) : image.pixel(i, d); };
        const int seam = visibleDifference(pixel(0), pixel(span - 1));
        mismatched += seam != 0;
        wrapped += seam;
        for (int j = 1; j < span; ++j)
            interior += visibleDifference(pixel(j - 1), pixel(j));
    }
    const auto mean = wrapped / (4.0 * count);
    const auto typical = interior / (4.0 * count * std::max(1, span - 1));
    warn |= mean >= 24 && mean >= 1.5 * typical;
    return {{"mismatchedPairs", mismatched}, {"pairs", count},
            {"meanDifference", mean}, {"interiorMeanDifference", typical}};
}
QJsonObject luminanceRamp(const std::array<int, 256> &histogram, int visible) {
    int sum = 0, low = -1, high = -1, last = -1, distinct = 0, largestGap = 0;
    for (int value = 0; value < 256; ++value) {
        if (!histogram[value])
            continue;
        if (last >= 0)
            largestGap = std::max(largestGap, value - last);
        last = value;
        ++distinct;
        sum += histogram[value];
        if (low < 0 && sum * 10 >= visible)
            low = value;
        if (high < 0 && sum * 10 >= visible * 9)
            high = value;
    }
    return {{"p10", low < 0 ? QJsonValue{} : QJsonValue(low)}, {"p90", high < 0 ? QJsonValue{} : QJsonValue(high)},
            {"distinctValues", distinct}, {"largestGap", largestGap}};
}

QJsonObject analyzeTextures(const Snapshot &s, Scope &scope, const QJsonArray &ids, const QStringList &paths,
                            const std::atomic_bool &cancel) {
    struct Sample {
        QString asset, path, source;
        QImage image;
    };
    QList<Sample> samples;
    QJsonArray results, diagnostics;
    std::optional<CacheSelection> baseline;
    int comparedPairs = 0;
    for (qsizetype i = 0; i < ids.size(); ++i) {
        if (cancel.load())
            return canceled();
        const auto asset = ids[i].toString();
        const auto &path = paths[i];
        const auto doc = s.textureDocuments.value(path);
        const auto source = doc ? "open_draft" : "disk";
        QJsonObject row{{"assetId", asset}, {"path", path}, {"source", source}};
        auto finding = [&](const char *rule, const char *message, const QJsonObject &evidence, const char *next) {
            diagnostics.append(QJsonObject{{"assetId", asset}, {"path", path}, {"source", source}, {"severity", "Warning"},
                {"rule", rule}, {"code", rule}, {"message", message}, {"evidence", QJsonArray{evidence}}, {"nextStep", next}});
        };
        auto reject = [&](const QJsonObject &error) {
            row["error"] = error["error"];
            results.append(row);
        };
        if (path.isEmpty()) {
            reject(toolError("asset_not_found", "The texture identifier is unknown or stale."));
            continue;
        }
        if (kind(path) != "texture") {
            reject(toolError("invalid_asset_type", "Analysis requires a pack texture."));
            continue;
        }
        auto file = s.provisional.contains(path) ? nullptr : scope.open(path);
        if (!file && !provisionalAvailable(s, scope, path)) {
            reject(unsafe());
            continue;
        }
        if (s.busyTextures.contains(path)) {
            reject(toolError("document_busy", "Finish the current stroke before analyzing this texture."));
            continue;
        }
        QImage image;
        FrameLayout layout;
        int frame = 0;
        if (doc) {
            image = doc->image;
            layout = frameLayout(image.size(), {});
            if (doc->animated()) {
                const auto animation = doc->animationState();
                const int count = int(animation.frames.size());
                layout = {{image.width(), image.height() * count}, image.size(), 1, count, true};
                const auto active = std::find_if(animation.frames.cbegin(), animation.frames.cend(),
                    [&](const auto &candidate) { return candidate.id == doc->activeFrame(); });
                frame = int(active - animation.frames.cbegin());
            }
            row["revision"] = s.revisions.value(path);
        } else if (file) {
            if (const auto error = decodeTexture(file.get(), image); !error.isEmpty()) {
                reject(error);
                continue;
            }
            const auto companion = path + ".mcmeta";
            auto metadata = path == "pack.png" ? nullptr : scope.open(companion);
            if (!metadata && s.index.records.contains(companion)) {
                reject(unsafe());
                continue;
            }
            QJsonObject object;
            if (metadata) {
                const auto parsed = QJsonDocument::fromJson(metadata->read(JsonLimit + 1));
                if (metadata->size() > JsonLimit || !parsed.isObject()) {
                    reject(toolError("texture_unavailable", "The texture metadata is invalid or exceeds the analysis limit."));
                    continue;
                }
                object = parsed.object();
            }
            layout = frameLayout(image.size(), object);
        }
        if (layout.frame.isEmpty()) {
            reject(toolError("texture_unavailable", "The texture has no readable image or frame layout."));
            continue;
        }
        row["layout"] = layout.json();
        row["frame"] = frame;
        if (vanilla::validBaselinePath(path)) {
            if (!baseline)
                baseline = selectTextureCache(s.vanillaCacheRoot, s.version, {}, s.baselineVersion, s.baselineIdentity);
            if (!baseline->entry) {
                row["vanillaStatus"] = baseline->status;
            } else if (!baseline->entry->contains(path)) {
                row["vanillaStatus"] = "texture_not_in_cache";
            } else {
                const auto reference = verifiedLayout(*baseline->entry, path);
                row["vanillaStatus"] = reference.frame.isEmpty() ? "unavailable" : "compared";
                if (!reference.frame.isEmpty()) {
                    row["vanillaLayout"] = reference.json();
                    if (reference != layout)
                        finding("vanilla_layout_mismatch", "Texture dimensions or animation grid differ from the verified vanilla texture.",
                            {{"actual", layout.json()}, {"vanilla", reference.json()}},
                            "Check the model UVs and animation metadata before keeping this layout.");
                }
            }
        }
        if (layout.frame.width() > texture::MaxSide || layout.frame.height() > texture::MaxSide) {
            reject(toolError("analysis_limit", "Pixel analysis supports frames up to 256 by 256."));
            continue;
        }
        if (image.size() != layout.frame)
            image = image.copy(QRect(QPoint(), layout.frame));
        image = image.convertToFormat(QImage::Format_ARGB32);
        if (image.isNull()) {
            reject(toolError("texture_unavailable", "The texture frame could not be decoded."));
            continue;
        }
        QSet<QRgb> colors;
        std::array<int, 256> histogram{};
        int visible = 0;
        for (int y = 0; y < image.height(); ++y) {
            if (cancel.load())
                return canceled();
            const auto pixels = reinterpret_cast<const QRgb *>(image.constScanLine(y));
            for (int x = 0; x < image.width(); ++x) {
                if (!qAlpha(pixels[x]))
                    continue;
                ++visible;
                colors.insert(pixels[x]);
                ++histogram[ops::luma(pixels[x])];
            }
        }
        const auto ramp = luminanceRamp(histogram, visible);
        row["colorCount"] = colors.size();
        row["visiblePixels"] = visible;
        row["luminance"] = ramp;
        if (colors.size() > 1 && ramp["p90"].toInt() - ramp["p10"].toInt() < 32)
            finding("narrow_luminance_ramp", "Most visible pixels cluster within a narrow luminance range.", ramp,
                    "Preview at native size and separate the main shadows and highlights if detail is hard to read.");
        if (ramp["distinctValues"].toInt() >= 3 && ramp["largestGap"].toInt() >= 64)
            finding("abrupt_luminance_jump", "The luminance ramp has a large jump between adjacent values.", ramp,
                    "Check whether the high-contrast step helps the silhouette or needs an intermediate shade.");
        image = image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
        if (path.section('/', 2).startsWith("textures/block/")) {
            bool seam = false;
            const QJsonObject edges{{"x", tileEdgeCheck(image, true, seam)}, {"y", tileEdgeCheck(image, false, seam)}};
            row["tileEdges"] = edges;
            if (seam)
                finding("visible_tile_seam", "Opposite edges differ more than adjacent pixels inside the tile.", edges,
                        "Review a 2 by 2 repeat and continue any cut-off clusters across the tile edge.");
        }
        for (const auto &other : samples) {
            if (cancel.load())
                return canceled();
            if (other.image.size() != image.size())
                continue;
            ++comparedPairs;
            int difference = 0, unionPixels = 0, coverageChanges = 0;
            for (int y = 0; y < image.height(); ++y) {
                const auto a = reinterpret_cast<const QRgb *>(image.constScanLine(y));
                const auto b = reinterpret_cast<const QRgb *>(other.image.constScanLine(y));
                for (int x = 0; x < image.width(); ++x) {
                    unionPixels += qAlpha(a[x]) || qAlpha(b[x]);
                    coverageChanges += bool(qAlpha(a[x])) != bool(qAlpha(b[x]));
                    difference += visibleDifference(a[x], b[x]);
                }
            }
            if (visible && unionPixels && difference <= 32 * unionPixels && 20 * coverageChanges <= unionPixels)
                finding("near_duplicate_texture", "Two sampled frames use nearly identical shapes and colours.",
                    {{"otherAssetId", other.asset}, {"otherPath", other.path}, {"otherSource", other.source},
                     {"meanDifference", difference / (4.0 * unionPixels)}},
                    "Compare the two textures at native size and distinguish their palettes or silhouettes if needed.");
        }
        if (visible)
            samples.append({asset, path, source, image});
        results.append(row);
    }
    return {{"assets", results}, {"diagnostics", diagnostics}, {"comparedPairs", comparedPairs},
            {"counts", QJsonObject{{"Warning", diagnostics.size()}}}};
}

QString diagnosticText(const QString &text) {
    static const QRegularExpression absolute(R"(([A-Za-z]:[\\/]|\\\\|(?:^|[\s"'(])/[^\s/]))");
    return text.contains(absolute) ? QString("Diagnostic contains a local path.") : text.left(400);
}
QString reference(const QJsonValue &value) {
    const auto ref = value.toString();
    static const QRegularExpression allowed("^(#?[a-z0-9_.-]+)(:[a-z0-9_./-]+|/[a-z0-9_./-]+)?$");
    return ref.size() <= 128 && !ref.contains("..") && allowed.match(ref).hasMatch() ? ref : QString{};
}
QJsonObject animation(const AnimationState &state) {
    QHash<QUuid, qsizetype> indices;
    for (qsizetype i = 0; i < qsizetype(state.frames.size()); ++i)
        indices.insert(state.frames[size_t(i)].id, i);
    QJsonArray timing;
    for (const auto &e : state.entries) {
        if (timing.size() == 256)
            break;
        timing.append(QJsonObject{{"index", qint64(indices.value(e.frame, -1))},
                                  {"ticks", e.ticks > 0 ? e.ticks : state.defaultTicks}});
    }
    return {{"frameCount", qint64(state.frames.size())}, {"entryCount", qint64(state.entries.size())},
            {"defaultTicks", state.defaultTicks}, {"interpolate", state.interpolate},
            {"timing", timing}, {"timingTruncated", state.entries.size() > 256}};
}
QJsonObject metadata(const Snapshot &s, Scope &scope, const QString &path, QIODevice *file,
                     QJsonArray &warnings) {
    const auto type = kind(path);
    if (type == "texture") {
        auto result = s.textures.value(path);
        if (result.isEmpty()) {
            QImageReader reader(file, "PNG");
            reader.setAutoDetectImageFormat(false);
            const auto size = reader.size();
            if (!size.isValid())
                warnings.append("Invalid PNG header.");
            else
                result = {{"width", size.width()}, {"height", size.height()}};
            if (file->seek(24)) {
                const auto header = file->read(2);
                if (size.isValid() && header.size() == 2) {
                    const int colorType = uchar(header[1]);
                    result["bitDepth"] = uchar(header[0]);
                    result["pngColorType"] = colorType;
                    result["alphaChannel"] = colorType == 4 || colorType == 6;
                }
            }
            result["source"] = "disk";
        }
        if (s.index.records.contains(path + ".mcmeta"))
            result["animationAssetId"] = assetIdentifier(s, path + ".mcmeta");
        if (s.animations.contains(path))
            result["liveAnimation"] = true;
        return result;
    }
    if (type == "animation") {
        const auto texture = path.chopped(7);
        auto result = s.animations.value(texture);
        if (result.isEmpty()) {
            const auto source = json(file);
            auto sheet = s.index.records.contains(texture) ? scope.open(texture) : nullptr;
            QImageReader reader(sheet.get(), "PNG");
            reader.setAutoDetectImageFormat(false);
            const auto size = reader.size();
            AnimationState state;
            QString error;
            if (!size.isValid() || size.width() > 4096 || size.height() > 4096 ||
                !parseAnimation(reader.read(), source, s.version, &state, &error))
                warnings.append(error.isEmpty() ? "Invalid metadata or unavailable spritesheet."
                                                : diagnosticText(error));
            else
                result = animation(state);
            result["source"] = "disk";
        }
        if (s.index.records.contains(texture))
            result["textureAssetId"] = assetIdentifier(s, texture);
        return result;
    }
    if (type == "model") {
        const bool live = s.models.contains(path);
        const auto source = live ? s.models.value(path) : json(file);
        if (source.isEmpty())
            warnings.append("Empty, oversized or invalid model JSON.");
        const auto parent = reference(source["parent"]);
        QJsonObject textures;
        const auto raw = source["textures"].toObject();
        for (auto it = raw.begin(); it != raw.end() && textures.size() < 64; ++it)
            if (!reference(it.key()).isEmpty() && !reference(it.value()).isEmpty())
                textures[it.key()] = reference(it.value());
        const auto elements = source["elements"].toArray();
        int faceCount = 0, explicitUv = 0;
        for (qsizetype i = 0; i < std::min<qsizetype>(elements.size(), 4096); ++i) {
            const auto faces = elements[i].toObject()["faces"].toObject();
            for (const auto &name : {"north", "south", "west", "east", "up", "down"}) {
                if (faces[name].isObject()) {
                    ++faceCount;
                    explicitUv += faces[name].toObject()["uv"].isArray();
                }
            }
        }
        QJsonArray display;
        const auto transforms = source["display"].toObject();
        for (const auto &name : {"thirdperson_righthand", "thirdperson_lefthand",
                                "firstperson_righthand", "firstperson_lefthand", "gui",
                                "head", "ground", "fixed"})
            if (transforms[name].isObject())
                display.append(name);
        return {{"source", live ? "live" : "disk"}, {"modelType", "minecraft_json"},
                {"parent", parent}, {"textures", textures}, {"texturesTruncated", raw.size() > 64},
                {"elementCount", elements.size()}, {"faceCount", faceCount},
                {"explicitUvFaceCount", explicitUv}, {"facesTruncated", elements.size() > 4096},
                {"displayContexts", display}};
    }
    return {};
}
QStringList targets(const Snapshot &s, const QJsonArray &ids, const std::atomic_bool &cancel) {
    if (ids.isEmpty())
        return {};
    if (auto cache = s.relationships) {
        if (!cache->identifierRecords.isSharedWith(s.index.records)) {
            QHash<QString, QString> identifiers;
            identifiers.reserve(s.index.files.size());
            for (const auto &path : s.index.files) {
                if (cancel.load())
                    return {};
                if (logicalAsset(path))
                    identifiers.insert(assetIdentifier(s, path), path);
            }
            cache->identifiers = std::move(identifiers);
            cache->identifierRecords = s.index.records;
        }
        QStringList result;
        for (const auto &id : ids)
            result.append(cache->identifiers.value(id.toString()));
        return result;
    }
    QSet<QString> remaining;
    for (const auto &id : ids)
        remaining.insert(id.toString());
    QHash<QString, QString> paths;
    for (const auto &path : s.index.files) {
        if (cancel.load() || remaining.isEmpty())
            break;
        if (!logicalAsset(path))
            continue;
        const auto id = assetIdentifier(s, path);
        if (remaining.remove(id))
            paths.insert(id, path);
    }
    QStringList result;
    for (const auto &id : ids)
        result.append(paths.value(id.toString()));
    return result;
}

QJsonObject context(const Snapshot &s, Scope &scope, const QJsonObject &args,
                    const QStringList &paths, const std::shared_ptr<std::atomic_bool> &cancel) {
    const auto available = [&](const QString &path) {
        return s.provisional.contains(path) ? provisionalAvailable(s, scope, path)
                                            : bool(scope.open(path));
    };
    for (const auto &path : paths)
        if (path.isEmpty() || !available(path))
            return toolError("asset_not_found", "A requested asset is unknown or unavailable.");

    auto cache = s.relationships;
    if (!cache)
        cache = std::make_shared<RelationshipCache>();
    const auto &diskRecords = s.provisional.isEmpty() ? s.index.records : s.diskRecords;
    if (!cache->library || cache->generation != s.generation || cache->version != s.version ||
        !cache->records.isSharedWith(diskRecords)) {
        auto library = std::make_shared<mc::Library>(s.version);
        auto diskIndex = s.index;
        diskIndex.records = diskRecords;
        for (const auto &path : s.provisional)
            diskIndex.files.removeOne(path);
        library->update(s.root, diskIndex, {}, cancel, [&](const QString &path) {
            return scope.open(path);
        });
        if (cancel->load())
            return canceled();
        cache->generation = s.generation;
        cache->version = s.version;
        cache->records = diskRecords;
        cache->library = std::move(library);
    }
    auto library = *cache->library;
    for (auto it = s.models.cbegin(); it != s.models.cend(); ++it) {
        if (!s.index.records.contains(it.key()) || !available(it.key()))
            continue;
        if (s.provisional.contains(it.key()))
            library.setProvisionalSource(it.key(), it.value());
        else
            library.previewSource(it.key(), it.value());
    }

    constexpr int nodeLimit = 64;
    constexpr int edgeLimit = 128;
    QList<QPair<QString, int>> queue;
    QSet<QString> seen;
    QHash<QString, bool> verified;
    auto enqueue = [&](const QString &path, int depth) {
        if (!seen.contains(path) && seen.size() < nodeLimit) {
            seen.insert(path);
            queue.append({path, depth});
        }
    };
    for (const auto &path : paths)
        enqueue(path, 0);
    QJsonArray assets, references, warnings;
    constexpr int adjacencyLimit = 256;
    QSet<QPair<QString, QString>> emitted;
    QMap<QString, QString> parents;
    const int depth = args["depth"].toInt(1);
    const auto filters = args["relationships"].toArray();
    auto allows = [&](const QString &type) { return filters.isEmpty() || filters.contains(type); };
    bool truncated = !library.diagnostics.isEmpty();
    auto safe = [&](const QString &path) {
        if (!verified.contains(path))
            verified.insert(path, s.index.records.contains(path) && available(path));
        return verified.value(path);
    };
    for (qsizetype i = 0; i < queue.size(); ++i) {
        if (cancel->load())
            return canceled();
        const auto [path, level] = queue[i];
        if (!safe(path))
            continue;
        auto summary = entry(s, path);
        summary["depth"] = level;
        const auto source = library.source(path);
        if (kind(path) == "model" && source.isEmpty() && warnings.size() < nodeLimit)
            warnings.append(QJsonObject{{"assetId", summary["assetId"]}, {"code", "model_source_unavailable"}});
        assets.append(summary);
        if (level == depth)
            continue;
        auto edge = [&](const QString &from, const QString &to, const QString &type, bool reverse) {
            if (!allows(type) || emitted.contains({from, to}) || cancel->load())
                return;
            if (references.size() >= edgeLimit) {
                truncated = true;
                return;
            }
            if (!safe(from))
                return;
            const bool present = s.index.records.contains(to);
            if (present && !safe(to)) {
                if (warnings.size() < nodeLimit)
                    warnings.append(QJsonObject{{"assetId", assetIdentifier(s, from)}, {"code", "unsafe_dependency"}});
                return;
            }
            emitted.insert({from, to});
            if (present && type == "parent")
                parents.insert(from, to);
            QJsonObject row{{"fromAssetId", assetIdentifier(s, from)}, {"type", type},
                            {"status", s.provisional.contains(to) ? "provisional" : present ? "indexed" : "missing_from_pack"}};
            if (present)
                row["toAssetId"] = assetIdentifier(s, to);
            else if (logicalAsset(to))
                row["targetPath"] = to;
            references.append(row);
            if (present) {
                const auto &next = reverse ? from : to;
                if (!seen.contains(next) && seen.size() == nodeLimit)
                    truncated = true;
                enqueue(next, level + 1);
            }
        };
        auto dependencies = library.dependencies(path);
        auto dependents = library.dependents(path, false);
        if (kind(path) == "texture") {
            if (s.index.records.contains(path + ".mcmeta"))
                edge(path, path + ".mcmeta", "animation", false);
            if (s.animations.contains(path)) {
                summary["liveAnimation"] = true;
                assets[assets.size() - 1] = summary;
            }
        } else if (kind(path) == "animation") {
            edge(path.chopped(7), path, "animation", true);
            if (!s.index.records.contains(path.chopped(7)) && warnings.size() < nodeLimit)
                warnings.append(QJsonObject{{"assetId", summary["assetId"]}, {"code", "missing_spritesheet"}});
        }
        int examined = 0;
        for (const auto &to : dependencies) {
            if (++examined > adjacencyLimit || references.size() >= edgeLimit || cancel->load()) {
                truncated = true;
                break;
            }
            edge(path, to, kind(to) == "texture" ? "texture" : kind(path) == "model" ? "parent" : "model", false);
        }
        examined = 0;
        for (const auto &from : dependents) {
            if (++examined > adjacencyLimit || references.size() >= edgeLimit || cancel->load()) {
                truncated = true;
                break;
            }
            edge(from, path, kind(path) == "texture" ? "texture" : kind(from) == "model" ? "parent" : "model", true);
        }
        if (kind(path) == "model") {
            const auto bindings = source["textures"].toObject();
            examined = 0;
            for (auto it = bindings.begin(); it != bindings.end(); ++it) {
                if (++examined > adjacencyLimit || references.size() >= edgeLimit || cancel->load()) {
                    truncated = true;
                    break;
                }
                const auto value = it->isObject() ? it->toObject()["sprite"] : *it;
                const auto ref = reference(value);
                const bool alias = ref.startsWith('#');
                if (!allows("alias"))
                    break;
                const bool literal = mc::Location::parse(ref).valid();
                QJsonObject row{{"fromAssetId", summary["assetId"]}, {"type", "alias"},
                                {"status", alias ? "alias" : literal ? "binding" : "invalid_reference"}};
                const auto name = reference(it.key());
                if (!name.isEmpty())
                    row["binding"] = name;
                if (alias)
                    row["reference"] = ref;
                else if (literal) {
                    const auto location = mc::Location::parse(ref);
                    const auto target = location.asset("textures");
                    if (!s.index.records.contains(target) || safe(target)) {
                        row["reference"] = ref;
                        row["namespace"] = location.nameSpace;
                    } else {
                        row["status"] = "unsafe_dependency";
                    }
                }
                references.append(row);
            }
            const auto parent = source["parent"];
            if (source.contains("parent") && !mc::Location::parse(parent.toString()).valid() &&
                allows("parent") && warnings.size() < nodeLimit)
                warnings.append(QJsonObject{{"assetId", summary["assetId"]}, {"code", "invalid_parent"}});
        }
    }
    QSet<QString> checkedParents;
    for (const auto &from : parents.keys()) {
        QSet<QString> chain;
        auto cursor = from;
        while (parents.contains(cursor) && !checkedParents.contains(cursor)) {
            if (chain.contains(cursor)) {
                if (warnings.size() < nodeLimit)
                    warnings.append(QJsonObject{{"assetId", assetIdentifier(s, cursor)}, {"code", "parent_cycle"}});
                break;
            }
            chain.insert(cursor);
            cursor = parents.value(cursor);
        }
        checkedParents.unite(chain);
    }
    return cancel->load() ? canceled() : QJsonObject{{"generation", s.generation},
        {"projectId", s.projectId}, {"assets", assets}, {"references", references},
        {"warnings", warnings}, {"truncated", truncated}};
}

}

QJsonObject summarizeAnimation(const AnimationState &state) { return animation(state); }

QJsonObject textureEditContext(const Document &doc) {
    QJsonValue bounds;
    if (doc.hasSelection()) {
        const auto area = ops::maskBounds(doc.selection());
        if (!area.isEmpty())
            bounds = QJsonObject{{"x", area.x()}, {"y", area.y()}, {"width", area.width()}, {"height", area.height()}};
    }
    return {{"width", doc.image.width()}, {"height", doc.image.height()}, {"animated", doc.animated()},
            {"activeFrame", doc.activeFrame().toString(QUuid::WithoutBraces)},
            {"activeLayer", doc.activeLayer().toString(QUuid::WithoutBraces)},
            {"selection", QJsonObject{{"present", doc.hasSelection()}, {"bounds", bounds}}}};
}

QJsonObject textureReference(const QImage &image, bool acceptsImages) {
    if (acceptsImages)
        if (const auto data = referencePng(image); !data.isEmpty())
            return {{"pngBase64", data}};
    if (image.isNull() || image.width() > 64 || image.height() > 64)
        return {};
    const auto result = encodePixels(image, image.rect(), std::atomic_bool{false});
    return result["encoding"] == "indexed" ? result["pixels"].toObject() : QJsonObject{};
}

QJsonObject inspect(const Snapshot &s, const QString &tool, const QJsonObject &args,
                    const std::shared_ptr<std::atomic_bool> &cancel) {
    if (cancel->load())
        return canceled();
    Scope scope(s.root, s.rootIdentity);
    if (scope.identity().isEmpty())
        return toolError("stale_project", "The authorized project directory changed or is unavailable.");
    if (s.index.files.size() > AssetLimit)
        return toolError("index_limit", "The project exceeds the 60,000-entry inspection budget.");
    if (tool == "nova.project.info") {
        auto file = s.index.records.contains("pack.mcmeta") ? scope.open("pack.mcmeta") : nullptr;
        const auto pack = json(file.get())["pack"].toObject();
        QSet<QString> namespaces;
        int count = 0;
        for (const auto &path : s.index.files) {
            if (cancel->load())
                return canceled();
            if (logicalAsset(path)) {
                ++count;
                const auto ns = s.index.records.value(path).nameSpace;
                if (!ns.isEmpty() && !namespaces.contains(ns) && namespaces.size() < 100 &&
                    scope.open(path))
                    namespaces.insert(ns);
            }
        }
        auto names = namespaces.values();
        names.sort();
        auto format = [&](const char *key, bool maximum) {
            const auto value = PackFormat::parse(pack[key], maximum);
            return value ? value->json() : QJsonValue();
        };
        QJsonObject result{{"projectId", s.projectId}, {"generation", s.generation},
                {"name", QFileInfo(s.root).fileName()}, {"minecraftVersion", s.version},
                {"packFormat", format("pack_format", false)}, {"minFormat", format("min_format", false)},
                {"maxFormat", format("max_format", true)}, {"assetCount", count},
                {"indexRevision", s.indexRevision},
                {"namespaces", QJsonArray::fromStringList(names)}, {"validationAvailable", true},
                {"styleNotes", s.styleNotes}, {"unsavedCount", s.unsavedCount}};
        const auto requested = args["textures"].toArray();
        if (!requested.isEmpty()) {
            QJsonArray textures, targets;
            QSet<QString> seen;
            for (const auto &item : requested) {
                if (cancel->load())
                    return canceled();
                const auto path = projectTexturePath(item.toString());
                if (path.isEmpty() || seen.contains(path))
                    return toolError("invalid_arguments", "Use each texture once as namespace:path or an assets/ texture path.",
                                     {{"pointer", QString("/textures/%1").arg(seen.size())}});
                seen.insert(path);
                QJsonObject row{{"path", path}};
                const bool available = s.index.records.contains(path) &&
                    (s.provisional.contains(path) ? provisionalAvailable(s, scope, path) : bool(scope.open(path)));
                if (!available || s.busyTextures.contains(path)) {
                    row["status"] = available ? "busy" : "unavailable";
                } else {
                    const auto id = assetIdentifier(s, path);
                    const auto revision = s.revisions.value(path, "current");
                    row["status"] = "ready";
                    row["assetId"] = id;
                    row["documentOpen"] = s.revisions.contains(path);
                    if (s.revisions.contains(path)) {
                        row["revision"] = revision;
                        row["texture"] = s.textures.value(path);
                    }
                    targets.append(QJsonObject{{"assetId", id}, {"expectedRevision", revision}});
                }
                textures.append(row);
            }
            result["textures"] = textures;
            // Never silently shorten the selection handed to adjust_bulk.
            if (targets.size() == requested.size())
                result["targets"] = targets;
        }
        return result;
    }
    if (args["generation"] != s.generation)
        return toolError("stale_project", "The project generation is no longer authorized.");
    if (tool == "nova.assets.list") {
        const auto category = args["category"].toString();
        const auto ns = args["namespace"].toString();
        const auto search = args["search"].toString();
        const int offset = args["offset"].toInt();
        const int limit = args["limit"].toInt(50);
        QJsonArray assets;
        int matched = 0;
        int examined = 0;
        bool more = false;
        for (const auto &path : s.index.files) {
            if (cancel->load())
                return canceled();
            if (!logicalAsset(path))
                continue;
            const auto &a = s.index.records.value(path);
            if ((!category.isEmpty() && category != a.category) ||
                (!ns.isEmpty() && ns != a.nameSpace) ||
                (!search.isEmpty() && !path.contains(search, Qt::CaseInsensitive)))
                continue;
            if (matched++ < offset)
                continue;
            if (examined == limit) {
                more = true;
                break;
            }
            ++examined;
            if (s.provisional.contains(path) ? provisionalAvailable(s, scope, path) : bool(scope.open(path))) {
                auto row = entry(s, path);
                if (s.provisional.contains(path))
                    row["provisional"] = true;
                assets.append(row);
            }
        }
        return {{"generation", s.generation}, {"assets", assets},
                {"nextOffset", more ? QJsonValue(offset + limit) : QJsonValue()}};
    }
    if (tool == "nova.pack.migrate_plan") {
        auto request = migrationRequest(s, scope, args, cancel);
        if (!request.error.isEmpty())
            return request.error;
        const auto plan = migrate::planMigration(s.root, request.options);
        return cancel->load() || plan.canceled ? canceled() : migrationPlanResult(s, plan);
    }
    if (tool == "nova.vanilla.list")
        return vanillaList(s, args, cancel);
    if (tool == "nova.vanilla.texture")
        return vanillaTexture(s, args);
    if (tool == "nova.texture.read" && args["assetId"].toString().startsWith("vanilla:"))
        return texturePixels(s, scope, {}, args, *cancel);
    if (tool == "nova.asset.relationships")
        return relationships(s, scope, args, cancel);
    if (tool == "nova.texture.analyze") {
        if (args.contains("assetId") == args.contains("assetIds"))
            return toolError("invalid_arguments", "Supply exactly one of assetId or assetIds.");
        const auto ids = args.contains("assetId") ? QJsonArray{args["assetId"]} : args["assetIds"].toArray();
        QSet<QString> unique;
        for (const auto &id : ids) {
            if (unique.contains(id.toString()))
                return toolError("invalid_arguments", "Use distinct asset IDs for texture analysis.");
            unique.insert(id.toString());
        }
        const auto paths = targets(s, ids, *cancel);
        return analyzeTextures(s, scope, ids, paths, *cancel);
    }
    const auto ids = args["assetIds"].toArray();
    const auto paths = targets(s, ids, *cancel);
    if (cancel->load())
        return canceled();
    if (tool == "nova.assets.context")
        return context(s, scope, args, paths, cancel);
    if (tool == "nova.assets.inspect_batch" || tool == "nova.workflow.prepare") {
        const bool prepare = tool == "nova.workflow.prepare";
        const auto types = args["types"].toArray();
        QJsonArray results;
        QHash<QString, QJsonObject> rows;
        for (qsizetype i = 0; i < ids.size(); ++i) {
            if (cancel->load())
                return canceled();
            const auto id = ids[i].toString();
            if (!rows.contains(id)) {
                const auto &path = paths[i];
                QJsonObject row;
                const bool provisional = s.provisional.contains(path);
                auto file = path.isEmpty() || provisional ? nullptr : scope.open(path);
                if (path.isEmpty())
                    row = toolError("asset_not_found", "The asset identifier is unknown or stale.");
                else if (!file && !provisionalAvailable(s, scope, path))
                    row = unsafe();
                else if (!types.isEmpty() && !types.contains(kind(path)))
                    row = toolError("invalid_asset_type", "The asset is excluded by the type filter.");
                else {
                    row = entry(s, path);
                    QJsonArray warnings;
                    if (!prepare && args["detail"].toString() != "summary")
                        row["metadata"] = metadata(s, scope, path, file.get(), warnings);
                    if (prepare) {
                        const auto revision = s.revisions.value(path);
                        row["documentOpen"] = !revision.isEmpty();
                        row["revision"] = revision.isEmpty() ? QJsonValue() : QJsonValue(revision);
                        if (!revision.isEmpty()) {
                            row["editTools"] = kind(path) == "model"
                                ? QJsonArray{"nova.model.edit", "nova.uv.edit"}
                                : QJsonArray{"nova.texture.edit", "nova.layer.edit", "nova.animation.edit"};
                        }
                    }
                    row["warnings"] = warnings;
                }
                row["assetId"] = id;
                rows.insert(id, row);
            }
            results.append(rows.value(id));
        }
        auto result = QJsonObject{{"generation", s.generation}, {"projectId", s.projectId}, {"results", results}};
        if (prepare) {
            result["constraints"] = QJsonObject{{"maxOperations", 8}, {"maxDocuments", 1},
                {"maxTextureDimension", 256}, {"maxTexturePixelBytes", 4 * 1024 * 1024},
                {"requiresOpenDocument", true}, {"requiresRevision", true},
                {"inspectionTool", "nova.edit.capabilities"}, {"validationTool", "nova.workflow.validate_changes"}};
        }
        return cancel->load() ? canceled() : result;
    }
    const auto requested = args["assetId"].toString();
    const auto path = requested.isEmpty() ? QString{} : resolveAssetPath(s, requested, cancel.get());
    if (cancel->load())
        return canceled();
    if (!requested.isEmpty() && path.isEmpty())
        return toolError("asset_not_found", "The asset identifier is unknown or stale.");
    if (tool == "nova.texture.read")
        return texturePixels(s, scope, path, args, *cancel);
    const bool changes = tool == "nova.workflow.validate_changes";
    if (changes || tool == "nova.pack.validate") {
        QStringList selected;
        QJsonArray revisions;
        if (changes) {
            for (qsizetype i = 0; i < paths.size(); ++i) {
                const auto &target = paths[i];
                if (target.isEmpty())
                    return toolError("asset_not_found", "A target asset identifier is unknown or stale.");
                if (s.provisional.contains(target)) {
                    if (!provisionalAvailable(s, scope, target))
                        return unsafe();
                    if (s.models.contains(target))
                        selected.append(target);
                } else {
                    if (!scope.open(target))
                        return unsafe();
                    selected.append(target);
                }
                if (args["scope"] == "animation_sidecars" && kind(target) == "texture" &&
                    s.index.records.contains(target + ".mcmeta"))
                    selected.append(target + ".mcmeta");
                const auto revision = s.revisions.value(target);
                revisions.append(QJsonObject{{"assetId", ids[i]},
                    {"revision", revision.isEmpty() ? QJsonValue() : QJsonValue(revision)}});
            }
            for (const auto &value : args["expectedRevisions"].toArray()) {
                const auto expected = value.toObject();
                qsizetype index = 0;
                while (index < ids.size() && ids[index] != expected["assetId"])
                    ++index;
                if (index == ids.size())
                    return toolError("invalid_arguments", "Expected revisions must refer to target assets.");
                if (expected["revision"] != s.revisions.value(paths[index]))
                    return toolError("revision_conflict", "A target document changed or is no longer open.");
            }
            selected.removeDuplicates();
        } else if (!path.isEmpty()) {
            selected.append(path);
        }
        Index editable;
        for (const auto &candidate : s.index.files) {
            if (cancel->load())
                return canceled();
            // Never-saved models are validated from their live source, like other open drafts.
            if (logicalAsset(candidate) && (!s.provisional.contains(candidate) ||
                ((changes || s.drafts.contains(candidate)) && s.models.contains(candidate) &&
                 provisionalAvailable(s, scope, candidate)))) {
                editable.files.append(candidate);
                editable.records.insert(candidate, s.index.records.value(candidate));
            }
        }
        mc::Library::AssetReader reader = [&](const QString &relative) {
            if (cancel->load() || !editable.records.contains(relative))
                return std::unique_ptr<QIODevice>{};
            if (s.provisional.contains(relative)) {
                auto buffer = std::make_unique<QBuffer>();
                buffer->setData(QJsonDocument(s.models.value(relative)).toJson(QJsonDocument::Compact));
                buffer->open(QIODevice::ReadOnly);
                return std::unique_ptr<QIODevice>(std::move(buffer));
            }
            return scope.open(relative);
        };
        if (!path.isEmpty() && !reader(path))
            return unsafe();
        mc::ValidationReport report;
        // nova.pack.validate resolves references through every allowed source (project, open drafts, the
        // configured resource stack, the verified texture cache); validate_changes keeps the project only.
        std::unique_ptr<SourceSet> sources;
        if (!changes) {
            sources = std::make_unique<SourceSet>(s, scope, cancel);
            if (sources->canceled() || cancel->load())
                return canceled();
        }
        if (!changes || !selected.isEmpty()) {
            mc::Library library(s.version);
            if (sources)
                library = sources->library();
            else
                library.update(s.root, editable, {}, cancel, reader);
            if (cancel->load())
                return canceled();
            QMap<QString, QJsonObject> models;
            for (auto it = s.models.begin(); it != s.models.end(); ++it)
                if (editable.records.contains(it.key()) && reader(it.key()))
                    models.insert(it.key(), it.value());
            report = mc::ValidationEngine().run(
                s.root, editable, std::move(library), selected,
                {}, cancel, {}, models, reader);
        }
        if (cancel->load() || report.canceled)
            return canceled();
        QStringList liveTargets;
        if (changes) {
            liveTargets = selected;
            for (const auto &target : paths)
                if (s.provisional.contains(target) && !liveTargets.contains(target)) {
                    liveTargets.append(target);
                    ++report.files;
                    ++report.inspected;
                }
        } else {
            // Open texture and animation drafts: their pixels and frames are checked live.
            for (auto it = s.animationDocuments.begin(); it != s.animationDocuments.end(); ++it)
                if (path.isEmpty() || it.key() == path)
                    liveTargets.append(it.key());
        }
        {
            liveTargets.removeDuplicates();
            for (const auto &target : liveTargets) {
                if (cancel->load())
                    return canceled();
                const auto doc = s.animationDocuments.value(target);
                if (!doc)
                    continue;
                QString error;
                const bool valid = doc->validateAnimation(doc->animationState(), &error);
                mc::Diagnostic diagnostic;
                diagnostic.file = target;
                const bool animated = doc->animated();
                diagnostic.field = animated ? "/animation" : "";
                diagnostic.code = animated
                    ? (valid ? "live_animation_checked" : "live_animation_invalid")
                    : (valid ? "live_texture_checked" : "live_texture_invalid");
                diagnostic.severity = valid ? mc::Severity::Information : mc::Severity::Error;
                diagnostic.message = valid ? (animated ? QString("Validated native frame structure and timing.")
                                                       : QString("Validated native texture layers.")) : error;
                report.diagnostics.append(diagnostic);
            }
        }
        QJsonArray diagnostics;
        QJsonObject counts;
        QHash<QString, QJsonValue> safeIds;
        auto safeId = [&](const QString &file) -> QJsonValue {
            if (!safeIds.contains(file))
                safeIds.insert(file, (s.provisional.contains(file) ||
                    (editable.records.contains(file) && scope.open(file)))
                    ? QJsonValue(assetIdentifier(s, file)) : QJsonValue());
            return safeIds.value(file);
        };
        const int limit = args["limit"].toInt(100);
        QJsonArray includedDrafts, unavailableDrafts;
        if (!changes) {
            for (auto it = s.drafts.begin(); it != s.drafts.end(); ++it)
                if ((path.isEmpty() || it.key() == path) && includedDrafts.size() < 64)
                    includedDrafts.append(QJsonObject{{"path", it.key()}, {"type", it->type},
                        {"revision", it->revision}, {"provisional", it->provisional}});
            for (auto it = s.unavailableDrafts.begin(); it != s.unavailableDrafts.end(); ++it) {
                if (!path.isEmpty() && it.key() != path)
                    continue;
                unavailableDrafts.append(QJsonObject{{"path", it.key()}, {"reason", it.value()}});
                mc::Diagnostic diagnostic;
                diagnostic.file = it.key();
                diagnostic.code = "draft_unavailable";
                diagnostic.severity = mc::Severity::Warning;
                diagnostic.message = "An open unsaved document could not be read for validation (" + it.value() +
                                     "). Only its saved file was checked; finish or save it, then validate again.";
                diagnostic.suggestion = "Ask the user to finish the current edit in Nova, then validate again.";
                report.diagnostics.append(diagnostic);
            }
        }
        // Phase 3: a stable rule per finding, evidence, and an honest severity when the data needed to
        // check a reference (vanilla models) is not available from any configured source.
        struct Classified {
            QString severity, rule, message, next;
            QJsonArray evidence;
        };
        auto classify = [&](const mc::Diagnostic &d) {
            Classified c{mc::severityName(d.severity), d.code, d.message, d.suggestion, {}};
            if (!sources)
                return c;
            QJsonArray affects;
            for (const auto &file : d.affected.first(std::min<qsizetype>(8, d.affected.size())))
                affects.append(file);
            if (!affects.isEmpty())
                c.evidence.append(QJsonObject{{"affects", affects}});
            static const QRegularExpression element("^Element \\d+: ");
            const auto text = QString(d.message).remove(element);
            QString id, kind;
            if (d.code == "model") {
                if (text.startsWith("Missing parent/model: ")) {
                    id = text.mid(22).trimmed();
                    kind = "model";
                    c.rule = "unresolved_parent";
                } else if (text.startsWith("Missing texture: ")) {
                    id = text.mid(17).trimmed();
                    kind = "texture";
                    c.rule = "missing_texture";
                } else if (text.startsWith("Cyclic or excessive parent chain")) {
                    c.rule = "parent_cycle_or_depth";
                } else if (text.startsWith("Missing texture variable"))
                    c.rule = "unresolved_texture_variable";
                else if (text.startsWith("Cyclic texture variable"))
                    c.rule = "texture_variable_cycle";
                else if (text.startsWith("unresolved face texture"))
                    c.rule = "unresolved_face_texture";
                else if (text.startsWith("invalid UV"))
                    c.rule = "invalid_uv";
                else if (text.startsWith("Invalid texture resource"))
                    c.rule = "invalid_texture_reference";
            } else if (d.code == "missing_model" && d.message.startsWith("Missing referenced model: ")) {
                id = mc::Location::fromAsset(d.message.mid(26).trimmed(), "models");
                kind = "model";
                c.rule = "unresolved_model";
            }
            const auto location = mc::Location::parse(id);
            if (location.valid()) {
                c.evidence.append(QJsonObject{{"reference", location.id()},
                    {"searched", QJsonArray{"open_draft", "project", "resource_stack"}},
                    {"vanillaModelSource", sources->vanillaModelSource()}});
                const auto &cache = sources->textureCache();
                if (kind == "texture" && sources->vanillaTexture(location.asset("textures"))) {
                    c.severity = "Information";
                    c.rule = "texture_in_vanilla_cache";
                    c.message = QString("Texture %1 is not in the project or resource stack; Nova's verified vanilla texture "
                                        "cache for Java %2 provides it.").arg(location.id(), s.version);
                    c.next = "No action needed unless the pack should replace this vanilla texture.";
                    c.evidence.append(QJsonObject{{"source", "vanilla_texture_cache"}, {"identity", cache.entry->identity}});
                } else if (kind == "texture" && location.nameSpace == "minecraft" && cache.status != "verified") {
                    c.severity = "Unsupported";
                    c.rule = "texture_source_unavailable";
                    c.message = QString("Texture %1 is not in the project or resource stack, and Nova's vanilla texture cache "
                                        "has no verified Java %2 entry (%3), so Nova cannot check it.")
                                    .arg(location.id(), s.version, cache.status);
                    c.next = "Ask the user to add the vanilla baseline for this version in Nova, then validate again.";
                } else if (kind == "model" && !sources->catalogComplete()) {
                    c.severity = "Unsupported";
                    c.rule = "model_catalog_incomplete";
                    c.message = QString("Model %1 was not found, but Nova's model catalog budget (8192 JSON files / 32 MiB) "
                                        "was exceeded, so the project and resource stack were read only in part; Nova "
                                        "cannot tell whether it exists.").arg(location.id());
                    c.next = "Reduce the resource stack in Models › Resource stack, then validate again.";
                } else if (kind == "model" && location.nameSpace == "minecraft" && !sources->vanillaModelSource()) {
                    c.severity = "Unsupported";
                    c.rule = c.rule == "unresolved_parent" ? "parent_source_unavailable" : "model_source_unavailable";
                    c.message = QString("Model %1 is not in the project or the configured resource stack. It is probably a "
                                        "vanilla model, but no verified vanilla resource source is configured for Java %2 and "
                                        "Nova's vanilla baseline is missing or holds textures only, so Nova cannot check it or "
                                        "the textures it inherits.").arg(location.id(), s.version);
                    c.next = "Ask the user to download or repair the vanilla baseline (Resources › Vanilla Baseline), which "
                             "adds vanilla models, or to add a verified vanilla resource source in Models › Resource stack; "
                             "otherwise treat this as unchecked, not as an error.";
                }
            }
            if (d.code == "pack_target" || d.code == "pack_format" || d.code == "missing_pack_metadata")
                for (const auto &v : gameVersions())
                    if (v.id == s.version)
                        c.evidence.append(QJsonObject{{"selectedVersion", s.version}, {"packFormat", v.format.json()},
                                                      {"source", "nova_version_registry"}});
            if (d.code == "animation" || d.code == "missing_spritesheet" || d.code == "animation_budget")
                c.evidence.append(QJsonObject{{"selectedVersion", s.version},
                                              {"source", "nova_animation_parser"}, {"texture", d.file.chopped(7)}});
            return c;
        };
        QJsonArray limitations;
        QJsonArray extra;
        if (sources) {
            extra = relationshipFindings(s, *sources, path, cancel, limitations);
            if (cancel->load())
                return canceled();
            if (!sources->vanillaModelSource())
                limitations.append(QString("No verified vanilla resource source is configured for Java %1: references to "
                    "vanilla models are reported as Unsupported (unchecked), not as errors. Nova's vanilla baseline is "
                    "missing or holds textures only; downloading or repairing it adds vanilla models.").arg(s.version));
            if (!sources->stackComplete())
                limitations.append("At least one configured resource-stack source is unavailable; see resource_stack_unavailable.");
            if (!supportedVersion(s.version))
                limitations.append(QString("Nova has no rules for Minecraft %1; version-specific checks were skipped.").arg(s.version));
        }
        qsizetype total = 0;
        // pack.validate findings carry evidence; keep the result inside the response limit (it is sent twice).
        qsizetype bytes = 0;
        auto fits = [&](const QJsonObject &finding) {
            if (!sources)
                return true;
            const auto size = QJsonDocument(finding).toJson(QJsonDocument::Compact).size();
            if (bytes + size > RelationshipBytes)
                return false;
            bytes += size;
            return true;
        };
        for (const auto &d : report.diagnostics) {
            const auto classified = classify(d);
            const auto &severity = classified.severity;
            counts[severity] = counts[severity].toInt() + 1;
            ++total;
            if (diagnostics.size() >= limit)
                continue;
            if (cancel->load())
                return canceled();
            QJsonObject diagnostic{{"severity", severity}, {"code", d.code},
                {"assetId", editable.records.contains(d.file) ? QJsonValue(assetIdentifier(s, d.file)) : QJsonValue()},
                {"message", diagnosticText(classified.message)}, {"field", d.field.left(256)}, {"line", d.line}};
            // Read-only callers see which findings nova.pack.fix can repair; the file path stays internal.
            if (d.fix.valid()) {
                auto fix = d.fix.json();
                fix.remove("file");
                diagnostic["autofix"] = fix;
            }
            if (sources) {
                diagnostic["rule"] = classified.rule;
                diagnostic["nextStep"] = diagnosticText(classified.next);
                diagnostic["evidence"] = classified.evidence;
            }
            if (!changes) {
                // Findings on an open model draft, and live checks, describe the unsaved document.
                const auto draft = s.drafts.constFind(d.file);
                const bool unavailable = d.code == "draft_unavailable";
                const bool live = unavailable || (draft != s.drafts.cend() &&
                    (draft->type == "model" || d.code.startsWith("live_")));
                diagnostic["source"] = live ? "open_draft" : "disk";
                diagnostic["path"] = unavailable || editable.records.contains(d.file) || draft != s.drafts.cend()
                    ? QJsonValue(d.file) : QJsonValue();
                if (live && draft != s.drafts.cend())
                    diagnostic["revision"] = draft->revision;
            }
            if (changes) {
                diagnostic["assetId"] = safeId(d.file);
                QJsonArray affected;
                for (const auto &file : d.affected.first(std::min<qsizetype>(8, d.affected.size()))) {
                    const auto id = safeId(file);
                    if (!id.isNull())
                        affected.append(id);
                }
                diagnostic["affectedAssetIds"] = affected;
            }
            if (fits(diagnostic))
                diagnostics.append(diagnostic);
        }
        for (const auto &value : extra) {
            auto finding = value.toObject();
            const auto severity = finding["severity"].toString();
            counts[severity] = counts[severity].toInt() + 1;
            ++total;
            if (diagnostics.size() >= limit)
                continue;
            const auto file = finding["path"].toString();
            finding["assetId"] = editable.records.contains(file) ? QJsonValue(assetIdentifier(s, file)) : QJsonValue();
            finding["message"] = diagnosticText(finding["message"].toString());
            finding["nextStep"] = diagnosticText(finding["nextStep"].toString());
            if (fits(finding))
                diagnostics.append(finding);
        }
        // Every finding is counted; `truncated` says that some were not listed (finding limit or response budget).
        QJsonObject result{{"generation", s.generation}, {"diagnostics", diagnostics}, {"counts", counts},
                {"files", report.files}, {"inspected", report.inspected},
                {"milliseconds", report.milliseconds},
                {"truncated", report.truncated || total > diagnostics.size()}};
        if (!changes) {
            result["drafts"] = QJsonObject{{"included", includedDrafts}, {"unavailable", unavailableDrafts},
                {"complete", unavailableDrafts.isEmpty()},
                {"sources", QJsonObject{{"disk", "saved project files"},
                    {"open_draft", "open unsaved documents: live model sources and native texture/animation checks"},
                    {"resource_stack", "the resource stack the user configured for this project and version"}}}};
            result["minecraftVersion"] = s.version;
            result["sources"] = sources->summary();
            result["limitations"] = limitations;
        }
        if (changes) {
            result["projectId"] = s.projectId;
            result["revisions"] = revisions;
            result["validationSources"] = QJsonObject{{"models", "live_when_open"},
                {"textures", "disk_headers_or_provisional_native_layers"}, {"animation_sidecars", "disk"},
                {"openAnimations", "native_frame_and_timing_checks"}};
        }
        return result;
    }
    const auto type = kind(path);
    const bool textureAnimation = tool == "nova.animation.inspect" && type == "texture";
    if (!textureAnimation && tool != "nova.asset.inspect" && tool != "nova." + type + ".inspect")
        return toolError("invalid_arguments", "The asset does not match the requested inspection type.");
    auto file = s.provisional.contains(path) ? nullptr : scope.open(path);
    if (!file && !(provisionalAvailable(s, scope, path) && (s.textures.contains(path) || s.models.contains(path))))
        return unsafe();
    auto result = entry(s, path);
    QJsonArray warnings;
    if (textureAnimation) {
        const auto meta = path + ".mcmeta";
        if (s.animations.contains(path)) {
            auto animation = s.animations.value(path);
            animation["textureAssetId"] = assetIdentifier(s, path);
            result["metadata"] = animation;
        } else if (auto sidecar = s.index.records.contains(meta) ? scope.open(meta) : nullptr) {
            result["metadata"] = metadata(s, scope, meta, sidecar.get(), warnings);
        } else {
            return toolError("asset_not_found", "The texture has no safely accessible animation.");
        }
    } else {
        result["metadata"] = metadata(s, scope, path, file.get(), warnings);
    }
    result["warnings"] = warnings;
    return cancel->load() ? canceled() : result;
}
}
