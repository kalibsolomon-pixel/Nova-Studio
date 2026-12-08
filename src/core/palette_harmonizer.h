// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Namespace palette harmonizer: extracts one cohesive master palette from hero textures and pulls
// other textures toward it. Everything is deterministic integer-in, integer-out on straight-alpha
// RGBA8888: alpha and fully transparent pixels are never touched, the colour of a pixel depends only on
// its own colour (so every frame of an animated strip is treated identically), and the result of a
// run depends on nothing but its inputs.
#include <QHash>
#include <QImage>
#include <QRgb>
#include <atomic>
#include <vector>

namespace nova::harmonize {
constexpr int MaxPaletteColors = 64;

// The `colors` dominant colours of the visible pixels (alpha >= minAlpha) of every hero image,
// weighted by how many pixels use each colour: seeded from the most frequent colours, refined by
// k-means in CIE Lab. Sorted dark to light, opaque. Fewer colours come back when the heroes use fewer.
std::vector<QRgb> extractMasterPalette(const std::vector<QImage> &heroes, int colors = 12, int minAlpha = 128);

struct Settings {
    std::vector<QRgb> palette; // 1..MaxPaletteColors; alpha is ignored
    int strength = 100;        // 0..100: how far each colour moves to its palette colour
    int luminance = 80;        // 0..100: how much of a pixel's own lightness is kept (100 keeps all shading)
    bool valid() const { return !palette.empty() && int(palette.size()) <= MaxPaletteColors; }
};

struct Lab { // CIE L*a*b* (D65)
    float l = 0, a = 0, b = 0;
};
// Maps colours one at a time. Not thread-safe (it memoizes); make one per thread.
class Mapper {
  public:
    explicit Mapper(const Settings &settings);
    // alpha 0 returns the input unchanged; otherwise only RGB changes and the alpha is kept.
    QRgb map(QRgb color);
  private:
    Settings settings;
    std::vector<Lab> labs;
    QHash<quint32, QRgb> memo; // by 0xRRGGBB: textures reuse few colours
    QRgb compute(QRgb color) const;
};

// Harmonizes a whole image. `cancel` is checked per row; a canceled run returns a null image.
QImage apply(const QImage &source, const Settings &settings, const std::atomic_bool *cancel = nullptr);
// "#AARRGGBB,#AARRGGBB,..." as the operation registry stores palettes, and back.
QString paletteText(const std::vector<QRgb> &palette);
} // namespace nova::harmonize
