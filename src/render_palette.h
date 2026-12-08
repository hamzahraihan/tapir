#pragma once

#include "config.h"

namespace tapir::render {

// Minimum WCAG contrast ratio for text on its immediate background.
inline constexpr double kMinimumTextContrastRatio = 4.5;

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
// theme is returned untouched. With highContrast=true all colors come from the
// system palette; `muted` is a contrast-safe derivative, never a faded blend.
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
