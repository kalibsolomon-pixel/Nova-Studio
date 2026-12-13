// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "theme.h"
#include <QPainter>
#include <algorithm>

namespace nova::ui {
// Measure and draw the same key labels in Search and the shortcut reference.
class ShortcutKeys {
    struct Label {
        QString text;
        int left, width;
        bool key;
    };
    QList<Label> labels;
    QFont font;
    int extent = 0;

  public:
    ShortcutKeys(const QStringList &bindings, QFont base) : font(base) {
        font.setPointSizeF(TypeCaption);
        const QFontMetrics metrics(font);
        for (const auto &chord : bindings) {
            if (extent) {
                const int w = metrics.horizontalAdvance("or") + 2 * SpaceM;
                labels.append({"or", extent, w, false});
                extent += w;
            }
            auto keys = chord.split('+', Qt::SkipEmptyParts);
            if (chord.endsWith('+')) // The last + in Ctrl++ is the key itself.
                keys << "+";
            for (int i = 0; i < keys.size(); ++i) {
                if (i)
                    extent += 3;
                const int w = std::max(metrics.horizontalAdvance(keys[i]) + 10, 20);
                labels.append({keys[i], extent, w, true});
                extent += w;
            }
        }
    }
    int width() const { return extent; }
    void draw(QPainter *p, QPointF leftCenter, const QColor &ink) const {
        const auto &t = current();
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        p->setFont(font);
        for (const auto &label : labels) {
            const QRectF rect(leftCenter.x() + label.left, leftCenter.y() - 10, label.width, 20);
            if (label.key) {
                p->setPen(QPen(t.borderStrong, 1));
                p->setBrush(t.surface);
                p->drawRoundedRect(rect.adjusted(0.5, 0.5, -0.5, -0.5), RadiusS, RadiusS);
            }
            p->setPen(ink);
            p->drawText(rect, Qt::AlignCenter, label.text);
        }
        p->restore();
    }
};
} // namespace nova::ui
