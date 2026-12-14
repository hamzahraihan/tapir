#include "util/details_layout.h"

#include <algorithm>
#include <cmath>

namespace tapir::details_layout {

int paneWidthDip(float textScale) noexcept {
    const float factor = std::clamp(textScale, 1.0f, 2.0f);
    return static_cast<int>(std::lround(static_cast<float>(kWidthDip) * factor));
}

Widths partition(int totalWidthDip, bool showPane) {
    return partition(totalWidthDip, showPane, 1.0f);
}

Widths partition(int totalWidthDip, bool showPane, float textScale) {
    if (!showPane || totalWidthDip <= 0) return {totalWidthDip, 0};
    // AF10: pane = min(280 * clamp(scale,1,2), 40% of total), with a
    // 280 DIP list floor where the total allows it (pane may not push
    // the list below 280 DIP). At or below a 280 DIP total the floor
    // leaves no room for a pane at all (the old whole-width rule).
    constexpr int kListFloorDip = 280;
    const int wanted = paneWidthDip(textScale);
    const int cap40 = (totalWidthDip * 2) / 5;
    const int maxForFloor = totalWidthDip - kListFloorDip;
    if (maxForFloor <= 0) return {totalWidthDip, 0};
    int pane = std::min(wanted, std::min(cap40, maxForFloor));
    if (pane <= 0) return {totalWidthDip, 0};
    return {totalWidthDip - pane, pane};
}

} // namespace tapir::details_layout
