// SPDX-License-Identifier: GPL-3.0-or-later
#include "minecraft_animation.h"
#include <QBuffer>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <cmath>
#include <cstring>

namespace nova {
namespace {
bool fail(QString *error, const QString &text) { if (error) *error = text; return false; }
bool integer(const QJsonValue &value, int minimum, int *out) {
    if (!value.isDouble() || value.toDouble() < minimum || value.toDouble() > INT_MAX ||
        std::floor(value.toDouble()) != value.toDouble()) return false;
    *out = int(value.toDouble());
    return true;
}
}
bool supportedAnimationTarget(const QString &target) {
    return target == "1.21.11" || target == "26.1" || target == "26.3";
}
QImage decodeMinecraftSheet(QByteArray bytes, QString *error) {
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer, "PNG");
    const auto size = reader.size();
    if (size.isEmpty() || size.width() > 32768 || size.height() > 32768 ||
        qint64(size.width()) * size.height() * 4 > Document::PixelLimit) {
        fail(error, "Spritesheet exceeds decoded image limits");
        return {};
    }
    auto image = reader.read();
    if (image.isNull())
        fail(error, "Spritesheet is not a readable PNG");
    return image.convertToFormat(QImage::Format_RGBA8888);
}
QSize minecraftFrameSize(QSize sheet, const QJsonObject &animation, QString *error) {
    auto reject = [&](const QString &message) -> QSize {
        fail(error, message);
        return {};
    };
    int width = 0, height = 0;
    if (animation.contains("width") && !integer(animation["width"], 1, &width))
        return reject("width must be a positive integer");
    if (animation.contains("height") && !integer(animation["height"], 1, &height))
        return reject("height must be a positive integer");
    // Java calculateFrameSize: a single specified dimension leaves the other at sheet size.
    if (!width && !height)
        width = height = std::min(sheet.width(), sheet.height());
    else {
        if (!width)
            width = sheet.width();
        if (!height)
            height = sheet.height();
    }
    if (sheet.isEmpty() || width > Document::MaxDimension || height > Document::MaxDimension ||
        sheet.width() % width || sheet.height() % height)
        return reject("Spritesheet must divide into exact bounded frame cells");
    return {width, height};
}
bool parseAnimation(const QImage &sheet, const QJsonObject &metadata, const QString &target,
                    AnimationState *out, QString *error, const AnimationLimits &limits) {
    if (!supportedAnimationTarget(target)) return fail(error, "Unverified Minecraft target; supported profiles: 1.21.11, 26.1, 26.3");
    if (sheet.isNull() || sheet.sizeInBytes() > limits.decodedBytes || !metadata["animation"].isObject())
        return fail(error, "A bounded PNG and an animation object are required");
    const auto object = metadata["animation"].toObject();
    const auto frameSize = minecraftFrameSize(sheet.size(), object, error);
    if (frameSize.isEmpty())
        return false;
    const int width = frameSize.width(), height = frameSize.height();
    const qint64 columns = sheet.width() / width, rows = sheet.height() / height, count = columns * rows;
    if (count < 1 || count > limits.sourceFrames || qint64(width) * height * 4 * (count + 1) > limits.decodedBytes)
        return fail(error, "Spritesheet exceeds frame or decoded-memory limits");
    AnimationState state;
    state.enabled = true;
    state.target = target;
    for (int i = 0; i < count; ++i) {
        SourceFrame frame;
        frame.name = QString("Frame %1").arg(i + 1);
        RasterLayer layer;
        layer.id = QUuid::createUuid();
        layer.name = "Background";
        layer.pixels = sheet.copy((i % columns) * width, (i / columns) * height, width, height)
                           .convertToFormat(QImage::Format_RGBA8888);
        if (layer.pixels.isNull()) return fail(error, "Frame allocation failed");
        frame.activeLayer = layer.id;
        frame.layers.push_back(std::move(layer));
        state.frames.push_back(std::move(frame));
    }
    if (!applyAnimationMetadata(state, sheet.size(), metadata, error, limits))
        return false;
    state.active = state.entries.front().frame;
    *out = std::move(state);
    return true;
}
bool applyAnimationMetadata(AnimationState &state, QSize sheet, const QJsonObject &metadata, QString *error,
                            const AnimationLimits &limits) {
    if (!metadata["animation"].isObject())
        return fail(error, "Add an animation object to the metadata.");
    const auto object = metadata["animation"].toObject();
    const auto size = minecraftFrameSize(sheet, object, error);
    if (size.isEmpty())
        return false;
    const auto count = int(state.frames.size());
    if (count < 1 || count > limits.sourceFrames || state.frames.front().layers.empty() ||
        size != state.frames.front().layers.front().pixels.size() ||
        qint64(sheet.width() / size.width()) * (sheet.height() / size.height()) != count)
        return fail(error, "Metadata dimensions must match the editable frames. Use image operations to resize them.");
    int ticks = 1;
    if (object.contains("frametime") && !integer(object["frametime"], 1, &ticks))
        return fail(error, "frametime must be a positive integer");
    if (object.contains("interpolate") && !object["interpolate"].isBool())
        return fail(error, "interpolate must be a boolean");
    std::vector<PlaybackEntry> entries;
    if (object.contains("frames")) {
        if (!object["frames"].isArray() || object["frames"].toArray().isEmpty() ||
            object["frames"].toArray().size() > limits.playbackEntries)
            return fail(error, "frames must be a nonempty bounded array");
        for (const auto &entry : object["frames"].toArray()) {
            int index = -1, duration = 0;
            if (entry.isObject()) {
                const auto item = entry.toObject();
                for (auto key = item.begin(); key != item.end(); ++key)
                    if (key.key() != "index" && key.key() != "time")
                        return fail(error, "Unknown playback-entry fields cannot be safely remapped");
                if (!integer(item["index"], 0, &index) ||
                    (item.contains("time") && !integer(item["time"], 1, &duration)))
                    return fail(error, "Frame objects require a nonnegative index and positive time");
            } else if (!integer(entry, 0, &index)) return fail(error, "Frame index must be a nonnegative integer");
            if (index >= count)
                return fail(error, QString("Playback entry %1 uses frame index %2. Use an index from 0 to %3.")
                                       .arg(entries.size() + 1).arg(index).arg(count - 1));
            entries.push_back({state.frames[size_t(index)].id, duration});
        }
    } else for (const auto &frame : state.frames) entries.push_back({frame.id, 0});
    state.entries = std::move(entries);
    state.defaultTicks = ticks;
    state.interpolate = object["interpolate"].toBool();
    state.metadata = metadata;
    return true;
}
bool Document::importAnimation(const QImage &sheet, const QJsonObject &metadata,
                                const QString &target, QString *error) {
    AnimationState state;
    if (!parseAnimation(sheet, metadata, target, &state, error, animationLimits)) return false;
    return replaceAnimation(state, "Replace with Imported Animation", error);
}
std::shared_ptr<Document> openMinecraftAnimation(const QString &path, const QString &target, QString *error) {
    const auto pngBefore = Revision::read(path), metaBefore = Revision::read(path + ".mcmeta");
    QFile metadata(path + ".mcmeta");
    if (!metaBefore.exists || !metaBefore.readable || metaBefore.size > 512 * 1024 || !metadata.open(QIODevice::ReadOnly)) {
        fail(error, "Animation metadata is missing, unreadable or exceeds 512 KiB"); return {};
    }
    QJsonParseError parse;
    auto json = QJsonDocument::fromJson(metadata.readAll(), &parse);
    if (parse.error != QJsonParseError::NoError || !json.isObject()) { fail(error, "Invalid animation JSON: " + parse.errorString()); return {}; }
    const auto sheet = decodeMinecraftSheet(readFileBytes(path, 256LL * 1024 * 1024), error);
    if (sheet.isNull())
        return {};
    auto doc = std::make_shared<Document>(path, QImage(1, 1, QImage::Format_RGBA8888));
    if (!doc->importAnimation(sheet, json.object(), target, error)) return {};
    if (!pngBefore.sameContent(Revision::read(path)) || !metaBefore.sameContent(Revision::read(path + ".mcmeta"))) {
        fail(error, "Animation changed during import"); return {};
    }
    doc->acceptAnimationExport(pngBefore, metaBefore);
    // The imported state matches the on-disk pair exactly; record it as the
    // pristine baseline so an untouched animation is not "unsaved" (the undo
    // step stays available, and real edits still diverge from this cursor).
    doc->markOpenedBaseline();
    return doc;
}
AnimationExport planAnimationExport(const Document &document, int columns, const QString &requested, QString *error) {
    AnimationExport result;
    auto state = document.animationState();
    const auto target = requested.isEmpty() ? state.target : requested;
    if (!document.animated() || !document.validateAnimation(state, error)) return result;
    if (!supportedAnimationTarget(target)) { fail(error, "Target version has no verified animation profile"); return result; }
    if (columns < 1 || columns > int(state.frames.size())) { fail(error, "Invalid spritesheet column count"); return result; }
    const int rows = (int(state.frames.size()) + columns - 1) / columns;
    const auto size = document.image.size();
    const qint64 width = qint64(size.width()) * columns, height = qint64(size.height()) * rows;
    if (width > 32768 || height > 32768 || width * height * 4 > document.frameLimits().decodedBytes) {
        fail(error, "Export spritesheet exceeds dimension or pixel limits"); return result;
    }
    result.sheet = QImage(int(width), int(height), QImage::Format_RGBA8888);
    if (result.sheet.isNull()) { fail(error, "Spritesheet allocation failed"); return {}; }
    result.sheet.fill(Qt::transparent);
    for (int i = 0; i < int(state.frames.size()); ++i) {
        const auto &frame = state.frames[size_t(i)];
        auto pixels = document.frameComposite(frame.id);
        for (int y = 0; y < size.height(); ++y)
            std::memcpy(result.sheet.scanLine((i / columns) * size.height() + y) + (i % columns) * size.width() * 4,
                        pixels.constScanLine(y), size_t(size.width()) * 4);
    }
    result.metadata = minecraftAnimationMetadata(state, size, &result.diagnostics);
    result.mcmeta = QJsonDocument(result.metadata).toJson(QJsonDocument::Indented);
    QBuffer buffer(&result.png);
    buffer.open(QIODevice::WriteOnly);
    if (!result.sheet.save(&buffer, "PNG") || result.png.size() > document.frameLimits().serializedBytes) {
        fail(error, "PNG encoding exceeded the export budget"); return {};
    }
    result.diagnostics.append("Format profile: Java " + target + "; runtime animation depends on the target atlas and asset type.");
    return result;
}
QJsonObject minecraftAnimationMetadata(const AnimationState &state, QSize size, QStringList *diagnostics) {
    QHash<QUuid, int> indices;
    for (int i = 0; i < int(state.frames.size()); ++i)
        indices.insert(state.frames[size_t(i)].id, i);
    QJsonArray entries;
    for (const auto &entry : state.entries) {
        if (entry.ticks) entries.append(QJsonObject{{"index", indices[entry.frame]}, {"time", entry.ticks}});
        else entries.append(indices[entry.frame]);
    }
    auto metadata = state.metadata;
    auto animation = metadata["animation"].toObject();
    for (auto key = animation.begin(); key != animation.end(); ++key)
        if (diagnostics && !QStringList{"width", "height", "frames", "frametime", "interpolate"}.contains(key.key()))
            diagnostics->append("Preserved unrecognized animation field: " + key.key());
    animation["width"] = size.width();
    animation["height"] = size.height();
    animation["frametime"] = state.defaultTicks;
    animation["interpolate"] = state.interpolate;
    animation["frames"] = entries;
    metadata["animation"] = animation;
    return metadata;
}
QImage interpolateFrames(const QImage &from, const QImage &to, double fraction) {
    if (from.size() != to.size() || from.format() != QImage::Format_RGBA8888 || to.format() != from.format()) return from;
    QImage result(from.size(), from.format());
    const double weight = std::clamp(fraction, 0.0, 1.0);
    for (int y = 0; y < from.height(); ++y) {
        auto a = from.constScanLine(y), b = to.constScanLine(y);
        auto p = result.scanLine(y);
        for (int x = 0; x < from.width(); ++x) {
            for (int c = 0; c < 4; ++c)
                p[x * 4 + c] = uchar(std::lround(a[x * 4 + c] * (1 - weight) + b[x * 4 + c] * weight));
        }
    }
    return result;
}
} // namespace nova
