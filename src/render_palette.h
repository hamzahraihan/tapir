#pragma once

#include "config.h"

namespace tapir::render {

// Minimum WCAG contrast ratio for text on its immediate background.
inline constexpr double kMinimumTextContrastRatio = 4.5;

// Correction target for non-high-contrast text colors. They are drawn as a
// tint at the configured backdrop opacity (default 0.95, range 0.0–1.0)
// over the DWM acrylic backdrop, so correcting to exactly 4.5:1 against the
// solid surfaces could dip below 4.5:1 once composited; correcting to
// 4.6:1 against the raw surfaces keeps the margin. The guarantee assumes
// backdrop_opacity at its default (0.95): below that, the composited
// ground shifts toward the unknown backdrop and no ratio is guaranteed.
// The high-contrast path keeps the 4.5:1 minimum unchanged.
inline constexpr double kCorrectedTextContrastRatio = 4.6;

struct PaletteColors {
    Rgb background;
    Rgb foreground;
    Rgb accent;
    Rgb muted;
    Rgb surface;
    Rgb selection;
    // Text drawn on top of `selection`. In non-high-contrast mode this matches
    // `foreground`; in high contrast it comes from COLOR_HIGHLIGHTTEXT.
    Rgb selectionForeground;
    // Ghost completion text: midway between the corrected `muted` and
    // `foreground`, so it reads as completion, dimmer than typed foreground.
    // In high contrast it is the same color as `muted`.
    Rgb ghostText;
    // Status sentence text: the full-strength corrected `foreground`.
    Rgb statusText;
    // Failure-sentence text: the corrected `accent` (the ✕ marker plus
    // this token separate failures from confirmations at a glance, with
    // no hardcoded red). In high contrast it is the accent likewise.
    Rgb failureText;
    bool operator==(const PaletteColors&) const = default;
};

// System colors used when Windows high contrast is active. `window` maps to
// COLOR_WINDOW, `windowText` to COLOR_WINDOWTEXT, `highlight` to
// COLOR_HIGHLIGHT, `highlightText` to COLOR_HIGHLIGHTTEXT, and `buttonFace`
// to COLOR_BTNFACE.
struct SystemPalette {
    Rgb window{0xff, 0xff, 0xff};
    Rgb windowText{0x00, 0x00, 0x00};
    Rgb highlight{0x00, 0x78, 0xd4};
    Rgb highlightText{0xff, 0xff, 0xff};
    Rgb buttonFace{0xf0, 0xf0, 0xf0};
    bool operator==(const SystemPalette&) const = default;
};

// Resolve the effective renderer palette. With highContrast=false the configured
// theme is returned with only the text colors corrected when they fail
// `kCorrectedTextContrastRatio` (4.6:1, a margin over the 4.5:1 minimum for
// the translucent backdrop tint) on the surfaces they render on: the
// foreground itself on background/surface, on the 0.55-alpha details-pane
// blend of surface over background, and on the 0.10/0.05 selection/hover
// fills over the background (walked toward whichever of black/white first
// clears every span; verbatim when it already does), then `muted` on the
// same spans and `accent` (also drawn as text) on its spans, walked toward
// the (corrected) foreground hue; ghost text is floored at the same ratio
// on the background. With highContrast=true all colors come from the
// system palette; `muted` is a contrast-safe derivative, never a faded
// blend, cleared against both the window color and the button-face
// surface (the foreground is derived against both surfaces there too).
PaletteColors effectivePalette(const Settings::Theme& theme, bool highContrast,
                               const SystemPalette& system) noexcept;

// Runtime overload reading Windows system colors when highContrast is active.
PaletteColors effectivePalette(const Settings::Theme& theme,
                               bool highContrast) noexcept;

// Convenience overload querying current Windows high-contrast state.
PaletteColors effectivePalette(const Settings::Theme& theme) noexcept;

// WCAG 2.x relative-luminance contrast ratio in [1.0, 21.0].
double contrastRatio(Rgb a, Rgb b) noexcept;

// Return `preferred` when it reads on `background`, else `fallback`, else a
// black/white color with the strongest available contrast.
Rgb readableOn(Rgb background, Rgb preferred, Rgb fallback) noexcept;

} // namespace tapir::render
