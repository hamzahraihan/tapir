#include "render_palette.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>

namespace tapir::render {
namespace {

constexpr Rgb kBlack{0x00, 0x00, 0x00};
constexpr Rgb kWhite{0xff, 0xff, 0xff};

double srgbChannel(std::uint8_t value) noexcept {
    const double s = static_cast<double>(value) / 255.0;
    if (s <= 0.04045) return s / 12.92;
    return std::pow((s + 0.055) / 1.055, 2.4);
}

double relativeLuminance(Rgb color) noexcept {
    return 0.2126 * srgbChannel(color.r) +
           0.7152 * srgbChannel(color.g) +
           0.0722 * srgbChannel(color.b);
}

std::uint8_t blendChannel(std::uint8_t a, std::uint8_t b, double weightA) noexcept {
    const double value = weightA * static_cast<double>(a) +
                         (1.0 - weightA) * static_cast<double>(b);
    return static_cast<std::uint8_t>(std::clamp(std::lround(value), 0L, 255L));
}

Rgb blend(Rgb a, Rgb b, double weightA) noexcept {
    return Rgb{blendChannel(a.r, b.r, weightA),
               blendChannel(a.g, b.g, weightA),
               blendChannel(a.b, b.b, weightA)};
}

Rgb contrastingBlackWhite(Rgb background) noexcept {
    const double blackRatio = contrastRatio(kBlack, background);
    const double whiteRatio = contrastRatio(kWhite, background);
    return blackRatio >= whiteRatio ? kBlack : kWhite;
}

Rgb readableOnTarget(Rgb background, Rgb preferred, Rgb fallback, double target) noexcept {
    if (contrastRatio(preferred, background) >= target) return preferred;
    if (contrastRatio(fallback, background) >= target) return fallback;
    return contrastingBlackWhite(background);
}

Rgb contrastSafeMuted(Rgb foreground, Rgb background, double target) noexcept {
    if (contrastRatio(foreground, background) < target) {
        return readableOnTarget(background, foreground, contrastingBlackWhite(background), target);
    }

    // Start visibly muted but keep text-grade contrast. Walk back toward the
    // foreground only as far as the target requirement demands.
    constexpr double kStartForegroundWeight = 0.55;
    constexpr int kSteps = 20;
    Rgb candidate = blend(foreground, background, kStartForegroundWeight);
    if (contrastRatio(candidate, background) >= target) return candidate;

    for (int step = 1; step <= kSteps; ++step) {
        const double weight =
            kStartForegroundWeight + (1.0 - kStartForegroundWeight) *
                                         (static_cast<double>(step) / kSteps);
        candidate = blend(foreground, background, weight);
        if (contrastRatio(candidate, background) >= target) return candidate;
    }
    return readableOnTarget(background, foreground, contrastingBlackWhite(background), target);
}

bool passesTextContrast(Rgb color, std::span<const Rgb> backgrounds, double target) noexcept {
    for (const Rgb background : backgrounds) {
        if (contrastRatio(color, background) < target) return false;
    }
    return true;
}

// `contrastSafeMuted` against several surfaces at once (high contrast: the
// window color and the button-face surface muted text also renders on).
// Same walk as the single-surface form; when the foreground itself fails a
// surface no tint of it can pass there, so fall back to the strongest gray
// that clears every surface (black/white first, then the mid band that can
// clear opposite-luminance surfaces at once).
Rgb contrastSafeMutedOnSurfaces(Rgb foreground, std::span<const Rgb> backgrounds,
                                double target) noexcept {
    if (!passesTextContrast(foreground, backgrounds, target)) {
        if (passesTextContrast(kBlack, backgrounds, target)) return kBlack;
        if (passesTextContrast(kWhite, backgrounds, target)) return kWhite;
        for (int value = 0; value <= 255; ++value) {
            const auto gray = static_cast<std::uint8_t>(value);
            const Rgb candidate{gray, gray, gray};
            if (passesTextContrast(candidate, backgrounds, target)) return candidate;
        }
        return readableOnTarget(backgrounds[0], foreground,
                                contrastingBlackWhite(backgrounds[0]), target);
    }
    constexpr double kStartForegroundWeight = 0.55;
    constexpr int kSteps = 20;
    Rgb candidate = blend(foreground, backgrounds[0], kStartForegroundWeight);
    if (passesTextContrast(candidate, backgrounds, target)) return candidate;
    for (int step = 1; step <= kSteps; ++step) {
        const double weight =
            kStartForegroundWeight + (1.0 - kStartForegroundWeight) *
                                         (static_cast<double>(step) / kSteps);
        candidate = blend(foreground, backgrounds[0], weight);
        if (passesTextContrast(candidate, backgrounds, target)) return candidate;
    }
    return foreground;
}

// `readableOn` against several surfaces at once (high contrast reads the
// foreground as text on both the window color and the button-face
// surface). Preferred verbatim when it clears every surface, then the
// fallback, then black/white and the gray scan — the same chain as
// `contrastSafeMutedOnSurfaces`.
Rgb readableOnSurfaces(std::span<const Rgb> backgrounds, Rgb preferred,
                       Rgb fallback) noexcept {
    if (passesTextContrast(preferred, backgrounds, kMinimumTextContrastRatio)) return preferred;
    if (passesTextContrast(fallback, backgrounds, kMinimumTextContrastRatio)) return fallback;
    if (passesTextContrast(kBlack, backgrounds, kMinimumTextContrastRatio)) return kBlack;
    if (passesTextContrast(kWhite, backgrounds, kMinimumTextContrastRatio)) return kWhite;
    for (int value = 0; value <= 255; ++value) {
        const auto gray = static_cast<std::uint8_t>(value);
        const Rgb candidate{gray, gray, gray};
        if (passesTextContrast(candidate, backgrounds, kMinimumTextContrastRatio))
            return candidate;
    }
    return contrastingBlackWhite(backgrounds[0]);
}

// Foreground text itself (rows, search text, details body): keep the
// configured color verbatim when it already clears every surface it
// renders on; otherwise walk it toward black and toward white in parallel
// steps and take whichever pole's tint first clears all surfaces. If no
// tint toward either pole can (surfaces at opposite luminance extremes),
// fall back to the first gray that clears every surface — the same chain
// as `contrastSafeMutedOnSurfaces` — else the strongest of black/white on
// the primary surface.
Rgb correctedForeground(Rgb foreground, std::span<const Rgb> backgrounds) noexcept {
    if (passesTextContrast(foreground, backgrounds, kCorrectedTextContrastRatio))
        return foreground;
    constexpr int kSteps = 100;
    for (int step = 1; step <= kSteps; ++step) {
        const double weightForeground = 1.0 - static_cast<double>(step) / kSteps;
        const Rgb towardBlack = blend(foreground, kBlack, weightForeground);
        if (passesTextContrast(towardBlack, backgrounds, kCorrectedTextContrastRatio))
            return towardBlack;
        const Rgb towardWhite = blend(foreground, kWhite, weightForeground);
        if (passesTextContrast(towardWhite, backgrounds, kCorrectedTextContrastRatio))
            return towardWhite;
    }
    for (int value = 0; value <= 255; ++value) {
        const auto gray = static_cast<std::uint8_t>(value);
        const Rgb candidate{gray, gray, gray};
        if (passesTextContrast(candidate, backgrounds, kCorrectedTextContrastRatio))
            return candidate;
    }
    return contrastingBlackWhite(backgrounds[0]);
}

// Ghost completion text derives as the corrected muted held at 85% with a
// 15% step toward the foreground (AV1: the old 65/35 blend sat ~11 RGB units
// from typed text and read as typed text itself), but a blend of two passing
// colors can still dip below the corrected floor on the background (the only
// ground ghost text draws on - the search row). Keep the derived blend
// verbatim when it clears the floor on every ground in `backgrounds` (Z3 adds
// the worst-case backdrop blends below 1.0); otherwise walk it toward the
// foreground only as far as the floor demands (the foreground itself clears
// those grounds, so the walk always terminates there at the latest).
Rgb flooredGhostText(Rgb muted, Rgb foreground, std::span<const Rgb> backgrounds) noexcept {
    constexpr double kDerivedMutedWeight = 0.85;
    Rgb candidate = blend(muted, foreground, kDerivedMutedWeight);
    if (passesTextContrast(candidate, backgrounds, kCorrectedTextContrastRatio)) return candidate;
    constexpr int kSteps = 100;
    for (int step = 1; step <= kSteps; ++step) {
        const double weightMuted =
            kDerivedMutedWeight * (1.0 - static_cast<double>(step) / kSteps);
        candidate = blend(muted, foreground, weightMuted);
        if (passesTextContrast(candidate, backgrounds, kCorrectedTextContrastRatio))
            return candidate;
    }
    return foreground;
}

// Text colors derive from the foreground hue: keep the configured color
// verbatim when it already reads on every surface it renders on, otherwise
// walk it toward the foreground only as far as the corrected-target
// requirement (4.6:1, see kCorrectedTextContrastRatio) demands. When the
// foreground itself cannot read on all surfaces no single color can be
// guaranteed on all of them, so fall back to the background-only derivation
// (`backgrounds[0]`; most such text sits on the background).
Rgb correctedTextColor(Rgb foreground, std::span<const Rgb> backgrounds,
                       Rgb preferred) noexcept {
    if (passesTextContrast(preferred, backgrounds, kCorrectedTextContrastRatio)) return preferred;
    if (passesTextContrast(foreground, backgrounds, kCorrectedTextContrastRatio)) {
        constexpr int kSteps = 100;
        for (int step = 1; step <= kSteps; ++step) {
            const double weightPreferred =
                1.0 - static_cast<double>(step) / kSteps;
            const Rgb candidate = blend(preferred, foreground, weightPreferred);
            if (passesTextContrast(candidate, backgrounds, kCorrectedTextContrastRatio))
                return candidate;
        }
        return foreground;
    }
    return contrastSafeMuted(foreground, backgrounds[0], kCorrectedTextContrastRatio);
}

PaletteColors themePalette(const Settings::Theme& theme) noexcept {
    return PaletteColors{theme.background,
                         theme.foreground,
                         theme.accent,
                         theme.muted,
                         theme.surface,
                         theme.selection,
                         theme.foreground};
}

} // namespace

float effectiveBackdropOpacity(float configured) noexcept {
    return std::clamp(configured, kBackdropLegibilityFloorOpacity, 1.0f);
}

PaletteColors effectivePalette(const Settings::Theme& theme, bool highContrast,
                               const SystemPalette& system) noexcept {
    if (!highContrast) {
        PaletteColors palette = themePalette(theme);
        // Muted text (subtitles, headers, placeholder, hints) sits on the
        // background and on surface (tiles, details pane). The details pane
        // draws surface at 0.55 alpha over the background
        // (`detailsBackgroundAlpha` in render.cpp), and its muted label,
        // empty-state and footer text sits on that blend — mirror the
        // blend here so the correction covers the surface actually drawn.
        // (Accent never appears as text on the details pane, only as the
        // scroll thumb graphic, so its spans stay unchanged.)
        // Foreground and muted text also draw on the 0.10-alpha selection
        // fill over the background (selected-row title/subtitle, search
        // selection highlight) and the 0.05 hover fill (hovered row) —
        // mirror those blends too (`selectionAlpha`/`hoverAlpha` in
        // render.cpp); the selected query text draws over the stronger
        // 0.35 wash (AP1, foreground-only, added below). Per token across
        // the builtin presets: the foreground returns verbatim for all ten
        // (it already clears every span); muted is corrected in 4/10
        // presets and accent in 5/10 — each token only as far as clearing
        // its spans demands, so a configured color that already reads is
        // never touched. (Only catppuccin-dark and kanagawa-dark come back
        // fully verbatim.)
        // Z3: below 1.0 effective opacity the tint composites over an
        // unknown backdrop; correct against worst-case grounds too (each
        // base surface blended over pure black / pure white at the
        // effective, floor-clamped opacity — see render_palette.h). At
        // exactly 1.0 the tint is opaque and the solid-ground correction
        // is exact. (Pass-13 oracle: switching this off at >= 0.95 left
        // the DEFAULT opacity failing — e.g. nord-light accent 4.38:1 vs
        // bg-over-black — so the boundary is 1.0, not 0.95. Float compare:
        // 0.95f widens to just under double 0.95.)
        const float opacityFloat = effectiveBackdropOpacity(theme.backdropOpacity);
        const double opacity = opacityFloat;
        const bool worstCase = opacityFloat < 1.0f;
        const auto appendExtremes = [&](Rgb* surfaces, std::size_t& count,
                                        std::size_t baseCount) {
            if (!worstCase) return;
            for (std::size_t i = 0; i < baseCount; ++i) {
                surfaces[count++] = blend(surfaces[i], kBlack, opacity);
                surfaces[count++] = blend(surfaces[i], kWhite, opacity);
            }
        };
        std::array<Rgb, 15> mutedSurfaces{palette.background, palette.surface,
                                          blend(palette.surface, palette.background, 0.55),
                                          blend(palette.selection, palette.background, 0.10),
                                          blend(palette.selection, palette.background, 0.05)};
        std::size_t mutedCount = 5;
        appendExtremes(mutedSurfaces.data(), mutedCount, 5);
        // Foreground additionally draws as menu-row labels over the
        // selection fill composited on the menu card's surface
        // (`blend(selection, surface, 0.10)` in render.cpp) and as the
        // selected query text over the 0.35-alpha text-selection wash
        // (`textSelection`, AP1) on the background. The wash span is
        // foreground-only: muted never sits there (the placeholder and pill
        // labels are muted but are never selected), and the wash is never
        // drawn over `surface`, so modeling that ground would correct the
        // default foreground for a blend it never touches. All ten builtin
        // preset foregrounds already clear the menu ground (worst 5.00:1)
        // and the wash (worst 5.02:1) and stay verbatim.
        std::array<Rgb, 21> foregroundSurfaces{palette.background, palette.surface,
                                               blend(palette.surface, palette.background, 0.55),
                                               blend(palette.selection, palette.background, 0.10),
                                               blend(palette.selection, palette.background, 0.05),
                                               blend(palette.selection, palette.surface, 0.10),
                                               blend(palette.selection, palette.background, 0.35)};
        std::size_t foregroundCount = 7;
        appendExtremes(foregroundSurfaces.data(), foregroundCount, 7);
        // Foreground is corrected first: muted and accent then walk toward
        // a foreground that itself reads everywhere they render, and
        // selection/status text (both the foreground token) inherit the
        // guarantee. The foreground token is verbatim on all ten builtin
        // presets; muted/accent below are corrected per token, only when
        // they fail their spans (see the span note above).
        palette.foreground = correctedForeground(
            palette.foreground,
            std::span<const Rgb>(foregroundSurfaces.data(), foregroundCount));
        palette.selectionForeground = palette.foreground;
        palette.muted = correctedTextColor(
            palette.foreground,
            std::span<const Rgb>(mutedSurfaces.data(), mutedCount), palette.muted);
        // Accent is text too: matched characters, the active pill label and
        // the pin glyph sit on the background, on the 0.10-alpha selection
        // fill over it (selected row, pill), and on the 0.05 hover fill; the
        // letter-tile glyph sits on surface. Correcting the token itself
        // also only strengthens its graphic uses (caret, selection bars,
        // scroll thumb), which share the hue either way.
        std::array<Rgb, 12> accentSurfaces{palette.background, palette.surface,
                                           blend(palette.selection, palette.background, 0.10),
                                           blend(palette.selection, palette.background, 0.05)};
        std::size_t accentCount = 4;
        appendExtremes(accentSurfaces.data(), accentCount, 4);
        palette.accent = correctedTextColor(
            palette.foreground,
            std::span<const Rgb>(accentSurfaces.data(), accentCount), palette.accent);
        // Ghost completion reads as the corrected muted held at 85% (only a
        // 15% step toward the foreground, AV1 - clearly dimmer than typed
        // text), floored at the corrected ratio on the background so a
        // custom theme's derived blend cannot dip under it; the status
        // sentence is full-strength foreground. Both derive from the
        // corrected tokens, never literals.
        std::array<Rgb, 5> ghostSurfaces{palette.background};
        std::size_t ghostCount = 1;
        if (worstCase) {
            ghostSurfaces[ghostCount++] = blend(palette.background, kBlack, opacity);
            ghostSurfaces[ghostCount++] = blend(palette.background, kWhite, opacity);
            ghostSurfaces[ghostCount++] = blend(palette.surface, kBlack, opacity);
            ghostSurfaces[ghostCount++] = blend(palette.surface, kWhite, opacity);
        }
        palette.ghostText = flooredGhostText(
            palette.muted, palette.foreground,
            std::span<const Rgb>(ghostSurfaces.data(), ghostCount));
        // AV2: an inert (dimmed) cap draws in this token for key AND label -
        // the corrected muted stepped halfway to the ground so it reads below
        // every live cap. Deliberately below the text floor: disabled
        // controls are exempt from the contrast minimum.
        palette.disabledText = blend(palette.muted, palette.background, 0.5);
        palette.statusText = palette.foreground;
        // AA7.2: failures draw in a token DISTINCT from the accent —
        // the corrected accent shifted toward a failure red, then run
        // through the same corrected-contrast walk on the same accent
        // surfaces (extremes included below 1.0), so the Z3 4.6:1
        // guarantee covers it everywhere the accent is covered. The
        // walk toward the foreground only engages where the shifted
        // preference itself fails.
        // AB9a: degenerate hues (a custom accent already ≈ the failure
        // red) must not collapse failureText back onto the accent when
        // a distinct candidate clears the floor: try progressively
        // stronger red shifts (0.55, 0.80, pure red), each corrected the
        // same way, and take the first that is distinct from the accent
        // AND clears 4.6:1 on every accent surface. Only when no
        // candidate clears does the corrected accent stand (documented
        // for custom themes; builtin presets and HC are unaffected in
        // practice — the sweep stays green).
        {
            constexpr Rgb kFailureRed{0xdc, 0x32, 0x32};
            const auto surfaces =
                std::span<const Rgb>(accentSurfaces.data(), accentCount);
            const auto distinctFailure = [&](double accentWeight) -> std::optional<Rgb> {
                const Rgb preference = blend(palette.accent, kFailureRed, accentWeight);
                const Rgb candidate = correctedTextColor(
                    palette.foreground, surfaces, preference);
                if (candidate != palette.accent &&
                    passesTextContrast(candidate, surfaces,
                                       kCorrectedTextContrastRatio)) {
                    return candidate;
                }
                return std::nullopt;
            };
            palette.failureText = correctedTextColor(
                palette.foreground, surfaces,
                blend(palette.accent, kFailureRed, 0.55));
            if (palette.failureText == palette.accent) {
                for (const double weight : {0.55, 0.80, 0.0}) {
                    if (const auto candidate = distinctFailure(weight)) {
                        palette.failureText = *candidate;
                        break;
                    }
                }
            }
        }
        return palette;
    }

    PaletteColors palette;
    palette.background = system.window;
    palette.surface = system.buttonFace;
    // Foreground text draws on the button-face surface too (details body,
    // menu card, command bar), which need not match the window color —
    // derive it against both, not the window alone.
    const Rgb foregroundSurfaces[]{palette.background, palette.surface};
    palette.foreground = readableOnSurfaces(foregroundSurfaces, system.windowText,
                                            contrastingBlackWhite(palette.background));
    // Accent text/glyphs draw on the button-face surface too (letter-tile
    // glyph in HC), so the highlight must clear both grounds. The
    // menu-selected ground stays excluded by design: there the accent is
    // a 3-DIP graphic bar, not text.
    palette.accent = readableOnSurfaces(foregroundSurfaces, system.highlight,
                                        palette.foreground);
    // Muted text also renders on the button-face surface (details pane,
    // tiles), which need not match the window color — derive muted against
    // both, not the background alone.
    const Rgb mutedSurfaces[]{palette.background, palette.surface};
    palette.muted = contrastSafeMutedOnSurfaces(palette.foreground, mutedSurfaces,
                                                 kMinimumTextContrastRatio);
    palette.selection = system.highlight;
    palette.selectionForeground = readableOn(palette.selection, system.highlightText,
                                             contrastingBlackWhite(palette.selection));
    // Consistent with the muted/foreground mappings above: ghost text takes
    // the HC muted derivative, status text the full-strength foreground.
    palette.ghostText = palette.muted;
    // AV2: no extra dimming in high contrast - HC favors legibility, and the
    // dimmed state is also spoken and behaviorally a no-op.
    palette.disabledText = palette.muted;
    palette.statusText = palette.foreground;
    palette.failureText = palette.accent;
    return palette;
}

double contrastRatio(Rgb a, Rgb b) noexcept {
    const double aLuminance = relativeLuminance(a);
    const double bLuminance = relativeLuminance(b);
    const double lighter = std::max(aLuminance, bLuminance);
    const double darker = std::min(aLuminance, bLuminance);
    return (lighter + 0.05) / (darker + 0.05);
}

SelectionFill selectionFill(const PaletteColors& palette, bool highContrast) noexcept {
    if (highContrast) return {palette.selection, 1.0f};
    constexpr float kCalmAlpha = 0.10f;
    constexpr float kAlphaStep = 0.02f;
    constexpr int kMaxRiseSteps = 5; // never beyond 0.20 - the wash stays calm
    const double ground = std::max(relativeLuminance(palette.background), 1.0e-4);
    const auto reads = [&](Rgb source, float alpha) {
        const double painted = relativeLuminance(blend(source, palette.background, alpha));
        return std::abs(painted - ground) / ground >= kMinimumSelectionWashWeber;
    };
    if (reads(palette.selection, kCalmAlpha)) return {palette.selection, kCalmAlpha};
    for (int step = 0; step <= kMaxRiseSteps; ++step) {
        const float alpha = kCalmAlpha + static_cast<float>(step) * kAlphaStep;
        if (reads(palette.foreground, alpha)) return {palette.foreground, alpha};
    }
    return {palette.foreground, kCalmAlpha + kMaxRiseSteps * kAlphaStep};
}

Rgb readableOn(Rgb background, Rgb preferred, Rgb fallback) noexcept {
    if (contrastRatio(preferred, background) >= kMinimumTextContrastRatio) return preferred;
    if (contrastRatio(fallback, background) >= kMinimumTextContrastRatio) return fallback;
    return contrastingBlackWhite(background);
}

bool accentOutContrastsMuted(Rgb accent, Rgb muted, Rgb ground) noexcept {
    // AW7: the primary cap's accent is the bar's one emphasis only while it
    // reads stronger than the muted secondary keys on the same keycap
    // ground. A dark accent on a light preset can measure below muted and
    // invert the hierarchy; the caller then keeps foreground (the strongest
    // text token) instead of a weaker "emphasis".
    return contrastRatio(accent, ground) >= contrastRatio(muted, ground);
}

} // namespace tapir::render
