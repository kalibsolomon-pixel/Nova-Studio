// SPDX-License-Identifier: GPL-3.0-or-later
#include "palette_harmonizer.h"
#include "imageops.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace nova::harmonize {
namespace {
const float Xn = 0.95047f, Yn = 1.0f, Zn = 1.08883f; // D65 white

float toLinear(int channel) {
    static const auto table = [] {
        std::array<float, 256> values{};
        for (int i = 0; i < 256; ++i) {
            const double c = i / 255.0;
            values[size_t(i)] = float(c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4));
        }
        return values;
    }();
    return table[size_t(channel)];
}
float encode(float linear) {
    const float c = std::clamp(linear, 0.0f, 1.0f);
    return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
}
float forward(float t) { return t > 0.008856f ? std::cbrt(t) : 7.787f * t + 16.0f / 116.0f; }
float inverse(float t) { return t * t * t > 0.008856f ? t * t * t : (t - 16.0f / 116.0f) / 7.787f; }
Lab toLab(QRgb c) {
    const float r = toLinear(qRed(c)), g = toLinear(qGreen(c)), b = toLinear(qBlue(c));
    const float x = (0.4124564f * r + 0.3575761f * g + 0.1804375f * b) / Xn;
    const float y = (0.2126729f * r + 0.7151522f * g + 0.0721750f * b) / Yn;
    const float z = (0.0193339f * r + 0.1191920f * g + 0.9503041f * b) / Zn;
    const float fx = forward(x), fy = forward(y), fz = forward(z);
    return {116.0f * fy - 16.0f, 500.0f * (fx - fy), 200.0f * (fy - fz)};
}
QRgb fromLab(const Lab &lab) {
    const float fy = (lab.l + 16.0f) / 116.0f, fx = fy + lab.a / 500.0f, fz = fy - lab.b / 200.0f;
    const float x = inverse(fx) * Xn, y = inverse(fy) * Yn, z = inverse(fz) * Zn;
    const float r = 3.2404542f * x - 1.5371385f * y - 0.4985314f * z;
    const float g = -0.9692660f * x + 1.8760108f * y + 0.0415560f * z;
    const float b = 0.0556434f * x - 0.2040259f * y + 1.0572252f * z;
    auto byte = [](float linear) { return int(std::lround(encode(linear) * 255.0f)); };
    return qRgb(byte(r), byte(g), byte(b));
}
float distance2(const Lab &p, const Lab &q) {
    const float dl = p.l - q.l, da = p.a - q.a, db = p.b - q.b;
    return dl * dl + da * da + db * db;
}
int lumaOf(QRgb c) { return 2126 * qRed(c) + 7152 * qGreen(c) + 722 * qBlue(c); }
struct Point {
    Lab lab;
    QRgb rgb = 0;
    double weight = 0;
};
} // namespace

std::vector<QRgb> extractMasterPalette(const std::vector<QImage> &heroes, int colors, int minAlpha) {
    colors = std::clamp(colors, 1, MaxPaletteColors);
    QHash<quint32, quint32> histogram; // 0xRRGGBB -> pixels
    for (const auto &hero : heroes) {
        if (hero.isNull())
            continue;
        const QImage image = hero.format() == QImage::Format_RGBA8888 ? hero : hero.convertToFormat(QImage::Format_RGBA8888);
        for (int y = 0; y < image.height(); ++y) {
            const uchar *row = image.constScanLine(y);
            for (int x = 0; x < image.width(); ++x) {
                const uchar *p = row + x * 4;
                if (p[3] >= minAlpha)
                    ++histogram[(quint32(p[0]) << 16) | (quint32(p[1]) << 8) | p[2]];
            }
        }
    }
    // Hash order is not stable between runs; everything below works on the sorted colours.
    auto keys = histogram.keys();
    std::sort(keys.begin(), keys.end());
    std::vector<Point> points;
    points.reserve(size_t(keys.size()));
    for (const auto key : keys) {
        Point point;
        point.rgb = qRgb(int(key >> 16) & 255, int(key >> 8) & 255, int(key) & 255);
        point.lab = toLab(point.rgb);
        point.weight = histogram.value(key);
        points.push_back(point);
    }
    std::vector<QRgb> palette;
    auto finish = [&](std::vector<QRgb> list) {
        list.erase(std::unique(list.begin(), list.end()), list.end());
        return list;
    };
    if (points.empty())
        return palette;
    if (int(points.size()) <= colors) {
        for (const auto &point : points)
            palette.push_back(point.rgb);
    } else {
        // Seed: the most frequent colour, then repeatedly the colour with the largest weight x
        // squared distance to the centres chosen so far.
        std::vector<Lab> centers;
        std::vector<float> nearest(points.size(), std::numeric_limits<float>::max());
        size_t first = 0;
        for (size_t i = 1; i < points.size(); ++i)
            if (points[i].weight > points[first].weight)
                first = i;
        centers.push_back(points[first].lab);
        while (int(centers.size()) < colors) {
            size_t pick = 0;
            double best = -1;
            for (size_t i = 0; i < points.size(); ++i) {
                nearest[i] = std::min(nearest[i], distance2(points[i].lab, centers.back()));
                const double score = points[i].weight * nearest[i];
                if (score > best) {
                    best = score;
                    pick = i;
                }
            }
            if (best <= 0)
                break;
            centers.push_back(points[pick].lab);
        }
        // Lloyd iterations on the weighted colours.
        std::vector<int> owner(points.size(), -1);
        for (int iteration = 0; iteration < 24; ++iteration) {
            bool moved = false;
            std::vector<double> sl(centers.size()), sa(centers.size()), sb(centers.size()), sw(centers.size());
            for (size_t i = 0; i < points.size(); ++i) {
                int best = 0;
                float bestDistance = std::numeric_limits<float>::max();
                for (size_t c = 0; c < centers.size(); ++c) {
                    const float d = distance2(points[i].lab, centers[c]);
                    if (d < bestDistance) {
                        bestDistance = d;
                        best = int(c);
                    }
                }
                moved |= owner[i] != best;
                owner[i] = best;
                sl[size_t(best)] += points[i].lab.l * points[i].weight;
                sa[size_t(best)] += points[i].lab.a * points[i].weight;
                sb[size_t(best)] += points[i].lab.b * points[i].weight;
                sw[size_t(best)] += points[i].weight;
            }
            for (size_t c = 0; c < centers.size(); ++c)
                if (sw[c] > 0)
                    centers[c] = {float(sl[c] / sw[c]), float(sa[c] / sw[c]), float(sb[c] / sw[c])};
            if (!moved)
                break;
        }
        for (const auto &center : centers)
            palette.push_back(fromLab(center));
    }
    std::sort(palette.begin(), palette.end(), [](QRgb a, QRgb b) { return lumaOf(a) != lumaOf(b) ? lumaOf(a) < lumaOf(b) : a < b; });
    return finish(std::move(palette));
}

