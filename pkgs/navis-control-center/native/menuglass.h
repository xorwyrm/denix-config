#pragma once

#include <QRegion>

// Wayland popup menus have no independent title or app ID. Both sides
// use the same rounded blur region, so ordinary Plasma menus are unaffected.
namespace NavisMenu {
constexpr int radius = 16;

inline QRegion blurRegion(const QSize &size)
{
    const QRect bounds(QPoint(), size);
    if (size.width() < 2 * radius || size.height() < 2 * radius)
        return bounds;

    // Conservative pixel coverage of the continuous corner (exponent 2.4).
    // KWin evaluates the fractional edge in the final glass pass.
    QRegion region(bounds.adjusted(0, 10, 0, -10));
    constexpr int inset[] = {10, 7, 5, 4, 3, 2, 2, 1, 1, 1};
    for (int y = 0; y < 10; ++y) {
        const int x = inset[y];
        region += QRect(x, y, size.width() - 2 * x, 1);
        region += QRect(x, size.height() - y - 1, size.width() - 2 * x, 1);
    }
    return region;
}
} // namespace NavisMenu
