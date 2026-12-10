#include "render_palette.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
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
        const Rgb mutedSurfaces[]{palette.background, palette.surface,
                                  blend(palette.surface, palette.background, 0.55)};
        // Foreground is corrected first, against the same surfaces: muted
        // and accent then walk toward a foreground that itself reads
        // everywhere they render, and selection/status text (both the
        // foreground token) inherit the guarantee. Every builtin preset
        // foreground already clears these spans and stays verbatim.
        palette.foreground = correctedForeground(palette.foreground, mutedSurfaces);
        palette.selectionForeground = palette.foreground;
        palette.muted =
            correctedTextColor(palette.foreground, mutedSurfaces, palette.muted);
        // Accent is text too: matched characters, the active pill label and
        // the pin glyph sit on the background, on the 0.10-alpha selection
        // fill over it (selected row, pill), and on the 0.05 hover fill; the
        // letter-tile glyph sits on surface. Correcting the token itself
        // also only strengthens its graphic uses (caret, selection bars,
        // scroll thumb), which share the hue either way.
        const Rgb accentSurfaces[]{palette.background, palette.surface,
                                   blend(palette.selection, palette.background, 0.10),
                                   blend(palette.selection, palette.background, 0.05)};
        palette.accent =
            correctedTextColor(palette.foreground, accentSurfaces, palette.accent);
        // Ghost completion reads as a step from the corrected muted toward
        // the foreground (0.35 foreground share — clearly dimmer than typed
        // text, still above the corrected floor on every preset); the status
        // sentence is full-strength foreground. Both derive from the
        // corrected tokens, never literals.
        palette.ghostText = blend(palette.muted, palette.foreground, 0.65);
        palette.statusText = palette.foreground;
        return palette;
    }

    PaletteColors palette;
    palette.background = system.window;
    palette.foreground =
        readableOn(palette.background, system.windowText, contrastingBlackWhite(palette.background));
    palette.accent =
        readableOn(palette.background, system.highlight, palette.foreground);
    palette.surface = system.buttonFace;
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
    palette.statusText = palette.foreground;
    return palette;
}

double contrastRatio(Rgb a, Rgb b) noexcept {
    const double aLuminance = relativeLuminance(a);
    const double bLuminance = relativeLuminance(b);
    const double lighter = std::max(aLuminance, bLuminance);
    const double darker = std::min(aLuminance, bLuminance);
    return (lighter + 0.05) / (darker + 0.05);
}

Rgb readableOn(Rgb background, Rgb preferred, Rgb fallback) noexcept {
    if (contrastRatio(preferred, background) >= kMinimumTextContrastRatio) return preferred;
    if (contrastRatio(fallback, background) >= kMinimumTextContrastRatio) return fallback;
    return contrastingBlackWhite(background);
}

} // namespace tapir::render
