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
    const int pane = showPane ? paneWidthDip(textScale) : 0;
    if (!showPane || totalWidthDip <= pane) return {totalWidthDip, 0};
    return {totalWidthDip - pane, pane};
}

} // namespace tapir::details_layout
