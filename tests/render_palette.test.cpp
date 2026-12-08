#include <doctest.h>

#include "render_palette.h"

using tapir::Rgb;
using tapir::Settings;
using tapir::render::PaletteColors;
using tapir::render::SystemPalette;
using tapir::render::contrastRatio;
using tapir::render::effectivePalette;
using tapir::render::kMinimumTextContrastRatio;
using tapir::render::readableOn;

namespace {

Rgb rgb(int r, int g, int b) noexcept {
    return Rgb{static_cast<std::uint8_t>(r), static_cast<std::uint8_t>(g),
               static_cast<std::uint8_t>(b)};
}

SystemPalette highContrastBlack() noexcept {
    SystemPalette system;
    system.window = rgb(0, 0, 0);
    system.windowText = rgb(255, 255, 255);
    system.highlight = rgb(255, 255, 0);
    system.highlightText = rgb(0, 0, 0);
    system.buttonFace = rgb(0, 0, 0);
    return system;
}

SystemPalette highContrastWhite() noexcept {
    SystemPalette system;
    system.window = rgb(255, 255, 255);
    system.windowText = rgb(0, 0, 0);
    system.highlight = rgb(0, 0, 255);
    system.highlightText = rgb(255, 255, 255);
    system.buttonFace = rgb(255, 255, 255);
    return system;
}

void checkReadable(Rgb foreground, Rgb background, const char* what) {
    CAPTURE(what);
    CHECK(contrastRatio(foreground, background) >= kMinimumTextContrastRatio);
}

} // namespace

TEST_CASE("non high contrast returns the configured theme unchanged") {
    Settings::Theme theme;
    theme.background = rgb(1, 2, 3);
    theme.foreground = rgb(4, 5, 6);
    theme.accent = rgb(7, 8, 9);
    theme.muted = rgb(10, 11, 12);
    theme.surface = rgb(13, 14, 15);
    theme.selection = rgb(16, 17, 18);

    const PaletteColors palette = effectivePalette(theme, false, highContrastBlack());

    CHECK(palette.background == theme.background);
    CHECK(palette.foreground == theme.foreground);
    CHECK(palette.accent == theme.accent);
    CHECK(palette.muted == theme.muted);
    CHECK(palette.surface == theme.surface);
    CHECK(palette.selection == theme.selection);
    CHECK(palette.selectionForeground == theme.foreground);
}

TEST_CASE("high contrast maps the Windows system palette") {
    const SystemPalette system = highContrastBlack();
    const PaletteColors palette = effectivePalette(Settings::Theme{}, true, system);

    CHECK(palette.background == system.window);                 // COLOR_WINDOW
    CHECK(palette.foreground == system.windowText);             // COLOR_WINDOWTEXT
    CHECK(palette.selection == system.highlight);               // COLOR_HIGHLIGHT
    CHECK(palette.selectionForeground == system.highlightText); // COLOR_HIGHLIGHTTEXT
    CHECK(palette.surface == system.buttonFace);                // COLOR_BTNFACE
    CHECK(palette.accent == system.highlight);                  // readable accent source
    CHECK(palette.muted != palette.foreground);                 // muted derivative
    CHECK(palette.muted != palette.background);                 // ... that remains readable
}

TEST_CASE("high contrast keeps text contrast at WCAG 4.5:1") {
    for (const SystemPalette& system : {highContrastBlack(), highContrastWhite()}) {
        const PaletteColors p = effectivePalette(Settings::Theme{}, true, system);

        // Result rows and selected rows.
        checkReadable(p.foreground, p.background, "row text on window");
        checkReadable(p.selectionForeground, p.selection, "selected row on highlight");
        checkReadable(p.muted, p.background, "row subtitles on window");
        checkReadable(p.muted, p.background, "section headers on window");
        checkReadable(p.muted, p.background, "footer hints on window");
        checkReadable(p.muted, p.background, "placeholder on window");
        checkReadable(p.accent, p.background, "match/caret accents on window");
        checkReadable(tapir::render::readableOn(p.surface, p.foreground, p.background),
                      p.surface, "keycaps on button face");
    }
}

TEST_CASE("contrastRatio uses WCAG relative luminance") {
    const Rgb black = rgb(0, 0, 0);
    const Rgb white = rgb(255, 255, 255);
    CHECK(contrastRatio(black, white) == doctest::Approx(21.0));
    CHECK(contrastRatio(black, black) == doctest::Approx(1.0));
    CHECK(contrastRatio(white, white) == doctest::Approx(1.0));
    CHECK(contrastRatio(rgb(118, 118, 118), white) >= kMinimumTextContrastRatio);
    CHECK(contrastRatio(rgb(119, 119, 119), white) < kMinimumTextContrastRatio);
}

TEST_CASE("readableOn prefers readable colors then uses a high contrast fallback") {
    const Rgb white = rgb(255, 255, 255);
    const Rgb black = rgb(0, 0, 0);
    const Rgb gray = rgb(119, 119, 119);
    CHECK(readableOn(white, black, gray) == black);
    CHECK(readableOn(white, gray, black) == black); // preferred too weak, fallback readable
    CHECK(readableOn(white, gray, gray) == black);  // neither works, strongest fallback
}

TEST_CASE("muted stays derived from foreground while preserving contrast") {
    const PaletteColors p = effectivePalette(Settings::Theme{}, true, highContrastWhite());
    CHECK(p.muted != p.foreground);
    CHECK(p.muted != p.background);
    CHECK(contrastRatio(p.muted, p.background) >= kMinimumTextContrastRatio);
}