Mapper::Mapper(const Settings &s) : settings(s) {
    settings.strength = std::clamp(settings.strength, 0, 100);
    settings.luminance = std::clamp(settings.luminance, 0, 100);
    for (const auto color : settings.palette)
        labs.push_back(toLab(color));
}
QRgb Mapper::compute(QRgb color) const {
    const Lab source = toLab(color);
    size_t best = 0;
    float bestDistance = std::numeric_limits<float>::max();
    for (size_t i = 0; i < labs.size(); ++i) {
        const float d = distance2(source, labs[i]);
        if (d < bestDistance) {
            bestDistance = d;
            best = i;
        }
    }
    // The palette supplies hue and chroma; luminance says how much of the pixel's own lightness stays,
    // which keeps a texture's shading while it takes the namespace's colours.
    Lab target = labs[best];
    target.l += (source.l - target.l) * float(settings.luminance) / 100.0f;
    // Keeping none of the pixel's lightness is exactly the palette colour, with no round trip through Lab.
    const QRgb moved = settings.luminance == 0 ? (settings.palette[best] | 0xFF000000u) : fromLab(target);
    const int s = settings.strength;
    auto mix = [&](int from, int to) { return (from * (100 - s) + to * s + 50) / 100; };
    return qRgb(mix(qRed(color), qRed(moved)), mix(qGreen(color), qGreen(moved)), mix(qBlue(color), qBlue(moved)));
}
QRgb Mapper::map(QRgb color) {
    if (!qAlpha(color) || labs.empty() || settings.strength == 0)
        return color;
    const quint32 key = quint32(color) & 0xFFFFFFu;
    auto found = memo.constFind(key);
    if (found == memo.cend())
        found = memo.insert(key, compute(color));
    return qRgba(qRed(*found), qGreen(*found), qBlue(*found), qAlpha(color));
}

QImage apply(const QImage &source, const Settings &settings, const std::atomic_bool *cancel) {
    if (source.isNull() || !settings.valid())
        return {};
    const QImage input = source.format() == QImage::Format_RGBA8888 ? source : source.convertToFormat(QImage::Format_RGBA8888);
    QImage out(input.size(), QImage::Format_RGBA8888);
    Mapper mapper(settings);
    for (int y = 0; y < input.height(); ++y) {
        if (cancel && cancel->load())
            return {};
        const uchar *in = input.constScanLine(y);
        uchar *result = out.scanLine(y);
        for (int x = 0; x < input.width(); ++x) {
            const QRgb mapped = mapper.map(ops::rgbaAt(in, x));
            ops::setRgbaAt(result, x, mapped);
        }
    }
    return out;
}
QString paletteText(const std::vector<QRgb> &palette) {
    QStringList parts;
    for (const auto color : palette)
        parts << ops::colorName(color);
    return parts.join(',');
}
} // namespace nova::harmonize
