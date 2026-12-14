#pragma once

namespace tapir::details_layout {

inline constexpr int kWidthDip = 280;

struct Widths {
    int listDip;
    int paneDip;
};

// Wanted pane width at a text-scale factor (AB8/AD10d): 280 DIP at
// 1.0, scaled by the factor clamped to 2.0x (560 DIP at 2.0). This is
// the UNCAPPED want; partition() caps it (AF10: at most 40% of the
// total width, with a 280 DIP list floor where the total allows), so
// the pane can never starve the list at large text factors.
int paneWidthDip(float textScale) noexcept;

Widths partition(int totalWidthDip, bool showPane);
Widths partition(int totalWidthDip, bool showPane, float textScale);

} // namespace tapir::details_layout
