#pragma once

namespace tapir::details_layout {

inline constexpr int kWidthDip = 280;

struct Widths {
    int listDip;
    int paneDip;
};

// Pane width at a text-scale factor (AB8/AD10d): 280 DIP at 1.0,
// scaled by the factor clamped to 2.0x (560 DIP at 2.0). The pane
// cannot swallow the window: partition() gives the whole width to
// the list when the total is at or below the pane width, so at a
// 680 DIP total the list keeps at least 120 DIP even at 2.0x.
int paneWidthDip(float textScale) noexcept;

Widths partition(int totalWidthDip, bool showPane);
Widths partition(int totalWidthDip, bool showPane, float textScale);

} // namespace tapir::details_layout
