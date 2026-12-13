// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <QImage>
#include <QJsonObject>

namespace nova::mcp {
// Decode a complete drawing. Returns an empty object on success or a tool error.
QJsonObject pixelArtImage(const QJsonObject &args, QImage &result);
} // namespace nova::mcp
