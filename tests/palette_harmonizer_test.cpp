// SPDX-License-Identifier: GPL-3.0-or-later
// Namespace palette harmonizer: hero palette extraction over visible pixels, alpha and transparent
// pixel preservation, strength and lightness blending, animated strips, the registry operation, the
// compact MCP texture command, and journaled batch application with a dry run.
#include "batch.h"
#include "imageops.h"
#include "palette_harmonizer.h"
#include "texture_edit.h"
#include <QJsonArray>
#include <QPainter>
#include <QTemporaryDir>
#include <QtTest>

using namespace nova;
using namespace nova::harmonize;

namespace {
QImage solid(int w, int h, QRgb color) {
    QImage image(w, h, QImage::Format_RGBA8888);
    image.fill(QColor::fromRgba(color));
    return image;
}
QRgb at(const QImage &image, int x, int y) { return ops::rgbaAt(image.constScanLine(y), x); }
QJsonArray colors(const std::vector<QRgb> &palette) {
    QJsonArray array;
    for (const auto c : palette)
        array.append(QColor::fromRgb(c).name());
    return array;
}
const QRgb Red = qRgb(200, 30, 30), Green = qRgb(40, 170, 60), Blue = qRgb(40, 60, 200);
} // namespace

class PaletteHarmonizerTest : public QObject {
    Q_OBJECT

    // 10 x 10: half red, three tenths green, a fifth blue, all opaque.
    static QImage hero() {
        QImage image = solid(10, 10, Red);
        for (int y = 0; y < 10; ++y)
            for (int x = 0; x < 10; ++x)
                ops::setRgbaAt(image.scanLine(y), x, y < 5 ? Red : y < 8 ? Green : Blue);
        return image;
    }

