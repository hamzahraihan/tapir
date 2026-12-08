#include "render_palette.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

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

Rgb contrastSafeMuted(Rgb foreground, Rgb background) noexcept {
    if (contrastRatio(foreground, background) < kMinimumTextContrastRatio) {
        return readableOn(background, foreground, contrastingBlackWhite(background));
    }

    // Start visibly muted but keep text-grade contrast. Walk back toward the
    // foreground only as far as the 4.5:1 requirement demands.
    constexpr double kStartForegroundWeight = 0.55;
    constexpr int kSteps = 20;
    Rgb candidate = blend(foreground, background, kStartForegroundWeight);
    if (contrastRatio(candidate, background) >= kMinimumTextContrastRatio) return candidate;

    for (int step = 1; step <= kSteps; ++step) {
        const double weight =
            kStartForegroundWeight + (1.0 - kStartForegroundWeight) *
                                         (static_cast<double>(step) / kSteps);
        candidate = blend(foreground, background, weight);
        if (contrastRatio(candidate, background) >= kMinimumTextContrastRatio) return candidate;
    }
    return readableOn(background, foreground, contrastingBlackWhite(background));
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
    if (!highContrast) return themePalette(theme);

    PaletteColors palette;
    palette.background = system.window;
    palette.foreground =
        readableOn(palette.background, system.windowText, contrastingBlackWhite(palette.background));
    palette.accent =
        readableOn(palette.background, system.highlight, palette.foreground);
    palette.muted = contrastSafeMuted(palette.foreground, palette.background);
    palette.surface = system.buttonFace;
    palette.selection = system.highlight;
    palette.selectionForeground = readableOn(palette.selection, system.highlightText,
                                             contrastingBlackWhite(palette.selection));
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
