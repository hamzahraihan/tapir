#pragma once

#include "config.h"

namespace tapir::render {

// Minimum WCAG contrast ratio for text on its immediate background.
inline constexpr double kMinimumTextContrastRatio = 4.5;

// Correction target for non-high-contrast text colors. They are drawn as a
// tint at the configured backdrop opacity (default 0.95, range 0.0–1.0)
// over the DWM acrylic backdrop, so correcting to exactly 4.5:1 against the
// solid surfaces could dip below 4.5:1 once composited; correcting to
// 4.6:1 against the raw surfaces keeps the margin. The high-contrast path
// keeps the 4.5:1 minimum unchanged.
//
// Z3 (critique #15): the dual-extreme 4.6:1 guarantee below holds for
// the BUILTIN presets at every configured backdrop_opacity below 1.0
// (verified by test over all presets/tokens/grounds). It is NOT claimed
// for arbitrary custom theme colors: with surfaces at opposite
// luminances no single text color can clear 4.6:1 over both extreme
// blends at once, so custom themes get the same correction procedure
// but no dual-extreme guarantee. Two mechanisms, chosen because a pure
// worst-case recompute is impossible at low opacity (at opacity 0 the
// ground is the unknown backdrop itself: a text color would need
// luminance >= 0.18 to clear 4.6:1 on black AND <= 0.178 on white —
// no such color exists):
//  1. The effective tint opacity is clamped to a legible floor
//     (kBackdropLegibilityFloorOpacity = 0.75): below ~0.65 even pure
//     white/black text cannot clear 4.6:1 against BOTH extreme blends
//     of a dark preset ground (white text needs ground luminance
//     <= 0.178), while 0.75 clears with margin on every builtin preset.
//  2. Below opacity 1.0, effectivePalette additionally corrects against
//     worst-case grounds — each surface blended over a pure-black and a
//     pure-white backdrop at the effective opacity — so the composited
//     tint clears 4.6:1 over ANY backdrop under it (builtin presets).
// At exactly 1.0 the tint is opaque and the solid-surface correction is
// exact. (Pass-13 oracle: the boundary must be 1.0, not 0.95 — at the
// 0.95 default, nord-light accent measured 4.38:1 vs bg-over-black.)
inline constexpr double kCorrectedTextContrastRatio = 4.6;

// Legibility floor for the backdrop tint opacity (see above).
inline constexpr float kBackdropLegibilityFloorOpacity = 0.75f;

// The tint opacity actually drawn (and corrected against): the
// configured value clamped into [kBackdropLegibilityFloorOpacity, 1].
float effectiveBackdropOpacity(float configured) noexcept;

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
    // Ghost completion text: the corrected `muted` held at 85% with only a
    // 15% step toward `foreground`, so it reads as a suggestion rather than
    // typed text (AV1). Floored at the corrected contrast ratio on the
    // search-row ground. In high contrast it is the same color as `muted`.
    Rgb ghostText;
    // Disabled cap text (a dimmed Delete cap that would no-op, AV2): the
    // corrected `muted` stepped halfway to the background, drawn for BOTH the
    // keycap and the label of an inert cap. Distinct from `ghostText`, which
    // is a completion, not a disabled state.
    Rgb disabledText;
    // Status sentence text: the full-strength corrected `foreground`.
    Rgb statusText;
    // Failure-sentence text (AA7.2): for the builtin presets (and HC
    // excepted below) a token distinct from `accent` — the corrected
    // accent shifted toward a failure red, then corrected on the
    // accent's surfaces to the same 4.6:1 floor — so failures differ
    // from confirmations by marker AND hue. Custom accents at the
    // failure red itself try stronger shifts first (AB9a) but carry no
    // dual-extreme guarantee. AC11 lane decision (nominal @eff0.75):
    // the hue distance is only NOMINAL for most presets at the 0.75
    // opacity floor (measured <10 RGB units Euclidean on 7/10 presets
    // at that floor; material/light measured 8.660, probe-confirmed -
    // AN18 corrects AM24's "6/10" miscount; a custom accent already at
    // the failure red is ~1 unit away — the stronger-shift loop in
    // effectivePalette cannot widen it past the contrast correction,
    // which is why no minimum-distance loop was added).
    // The ✕ marker and the sentence wording carry the failure
    // distinction; hue is a supporting cue, never the sole signal. In
    // high contrast it is the accent likewise (system colors leave no
    // hue to shift).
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
// blend of surface over background, on the 0.10/0.05 selection/hover
// fills over the background and on the 0.35 query-selection wash
// (walked toward whichever of black/white first clears every span;
// verbatim when it already does), then `muted` on the same spans minus
// the wash (muted text is never selected), and `accent` (also drawn as
// text) on its spans, walked toward the (corrected) foreground hue; ghost
// text is floored at the same ratio on the background.
// With highContrast=true all colors come from the
// system palette; `muted` is a contrast-safe derivative, never a faded
// blend, cleared against both the window color and the button-face
// surface (the foreground is derived against both surfaces there too).
// Below 1.0 effective opacity (Z3) the non-HC spans additionally include
// worst-case backdrop blends and the tint opacity floors at 0.75, keeping
// the 4.6:1 floor at every configured opacity.
PaletteColors effectivePalette(const Settings::Theme& theme, bool highContrast,
                               const SystemPalette& system) noexcept;

// Runtime overload reading Windows system colors when highContrast is active.
PaletteColors effectivePalette(const Settings::Theme& theme,
                               bool highContrast) noexcept;

// Convenience overload querying current Windows high-contrast state.
PaletteColors effectivePalette(const Settings::Theme& theme) noexcept;

// The row/pill selection fill (AT9). A 10% wash of the configured selection
// token reads on a dark ground but vanishes on a bright one - the builtin
// light presets' selection colors sit almost on their backgrounds (nord-light
// measures ~2 RGB units apart), leaving the 4 DIP pill to carry the state
// alone. So the source is ground-aware: `selection` at the calm 0.10 alpha
// while the wash lifts the background's relative luminance by at least
// kMinimumSelectionWashWeber (Weber contrast: dark presets measure 7.8%-16.8%,
// light presets 1.8%-4.4%), otherwise `foreground` - guaranteed at 4.6:1
// against the background - at the same calm alpha, raised in small steps only
// if a pathological custom palette still misses. High contrast keeps the solid
// system selection.
inline constexpr float kMinimumSelectionWashWeber = 0.05f;
struct SelectionFill {
    Rgb color;
    float alpha;
    bool operator==(const SelectionFill&) const = default;
};
SelectionFill selectionFill(const PaletteColors& palette, bool highContrast) noexcept;

// WCAG 2.x relative-luminance contrast ratio in [1.0, 21.0].
double contrastRatio(Rgb a, Rgb b) noexcept;

// AW7: whether the emphasized primary cap keeps the accent key text - true
// only while the accent out-contrasts the muted secondary keys on the same
// keycap ground. In light presets a dark accent can read lighter than muted,
// inverting the hierarchy; the caller falls back to foreground there.
bool accentOutContrastsMuted(Rgb accent, Rgb muted, Rgb ground) noexcept;

// Return `preferred` when it reads on `background`, else `fallback`, else a
// black/white color with the strongest available contrast.
Rgb readableOn(Rgb background, Rgb preferred, Rgb fallback) noexcept;

} // namespace tapir::render