  private slots:
    void extractionFindsTheDominantColoursOfVisiblePixels() {
        auto image = hero();
        // Transparent and faint pixels carry other colours that must not count.
        image.fill(Qt::transparent);
        for (int y = 0; y < 10; ++y)
            for (int x = 0; x < 10; ++x)
                ops::setRgbaAt(image.scanLine(y), x, x < 8 ? (y < 5 ? Red : y < 8 ? Green : Blue) : qRgba(250, 250, 0, x == 8 ? 0 : 20));
        const auto palette = extractMasterPalette({image}, 3);
        QCOMPARE(palette.size(), size_t(3));
        // Sorted dark to light; each colour is exactly one of the hero colours (three colours, three centres).
        QVERIFY(std::find(palette.begin(), palette.end(), Red) != palette.end());
        QVERIFY(std::find(palette.begin(), palette.end(), Green) != palette.end());
        QVERIFY(std::find(palette.begin(), palette.end(), Blue) != palette.end());
        for (size_t i = 1; i < palette.size(); ++i)
            QVERIFY(ops::luma(palette[i - 1]) <= ops::luma(palette[i]));
        QCOMPARE(extractMasterPalette({image}, 3), palette); // deterministic
        QVERIFY(extractMasterPalette({solid(4, 4, qRgba(9, 9, 9, 0))}, 3).empty()); // nothing visible
        QVERIFY(extractMasterPalette({}, 3).empty());
    }
    void extractionClustersAGradientAndPoolsHeroes() {
        // Two noisy groups, dark blues and light oranges: two centres near the group means.
        QImage a(16, 16, QImage::Format_RGBA8888), b(16, 16, QImage::Format_RGBA8888);
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 16; ++x) {
                ops::setRgbaAt(a.scanLine(y), x, qRgb(20 + (x % 4), 30 + (y % 4), 120 + x % 5));
                ops::setRgbaAt(b.scanLine(y), x, qRgb(230 - (x % 4), 160 + (y % 3), 40 + x % 3));
            }
        const auto palette = extractMasterPalette({a, b}, 2);
        QCOMPARE(palette.size(), size_t(2));
        QVERIFY(qBlue(palette[0]) > 110 && qRed(palette[0]) < 40);
        QVERIFY(qRed(palette[1]) > 215 && qBlue(palette[1]) < 60);
        // One hero alone gives only its own cluster.
        const auto one = extractMasterPalette({a}, 1);
        QCOMPARE(one.size(), size_t(1));
        QVERIFY(qBlue(one[0]) > 110);
        // More colours requested than the hero has: every colour once.
        QCOMPARE(extractMasterPalette({hero()}, 12).size(), size_t(3));
        QCOMPARE(extractMasterPalette({hero()}, 1000).size(), size_t(3)); // clamped
    }

    void alphaAndTransparentPixelsAreNeverTouched() {
        QImage image(4, 1, QImage::Format_RGBA8888);
        ops::setRgbaAt(image.scanLine(0), 0, qRgba(10, 20, 30, 0));    // hidden colour under full transparency
        ops::setRgbaAt(image.scanLine(0), 1, qRgba(200, 40, 40, 64));
        ops::setRgbaAt(image.scanLine(0), 2, qRgba(190, 50, 50, 128));
        ops::setRgbaAt(image.scanLine(0), 3, qRgba(60, 60, 180, 255));
        Settings settings;
        settings.palette = {qRgb(0, 128, 0)};
        settings.strength = 100;
        settings.luminance = 0;
        const auto out = apply(image, settings);
        QCOMPARE(out.size(), image.size());
        QCOMPARE(at(out, 0, 0), qRgba(10, 20, 30, 0)); // byte for byte, even the hidden RGB
        for (int x = 1; x < 4; ++x) {
            QCOMPARE(qAlpha(at(out, x, 0)), qAlpha(at(image, x, 0)));
            QCOMPARE(qRgb(qRed(at(out, x, 0)), qGreen(at(out, x, 0)), qBlue(at(out, x, 0))), qRgb(0, 128, 0));
        }
    }
    void strengthBlendsBetweenTheOriginalAndThePalette() {
        const auto source = qRgb(200, 100, 50);
        const auto image = solid(2, 2, source);
        Settings settings;
        settings.palette = {qRgb(0, 0, 255)};
        settings.luminance = 0;
        settings.strength = 0;
        QCOMPARE(at(apply(image, settings), 0, 0), source); // 0 changes nothing
        settings.strength = 100;
        QCOMPARE(at(apply(image, settings), 1, 1), qRgb(0, 0, 255)); // 100 lands on the palette
        settings.strength = 50;
        const auto half = at(apply(image, settings), 0, 1);
        QVERIFY(std::abs(qRed(half) - 100) <= 1);
        QVERIFY(std::abs(qGreen(half) - 50) <= 1);
        QVERIFY(std::abs(qBlue(half) - 152) <= 1);
        // The more strength, the closer to the palette colour.
        int previous = 1 << 20;
        for (int strength = 0; strength <= 100; strength += 25) {
            settings.strength = strength;
            const auto c = at(apply(image, settings), 0, 0);
            const int d = std::abs(qRed(c)) + std::abs(qGreen(c)) + std::abs(qBlue(c) - 255);
            QVERIFY(d <= previous);
            previous = d;
        }
    }
    void luminancePreservationKeepsShading() {
        // A light and a dark pixel of one hue map to the same palette colour; lightness stays apart.
        QImage image(2, 1, QImage::Format_RGBA8888);
        ops::setRgbaAt(image.scanLine(0), 0, qRgb(230, 120, 120));
        ops::setRgbaAt(image.scanLine(0), 1, qRgb(90, 30, 30));
        Settings settings;
        settings.palette = {qRgb(40, 140, 60)};
        settings.strength = 100;
        settings.luminance = 100;
        const auto kept = apply(image, settings);
        QVERIFY(ops::luma(at(kept, 0, 0)) > ops::luma(at(kept, 1, 0)) + 40); // shading survives
        QVERIFY(qGreen(at(kept, 0, 0)) > qRed(at(kept, 0, 0)));              // and the hue moved to green
        settings.luminance = 0; // palette lightness only: the shading is flattened
        const auto flat = apply(image, settings);
        QCOMPARE(at(flat, 0, 0), qRgb(40, 140, 60));
        QCOMPARE(at(flat, 1, 0), qRgb(40, 140, 60));
    }
    void animatedStripsKeepTheirLayoutAndEveryFrameIsTreatedAlike() {
        // A 16 x 48 strip: the same artwork in three frames, with a different transparent corner each.
        QImage strip(16, 48, QImage::Format_RGBA8888);
        strip.fill(Qt::transparent);
        for (int frame = 0; frame < 3; ++frame)
            for (int y = 0; y < 16; ++y)
                for (int x = 0; x < 16; ++x)
                    if (!(x < 2 && y < 2 + frame))
                        ops::setRgbaAt(strip.scanLine(frame * 16 + y), x, (x + y) % 3 ? Red : Green);
        Settings settings;
        settings.palette = {qRgb(30, 90, 140), qRgb(200, 180, 60)};
        const auto out = apply(strip, settings);
        QCOMPARE(out.size(), strip.size());
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 16; ++x) {
                QCOMPARE(qAlpha(at(out, x, y)), qAlpha(at(strip, x, y)));
                if (qAlpha(at(strip, x, y)) && !(x < 2 && y < 2))
                    for (int frame = 1; frame < 3; ++frame)
                        if (qAlpha(at(strip, x, y + frame * 16)))
                            QCOMPARE(at(out, x, y + frame * 16), at(out, x, y));
            }
        // Nothing but the pixel's own colour decides its result.
        QCOMPARE(apply(strip, settings), out);
    }
    void invalidSettingsAndCancellation() {
        Settings settings;
        QVERIFY(!settings.valid());
        QVERIFY(apply(solid(2, 2, Red), settings).isNull());
        settings.palette.assign(65, Red);
        QVERIFY(!settings.valid());
        settings.palette = {Green};
        std::atomic_bool cancel{true};
        QVERIFY(apply(solid(2, 2, Red), settings, &cancel).isNull());
        QCOMPARE(paletteText({qRgb(1, 2, 3)}), QString("#FF010203"));
    }

    void theRegistryOperationMatchesTheEngine() {
        const auto source = hero();
        Settings settings;
        settings.palette = extractMasterPalette({solid(4, 4, qRgb(20, 100, 120))}, 2);
        settings.strength = 70;
        settings.luminance = 60;
        ops::Spec spec{"harmonize_palette", {{"palette", paletteText(settings.palette)}, {"strength", 70}, {"preserve_luminance", 60}}};
        QString error;
        QVERIFY2(ops::validate(spec, &error), qPrintable(error));
        const auto result = ops::run(spec, source);
        QVERIFY2(result.ok(), qPrintable(result.error));
        QCOMPARE(result.image, apply(source, settings));
        // The operation is visible to every consumer of the registry (dialogs, batches, presets).
        QVERIFY(ops::find("harmonize_palette"));
        ops::Spec bad{"harmonize_palette", {{"palette", "#FF102030"}, {"strength", 101}}};
        QVERIFY(!ops::validate(bad, &error));
        ops::Spec empty{"harmonize_palette", {{"palette", ""}}};
        QVERIFY(ops::validate(empty, &error));
        QVERIFY(!ops::run(empty, source).ok()); // no palette and no active palette
        // A selection mask limits the effect.
        QImage mask = ops::emptyMask(source.size());
        mask = ops::combine(mask, ops::rectMask(source.size(), QRect(0, 0, 10, 2)), ops::Combine::Replace);
        ops::Context context;
        context.mask = &mask;
        const auto masked = ops::run(spec, source, context);
        QVERIFY(masked.ok());
        QCOMPARE(at(masked.image, 0, 9), at(source, 0, 9));
        QVERIFY(at(masked.image, 0, 0) != at(source, 0, 0));
    }
    void theCompactTextureCommandHarmonizesARegion() {
        const auto layer = hero();
        const QJsonObject args{{"command", "harmonize_palette"}, {"palette", QJsonArray{"#2080C0"}},
                               {"strength", 100}, {"preserve_luminance", 0},
                               {"region", QJsonObject{{"x", 0}, {"y", 5}, {"width", 10}, {"height", 5}}}};
        QVERIFY(texture::compactCommand("harmonize_palette"));
        QVERIFY(texture::validate("harmonize_palette", args, layer.size()).ok());
        QCOMPARE(texture::region("harmonize_palette", args, layer.size()), QRect(0, 5, 10, 5));
        QImage out;
        const auto failure = texture::apply("harmonize_palette", args, layer, {}, &out);
        QVERIFY2(failure.ok(), qPrintable(failure.message));
        QCOMPARE(at(out, 3, 0), at(layer, 3, 0));        // outside the region
        QCOMPARE(at(out, 3, 6), qRgb(0x20, 0x80, 0xC0)); // inside
        auto bad = args;
        bad["palette"] = QJsonArray{"blue"};
        QCOMPARE(texture::validate("harmonize_palette", bad, layer.size()).pointer, QString("/palette/0"));
        bad = args;
        bad["strength"] = 101;
        QCOMPARE(texture::validate("harmonize_palette", bad, layer.size()).pointer, QString("/strength"));
        bad = args;
        bad.remove("palette");
        QVERIFY(!texture::validate("harmonize_palette", bad, layer.size()).ok());
    }

    void aBatchRunsADryRunThenHarmonizesWithBackups() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto pack = dir.path() + "/pack", backups = dir.path() + "/backups";
        QVERIFY(QDir().mkpath(pack + "/assets/nova/textures/block"));
        QStringList files{"assets/nova/textures/block/a.png", "assets/nova/textures/block/b.png"};
        QMap<QString, QImage> originals;
        for (int i = 0; i < files.size(); ++i) {
            auto image = hero();
            ops::setRgbaAt(image.scanLine(0), 0, qRgba(1, 2, 3, 0)); // a transparent pixel
            ops::setRgbaAt(image.scanLine(0), 1, qRgba(180, 40, 40, 90));
            QVERIFY(image.save(pack + '/' + files[i]));
            originals.insert(files[i], QImage(pack + '/' + files[i]).convertToFormat(QImage::Format_RGBA8888));
        }
        Settings settings;
        settings.palette = {qRgb(30, 90, 140), qRgb(200, 180, 60)};
        batch::Pipeline pipeline;
        pipeline.name = "Harmonize";
        pipeline.steps.push_back({"harmonize_palette", {{"palette", paletteText(settings.palette)}, {"strength", 100},
                                                        {"preserve_luminance", 80}}});
        batch::Output output;
        output.inPlace = true;
        output.backupDirectory = backups;
        auto plan = batch::plan(pipeline, pack, files, output);
        QCOMPARE(plan.ready, 2); // a dry run reads headers only
        for (const auto &file : files)
            QCOMPARE(QImage(pack + '/' + file).convertToFormat(QImage::Format_RGBA8888), originals[file]);
        QVERIFY(!QFileInfo::exists(backups));

        const auto report = batch::execute(pipeline, plan, output, {}, nullptr);
        QCOMPARE(report.done, 2);
        QVERIFY(!report.manifest.isEmpty());
        for (const auto &file : files) {
            const QImage after = QImage(pack + '/' + file).convertToFormat(QImage::Format_RGBA8888);
            settings.luminance = 80;
            QCOMPARE(after, apply(originals[file], settings));
            QCOMPARE(at(after, 0, 0), qRgba(1, 2, 3, 0));  // transparent pixel untouched
            QCOMPARE(qAlpha(at(after, 1, 0)), 90);         // partial alpha kept
            // The original is backed up outside the pack, so the run can be undone by copying it back.
            QCOMPARE(QImage(backups + '/' + file).convertToFormat(QImage::Format_RGBA8888), originals[file]);
        }
        // Pack-relative backups are refused: a backup inside the pack would become pack content.
        batch::Output inside = output;
        inside.backupDirectory = pack + "/backup";
        QCOMPARE(batch::plan(pipeline, pack, files, inside).invalid, 2);
    }
};
QTEST_MAIN(PaletteHarmonizerTest)
#include "palette_harmonizer_test.moc"
