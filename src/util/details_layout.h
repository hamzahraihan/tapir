#pragma once

namespace tapir::details_layout {

inline constexpr int kWidthDip = 280;

struct Widths {
    int listDip;
    int paneDip;
};

// Pane width at a text-scale factor (AB8): 280 DIP at 1.0, scaled by
// the factor clamped to 1.5x so the pane cannot swallow the window.
int paneWidthDip(float textScale) noexcept;

Widths partition(int totalWidthDip, bool showPane);
Widths partition(int totalWidthDip, bool showPane, float textScale);

} // namespace tapir::details_layout
