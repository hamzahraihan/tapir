#include "util/placement.h"

#include <algorithm>

namespace tapir::placement {
namespace {

int toPixels(int dip, unsigned dpi) {
    return (dip * static_cast<int>(dpi) + 48) / 96;
}

} // namespace

Rect compute(const Rect& monitor, int widthDip, int heightDip, unsigned dpi, Position position) {
    const int monitorWidth = monitor.right - monitor.left;
    const int monitorHeight = monitor.bottom - monitor.top;

    const int width = std::min(toPixels(widthDip, dpi), monitorWidth);
    const int height = std::min(toPixels(heightDip, dpi), monitorHeight);

    const int x = monitor.left + (monitorWidth - width) / 2;
    int y = 0;
    if (position == Position::UpperCenter) {
        // AI3: anchor the top edge where a COLLAPSED popup sits, so the
        // search row never moves while the list/command bar grows
        // downward (the old formula re-anchored on every height change,
        // shifting the whole popup by up to the grown height / 3). A
        // popup taller than the remaining space still clamps into the
        // work area instead of running off the bottom.
        const int collapsed = std::min(toPixels(kCollapsedHeightDip, dpi), monitorHeight);
        y = monitor.top + (monitorHeight - collapsed) / 3;
        y = std::min(y, monitor.top + monitorHeight - height);
        y = std::max(y, monitor.top);
    } else {
        y = monitor.top + (monitorHeight - height) / 2;
    }

    return Rect{x, y, x + width, y + height};
}

} // namespace tapir::placement
