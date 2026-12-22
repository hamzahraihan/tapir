#include <doctest.h>

#include <cmath>

#include "render_palette.h"
#include "themes.h"

using tapir::Rgb;
using tapir::Settings;
using tapir::render::PaletteColors;
using tapir::render::SystemPalette;
using tapir::render::contrastRatio;
using tapir::render::effectiveBackdropOpacity;
using tapir::render::effectivePalette;
using tapir::render::kCorrectedTextContrastRatio;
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

// Non-HC corrected text is drawn as a 0.95-alpha tint over the DWM acrylic
// backdrop, so correction targets 4.6:1 on the raw surfaces to keep the
// composited result at or above 4.5:1.
void checkCorrectedReadable(Rgb foreground, Rgb background, const char* what) {
    CAPTURE(what);
    CHECK(contrastRatio(foreground, background) >= kCorrectedTextContrastRatio);
}

double relativeLuminance(Rgb color) noexcept {
    const auto channel = [](std::uint8_t value) {
        const double s = static_cast<double>(value) / 255.0;
        return s <= 0.04045 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * channel(color.r) + 0.7152 * channel(color.g) + 0.0722 * channel(color.b);
}

// Alpha-composite `over` at `alpha` onto `under`, per channel — the effective
// color of the 0.10-alpha selection fill (and 0.05 hover fill) over the popup
// background, which is what accent text actually sits on in those states.
Rgb blendOver(Rgb over, Rgb under, double alpha) noexcept {
    const auto channel = [&](std::uint8_t o, std::uint8_t u) {
        const double value = alpha * static_cast<double>(o) + (1.0 - alpha) * static_cast<double>(u);
        return static_cast<std::uint8_t>(std::lround(value));
    };
    return Rgb{channel(over.r, under.r), channel(over.g, under.g), channel(over.b, under.b)};
}

} // namespace

TEST_CASE("non high contrast preserves a readable configured muted unchanged") {
    // Catppuccin-dark shaped theme: the configured muted already clears 4.5:1
    // on both background and surface, so nothing may be corrected.
    Settings::Theme theme;
    theme.background = rgb(0x2b, 0x2b, 0x2b);
    theme.foreground = rgb(0xcd, 0xd6, 0xf4);
    theme.accent = rgb(0xcb, 0xa6, 0xf7);
    theme.muted = rgb(0xa6, 0xad, 0xc8);
    theme.surface = rgb(0x31, 0x32, 0x44);
    theme.selection = rgb(0xcb, 0xa6, 0xf7);
    // Opaque tint: spans are exactly the solid surfaces this test is
    // about. At the 0.95 default the Z3 worst-case correction may adjust
    // muted against backdrop extremes (covered by the Z3 boundary test).
    theme.backdropOpacity = 1.0f;
    REQUIRE(contrastRatio(theme.muted, theme.background) >= kMinimumTextContrastRatio);
    REQUIRE(contrastRatio(theme.muted, theme.surface) >= kMinimumTextContrastRatio);

    const PaletteColors palette = effectivePalette(theme, false, highContrastBlack());

    CHECK(palette.background == theme.background);
    CHECK(palette.foreground == theme.foreground);
    CHECK(palette.accent == theme.accent);
    CHECK(palette.muted == theme.muted);
    CHECK(palette.surface == theme.surface);
    CHECK(palette.selection == theme.selection);
    CHECK(palette.selectionForeground == theme.foreground);
}

TEST_CASE("non high contrast corrects an unreadable muted and keeps other fields") {
    // The old shipped default muted on the default background/surface.
    Settings::Theme theme;
    theme.background = rgb(0x2b, 0x2b, 0x2b);
    theme.foreground = rgb(0xcd, 0xd6, 0xf4);
    theme.accent = rgb(0xcb, 0xa6, 0xf7);
    theme.muted = rgb(0x6c, 0x70, 0x86);
    theme.surface = rgb(0x31, 0x32, 0x44);
    theme.selection = rgb(0xcb, 0xa6, 0xf7);
    // Opaque tint: this test is about the muted correction. At the default
    // 0.95 the AP1 query-selection wash's worst-case backdrop extreme now
    // also corrects the foreground (the guarantee the wash models), which
    // is covered by the wash test - at 1.0 the solid wash still reads
    // (4.68:1), so the foreground stays verbatim here.
    theme.backdropOpacity = 1.0f;
    REQUIRE(contrastRatio(theme.muted, theme.background) < kMinimumTextContrastRatio);

    const PaletteColors palette = effectivePalette(theme, false, highContrastBlack());

    CHECK(palette.background == theme.background);
    CHECK(palette.foreground == theme.foreground);
    CHECK(palette.accent == theme.accent);
    CHECK(palette.surface == theme.surface);
    CHECK(palette.selection == theme.selection);
    CHECK(palette.selectionForeground == theme.foreground);
    CHECK(palette.muted != theme.muted);
    checkReadable(palette.muted, palette.background, "corrected muted on background");
    checkReadable(palette.muted, palette.surface, "corrected muted on surface");
}

TEST_CASE("non high contrast corrects a muted that fails only on surface") {
    // Nord-dark preset values: muted clears background but not surface.
    Settings::Theme theme;
    theme.background = rgb(0x2e, 0x34, 0x40);
    theme.foreground = rgb(0xd8, 0xde, 0xe9);
    theme.accent = rgb(0x88, 0xc0, 0xd0);
    theme.muted = rgb(0xa0, 0xa8, 0xbd);
    theme.surface = rgb(0x3b, 0x42, 0x52);
    theme.selection = rgb(0x43, 0x4c, 0x5e);
    REQUIRE(contrastRatio(theme.muted, theme.background) >= kMinimumTextContrastRatio);
    REQUIRE(contrastRatio(theme.muted, theme.surface) < kMinimumTextContrastRatio);

    const PaletteColors palette = effectivePalette(theme, false, highContrastBlack());

    checkReadable(palette.muted, palette.background, "surface-corrected muted on background");
    checkReadable(palette.muted, palette.surface, "surface-corrected muted on surface");
}

TEST_CASE("effective muted clears WCAG AA on background and surface for every preset") {
    int index = 0;
    for (const auto& name : tapir::themes::builtinPresetNames()) {
        for (tapir::ThemeMode mode : {tapir::ThemeMode::Dark, tapir::ThemeMode::Light}) {
            CAPTURE(index);
            const auto preset = tapir::themes::builtinPalette(name, mode);
            REQUIRE(preset.has_value());

            Settings::Theme theme;
            theme.background = preset->background;
            theme.foreground = preset->foreground;
            theme.accent = preset->accent;
            theme.muted = preset->muted;
            theme.surface = preset->surface;
            theme.selection = preset->selection;

            const PaletteColors palette =
                effectivePalette(theme, false, highContrastBlack());
            checkCorrectedReadable(palette.muted, palette.background, "preset muted on background");
            checkCorrectedReadable(palette.muted, palette.surface, "preset muted on surface");
            // The details pane draws its surface at 0.55 alpha over the
            // solid background (render.cpp `detailsBackgroundAlpha`), so
            // muted label/footer text there sits on this blend.
            checkCorrectedReadable(palette.muted,
                                   blendOver(palette.surface, palette.background, 0.55),
                                   "preset muted on details-pane blend");
            // Selected/hovered row subtitles draw muted over the 0.10/0.05
            // selection fills over the background.
            checkCorrectedReadable(palette.muted,
                                   blendOver(palette.selection, palette.background, 0.10),
                                   "preset muted on selection fill");
            checkCorrectedReadable(palette.muted,
                                   blendOver(palette.selection, palette.background, 0.05),
                                   "preset muted on hover fill");
            ++index;
        }
    }
}

TEST_CASE("effective foreground clears corrected contrast on background, surface and details blend for every preset") {
    // Every builtin foreground already clears 4.6:1 on all three surfaces
    // (worst preset: 5.00:1 on surface), so correction must return it
    // verbatim — checked byte-for-byte against the preset value.
    int index = 0;
    for (const auto& name : tapir::themes::builtinPresetNames()) {
        for (tapir::ThemeMode mode : {tapir::ThemeMode::Dark, tapir::ThemeMode::Light}) {
            CAPTURE(index);
            const auto preset = tapir::themes::builtinPalette(name, mode);
            REQUIRE(preset.has_value());

            Settings::Theme theme;
            theme.background = preset->background;
            theme.foreground = preset->foreground;
            theme.accent = preset->accent;
            theme.muted = preset->muted;
            theme.surface = preset->surface;
            theme.selection = preset->selection;
            // Opaque tint (see muted-preservation test): verbatim is the
            // solid-span claim; 0.95-default worst-case behavior is the
            // Z3 boundary test's.
            theme.backdropOpacity = 1.0f;

            const PaletteColors palette =
                effectivePalette(theme, false, highContrastBlack());
            CHECK(palette.foreground == theme.foreground);
            CHECK(palette.selectionForeground == theme.foreground);
            checkCorrectedReadable(palette.foreground, palette.background,
                                   "preset foreground on background");
            checkCorrectedReadable(palette.foreground, palette.surface,
                                   "preset foreground on surface");
            checkCorrectedReadable(palette.foreground,
                                   blendOver(palette.surface, palette.background, 0.55),
                                   "preset foreground on details-pane blend");
            // Selected-row title (and search-selection text) draw foreground
            // over the 0.10 selection fill; hovered-row title over 0.05.
            checkCorrectedReadable(palette.foreground,
                                   blendOver(palette.selection, palette.background, 0.10),
                                   "preset foreground on selection fill");
            checkCorrectedReadable(palette.foreground,
                                   blendOver(palette.selection, palette.background, 0.05),
                                   "preset foreground on hover fill");
            // Menu-selected row labels draw foreground over the selection
            // fill composited on the menu card's surface.
            checkCorrectedReadable(palette.foreground,
                                   blendOver(palette.selection, palette.surface, 0.10),
                                   "preset foreground on menu-selected ground");
            ++index;
        }
    }
}

TEST_CASE("an unreadable foreground is corrected toward the pole that first clears every surface") {
    // Catppuccin-dark surfaces with the old shipped default muted as the
    // foreground: fails on background (2.91:1), surface (2.58:1) and the
    // details blend (2.73:1). Correction walks it toward white (the dark
    // surfaces' pole) only as far as 4.6:1 demands.
    Settings::Theme theme;
    theme.background = rgb(0x2b, 0x2b, 0x2b);
    theme.foreground = rgb(0x6c, 0x70, 0x88);
    theme.accent = rgb(0xcb, 0xa6, 0xf7);
    theme.muted = rgb(0xa6, 0xad, 0xc8);
    theme.surface = rgb(0x31, 0x32, 0x44);
    theme.selection = rgb(0x45, 0x47, 0x5a);
    const Rgb detailsBlend = blendOver(theme.surface, theme.background, 0.55);
    REQUIRE(contrastRatio(theme.foreground, theme.background) < kCorrectedTextContrastRatio);
    REQUIRE(contrastRatio(theme.foreground, theme.surface) < kCorrectedTextContrastRatio);
    REQUIRE(contrastRatio(theme.foreground, detailsBlend) < kCorrectedTextContrastRatio);

    const PaletteColors palette = effectivePalette(theme, false, highContrastBlack());
    CHECK(palette.foreground != theme.foreground);
    CHECK(palette.selectionForeground == palette.foreground);
    checkCorrectedReadable(palette.foreground, palette.background,
                           "corrected foreground on background");
    checkCorrectedReadable(palette.foreground, palette.surface,
                           "corrected foreground on surface");
    checkCorrectedReadable(palette.foreground, detailsBlend,
                           "corrected foreground on details blend");
}

TEST_CASE("foreground is corrected against the selection-fill surfaces it draws on") {
    // Custom theme whose foreground clears background/surface/details blend
    // but fails on the 0.10-alpha selection fill (selected-row title,
    // search-selection text) at 4.09:1.
    Settings::Theme theme;
    theme.background = rgb(55, 253, 95);
    theme.foreground = rgb(27, 109, 12);
    theme.accent = rgb(30, 94, 201);
    theme.muted = rgb(72, 212, 26);
    theme.surface = rgb(43, 255, 108);
    theme.selection = rgb(28, 74, 201);
    const Rgb selectionFill = blendOver(theme.selection, theme.background, 0.10);
    const Rgb hoverFill = blendOver(theme.selection, theme.background, 0.05);
    const Rgb detailsBlend = blendOver(theme.surface, theme.background, 0.55);
    REQUIRE(contrastRatio(theme.foreground, theme.background) >= kCorrectedTextContrastRatio);
    REQUIRE(contrastRatio(theme.foreground, theme.surface) >= kCorrectedTextContrastRatio);
    REQUIRE(contrastRatio(theme.foreground, detailsBlend) >= kCorrectedTextContrastRatio);
    REQUIRE(contrastRatio(theme.foreground, selectionFill) < kCorrectedTextContrastRatio);

    const PaletteColors palette = effectivePalette(theme, false, highContrastBlack());
    CHECK(palette.foreground != theme.foreground);
    checkCorrectedReadable(palette.foreground, palette.background, "sel-corrected fg on background");
    checkCorrectedReadable(palette.foreground, palette.surface, "sel-corrected fg on surface");
    checkCorrectedReadable(palette.foreground, detailsBlend, "sel-corrected fg on details blend");
    checkCorrectedReadable(palette.foreground, selectionFill, "sel-corrected fg on selection fill");
    checkCorrectedReadable(palette.foreground, hoverFill, "sel-corrected fg on hover fill");
}

TEST_CASE("AP1 the query-selection wash is a corrected foreground ground") {
    // Selected query text draws over `selection` at 0.35 alpha on the
    // background (render.cpp textSelection). The palette models that ground -
    // plus its worst-case backdrop extremes below 1.0 - so the corrected
    // foreground clears the floor on it for every preset at every opacity.
    const Rgb black{0, 0, 0};
    const Rgb white{255, 255, 255};
    for (const float configured : {0.75f, 0.95f, 1.0f}) {
        const double opacity = effectiveBackdropOpacity(configured);
        int index = 0;
        for (const auto& name : tapir::themes::builtinPresetNames()) {
            for (tapir::ThemeMode mode : {tapir::ThemeMode::Dark, tapir::ThemeMode::Light}) {
                CAPTURE(configured);
                CAPTURE(index);
                const auto preset = tapir::themes::builtinPalette(name, mode);
                REQUIRE(preset.has_value());
                Settings::Theme theme;
                theme.background = preset->background;
                theme.foreground = preset->foreground;
                theme.accent = preset->accent;
                theme.muted = preset->muted;
                theme.surface = preset->surface;
                theme.selection = preset->selection;
                theme.backdropOpacity = configured;
                const PaletteColors palette =
                    effectivePalette(theme, false, highContrastBlack());
                const Rgb wash = blendOver(palette.selection, palette.background, 0.35);
                checkCorrectedReadable(palette.foreground, wash,
                                       "preset foreground on query wash");
                checkCorrectedReadable(palette.foreground, blendOver(wash, black, opacity),
                                       "preset foreground on query wash over black");
                checkCorrectedReadable(palette.foreground, blendOver(wash, white, opacity),
                                       "preset foreground on query wash over white");
                ++index;
            }
        }
    }
    // The shipped default theme (selection == accent) sits right at the edge:
    // its foreground reads on the opaque wash (4.68:1), so at opacity 1.0 it
    // stays verbatim; below 1.0 the extreme blends force a correction.
    Settings::Theme theme;
    theme.background = rgb(0x2b, 0x2b, 0x2b);
    theme.foreground = rgb(0xcd, 0xd6, 0xf4);
    theme.accent = rgb(0xcb, 0xa6, 0xf7);
    theme.muted = rgb(0xa6, 0xad, 0xc8);
    theme.surface = rgb(0x31, 0x32, 0x44);
    theme.selection = rgb(0xcb, 0xa6, 0xf7);
    theme.backdropOpacity = 1.0f;
    const PaletteColors palette = effectivePalette(theme, false, highContrastBlack());
    CHECK(palette.foreground == theme.foreground);
    checkCorrectedReadable(palette.foreground,
                           blendOver(palette.selection, palette.background, 0.35),
                           "default foreground on opaque wash");
}

TEST_CASE("ghost text stays at the corrected floor on every preset, derived verbatim") {
    // Ghost completion draws only in the search row, on the background.
    // Every preset's derived blend (0.85 muted, AV1) already clears 4.6:1
    // there, so the floor must return it unchanged.
    int index = 0;
    for (const auto& name : tapir::themes::builtinPresetNames()) {
        for (tapir::ThemeMode mode : {tapir::ThemeMode::Dark, tapir::ThemeMode::Light}) {
            CAPTURE(index);
            const auto preset = tapir::themes::builtinPalette(name, mode);
            REQUIRE(preset.has_value());

            Settings::Theme theme;
            theme.background = preset->background;
            theme.foreground = preset->foreground;
            theme.accent = preset->accent;
            theme.muted = preset->muted;
            theme.surface = preset->surface;
            theme.selection = preset->selection;

            const PaletteColors palette =
                effectivePalette(theme, false, highContrastBlack());
            CHECK(palette.ghostText == blendOver(palette.muted, palette.foreground, 0.85));
            checkCorrectedReadable(palette.ghostText, palette.background,
                                   "preset ghost on background");
            ++index;
        }
    }
}

TEST_CASE("ghost text is walked toward the foreground when the derived blend fails the floor") {
    // Custom theme: corrected muted and foreground each clear the
    // background, but their 0.85 blend still fails it.
    Settings::Theme theme;
    theme.background = rgb(54, 72, 42);
    theme.foreground = rgb(232, 137, 154);
    theme.accent = rgb(132, 60, 35);
    theme.muted = rgb(12, 204, 177);
    theme.surface = rgb(2, 69, 0);
    theme.selection = rgb(85, 24, 83);
    theme.backdropOpacity = 1.0f; // solid-span floor walk (see above)

    const PaletteColors palette = effectivePalette(theme, false, highContrastBlack());
    const Rgb derived = blendOver(palette.muted, palette.foreground, 0.85);
    REQUIRE(contrastRatio(derived, palette.background) < kCorrectedTextContrastRatio);
    CHECK(palette.ghostText != derived);
    checkCorrectedReadable(palette.ghostText, palette.background, "floored ghost on background");
}

TEST_CASE("high contrast foreground clears the button-face surface too") {
    // HC foreground text draws on COLOR_BTNFACE (details body, menu card,
    // command bar), not only on COLOR_WINDOW. A windowText that reads on
    // the window (5.93:1) can fail on a differing button face (1.33:1).
    SystemPalette system = highContrastWhite();
    system.windowText = rgb(100, 100, 100);
    system.buttonFace = rgb(0x77, 0x77, 0x77);
    REQUIRE(contrastRatio(system.windowText, system.window) >= kMinimumTextContrastRatio);
    REQUIRE(contrastRatio(system.windowText, system.buttonFace) < kMinimumTextContrastRatio);

    const PaletteColors palette = effectivePalette(Settings::Theme{}, true, system);
    CHECK(palette.foreground != system.windowText);
    checkReadable(palette.foreground, palette.background, "HC foreground on window");
    checkReadable(palette.foreground, palette.surface, "HC foreground on button face");

    // Stock palettes (button face == window) keep the windowText verbatim.
    for (const SystemPalette& stock : {highContrastBlack(), highContrastWhite()}) {
        const PaletteColors p = effectivePalette(Settings::Theme{}, true, stock);
        CHECK(p.foreground == stock.windowText);
    }
}

TEST_CASE("foreground is corrected against the menu-selected ground too") {
    // Foreground clears every modeled span but fails on
    // blend(selection, surface, 0.10) — the ground under menu-selected row
    // labels — at 4.40:1. Only the foreground span extends there; the
    // accent bar on that ground stays a graphic, not text.
    Settings::Theme theme;
    theme.background = rgb(100, 15, 14);
    theme.foreground = rgb(225, 173, 61);
    theme.accent = rgb(71, 157, 146);
    theme.muted = rgb(193, 115, 243);
    theme.surface = rgb(128, 15, 42);
    theme.selection = rgb(227, 186, 109);
    const Rgb menuGround = blendOver(theme.selection, theme.surface, 0.10);
    REQUIRE(contrastRatio(theme.foreground, theme.background) >= kCorrectedTextContrastRatio);
    REQUIRE(contrastRatio(theme.foreground, theme.surface) >= kCorrectedTextContrastRatio);
    REQUIRE(contrastRatio(theme.foreground, blendOver(theme.surface, theme.background, 0.55)) >=
            kCorrectedTextContrastRatio);
    REQUIRE(contrastRatio(theme.foreground, blendOver(theme.selection, theme.background, 0.10)) >=
            kCorrectedTextContrastRatio);
    REQUIRE(contrastRatio(theme.foreground, blendOver(theme.selection, theme.background, 0.05)) >=
            kCorrectedTextContrastRatio);
    REQUIRE(contrastRatio(theme.foreground, menuGround) < kCorrectedTextContrastRatio);

    const PaletteColors palette = effectivePalette(theme, false, highContrastBlack());
    CHECK(palette.foreground != theme.foreground);
    checkCorrectedReadable(palette.foreground, menuGround, "menu-ground-corrected fg");
    checkCorrectedReadable(palette.foreground, palette.background, "menu-ground fg on background");
    checkCorrectedReadable(palette.foreground, palette.surface, "menu-ground fg on surface");
}

TEST_CASE("the failure text token is distinct from accent yet corrected") {
    // AA7.2: failures draw in a token distinct from the accent (derived
    // from it, never a literal), still clearing corrected contrast.
    Settings::Theme theme;
    theme.background = rgb(0xec, 0xef, 0xf4);
    theme.foreground = rgb(0x2e, 0x34, 0x40);
    theme.accent = rgb(0x5e, 0x81, 0xac);
    theme.muted = rgb(0x4c, 0x56, 0x6a);
    theme.surface = rgb(0xe5, 0xe9, 0xf0);
    theme.selection = rgb(0xd8, 0xde, 0xe9);
    const PaletteColors corrected = effectivePalette(theme, false, highContrastBlack());
    CHECK(corrected.accent != theme.accent);
    CHECK(corrected.failureText != corrected.accent);
    checkCorrectedReadable(corrected.failureText, corrected.background,
                           "failure text on corrected-accent theme");
    checkCorrectedReadable(corrected.failureText, corrected.surface,
                           "failure text on corrected surface");

    Settings::Theme readable;
    readable.background = rgb(0x2b, 0x2b, 0x2b);
    readable.foreground = rgb(0xcd, 0xd6, 0xf4);
    readable.accent = rgb(0xcb, 0xa6, 0xf7);
    readable.muted = rgb(0xa6, 0xad, 0xc8);
    readable.surface = rgb(0x31, 0x32, 0x44);
    readable.selection = rgb(0xcb, 0xa6, 0xf7);
    const PaletteColors preserved = effectivePalette(readable, false, highContrastBlack());
    CHECK(preserved.failureText != preserved.accent);
    checkCorrectedReadable(preserved.failureText, preserved.background,
                           "failure text on readable-accent theme");
    checkCorrectedReadable(preserved.failureText, preserved.surface,
                           "failure text on readable surface");
}

TEST_CASE("AB9a custom accent at the failure red still yields a distinct failure token") {
    // Accent ≈ DC3232 (the failure red itself): the degenerate guard must
    // not collapse failureText back onto the accent when a distinct,
    // contrast-passing red-shifted candidate exists (custom themes carry
    // no dual-extreme guarantee, but distinctness at >= 4.6 on the solid
    // grounds is by construction where a candidate clears).
    Settings::Theme theme;
    theme.background = rgb(0x2b, 0x2b, 0x2b);
    theme.foreground = rgb(0xcd, 0xd6, 0xf4);
    theme.accent = rgb(0xdc, 0x32, 0x32);
    theme.muted = rgb(0xa6, 0xad, 0xc8);
    theme.surface = rgb(0x31, 0x32, 0x44);
    theme.selection = rgb(0xcb, 0xa6, 0xf7);
    const PaletteColors palette = effectivePalette(theme, false, highContrastBlack());
    CHECK(palette.failureText != palette.accent);
    checkCorrectedReadable(palette.failureText, palette.background,
                           "failure text on DC3232-accent background");
    checkCorrectedReadable(palette.failureText, palette.surface,
                           "failure text on DC3232-accent surface");
}

TEST_CASE("AA7.2 repair sweep: distinct failureText clears 4.6 on every preset at every opacity") {
    // T1: all shipped presets x {0.75, 0.85, 0.95, 0.99, 1.0} — the
    // failure token must be distinct from accent AND clear corrected
    // contrast on its grounds (solid surfaces plus, below 1.0, the
    // worst-case black/white backdrop extremes at effective opacity).
    const Rgb black{0, 0, 0};
    const Rgb white{255, 255, 255};
    for (const float configured : {0.75f, 0.85f, 0.95f, 0.99f, 1.0f}) {
        const double opacity = effectiveBackdropOpacity(configured);
        const auto overBackdrop = [&](Rgb surface, Rgb backdrop) {
            return blendOver(surface, backdrop, opacity);
        };
        int index = 0;
        for (const auto& name : tapir::themes::builtinPresetNames()) {
            for (tapir::ThemeMode mode : {tapir::ThemeMode::Dark, tapir::ThemeMode::Light}) {
                CAPTURE(configured);
                CAPTURE(index);
                const auto preset = tapir::themes::builtinPalette(name, mode);
                REQUIRE(preset.has_value());
                Settings::Theme theme;
                theme.background = preset->background;
                theme.foreground = preset->foreground;
                theme.accent = preset->accent;
                theme.muted = preset->muted;
                theme.surface = preset->surface;
                theme.selection = preset->selection;
                theme.backdropOpacity = configured;
                const PaletteColors palette =
                    effectivePalette(theme, false, highContrastBlack());
                CHECK(palette.failureText != palette.accent);
                const Rgb grounds[] = {
                    overBackdrop(palette.background, black),
                    overBackdrop(palette.background, white),
                    overBackdrop(palette.surface, black),
                    overBackdrop(palette.surface, white),
                };
                for (const Rgb ground : grounds) {
                    CAPTURE(contrastRatio(palette.failureText, ground));
                    CHECK(contrastRatio(palette.failureText, ground) >=
                          kCorrectedTextContrastRatio);
                }
                ++index;
            }
        }
    }
}

TEST_CASE("the failure text token maps to the accent in high contrast") {
    for (const SystemPalette& system : {highContrastBlack(), highContrastWhite()}) {
        const PaletteColors palette = effectivePalette(Settings::Theme{}, true, system);
        CHECK(palette.failureText == palette.accent);
        checkReadable(palette.failureText, palette.background, "HC failure text on window");
    }
}

TEST_CASE("effective accent clears WCAG AA as text on every preset surface") {
    // Accent is drawn as text: matched characters and the active pill label
    // (background, and the 0.10-alpha selection fill over it on selected
    // rows / in the pill; 0.05 hover fill likewise), the pin glyph, and the
    // letter-tile glyph on surface.
    int index = 0;
    for (const auto& name : tapir::themes::builtinPresetNames()) {
        for (tapir::ThemeMode mode : {tapir::ThemeMode::Dark, tapir::ThemeMode::Light}) {
            CAPTURE(index);
            const auto preset = tapir::themes::builtinPalette(name, mode);
            REQUIRE(preset.has_value());

            Settings::Theme theme;
            theme.background = preset->background;
            theme.foreground = preset->foreground;
            theme.accent = preset->accent;
            theme.muted = preset->muted;
            theme.surface = preset->surface;
            theme.selection = preset->selection;

            const PaletteColors palette =
                effectivePalette(theme, false, highContrastBlack());
            checkCorrectedReadable(palette.accent, palette.background, "preset accent on background");
            checkCorrectedReadable(palette.accent, palette.surface, "preset accent on surface");
            checkCorrectedReadable(palette.accent, blendOver(palette.selection, palette.background, 0.10),
                                   "preset accent on selection fill");
            checkCorrectedReadable(palette.accent, blendOver(palette.selection, palette.background, 0.05),
                                   "preset accent on hover fill");
            ++index;
        }
    }
}

TEST_CASE("an unreadable accent is corrected, a readable one preserved") {
    // Nord-light values: the preset accent fails on every surface.
    Settings::Theme theme;
    theme.background = rgb(0xec, 0xef, 0xf4);
    theme.foreground = rgb(0x2e, 0x34, 0x40);
    theme.accent = rgb(0x5e, 0x81, 0xac);
    theme.muted = rgb(0x4c, 0x56, 0x6a);
    theme.surface = rgb(0xe5, 0xe9, 0xf0);
    theme.selection = rgb(0xd8, 0xde, 0xe9);
    REQUIRE(contrastRatio(theme.accent, theme.background) < kMinimumTextContrastRatio);

    const PaletteColors corrected = effectivePalette(theme, false, highContrastBlack());
    CHECK(corrected.accent != theme.accent);
    checkReadable(corrected.accent, corrected.background, "corrected accent on background");
    checkReadable(corrected.accent, corrected.surface, "corrected accent on surface");
    checkReadable(corrected.accent, blendOver(corrected.selection, corrected.background, 0.10),
                  "corrected accent on selection fill");

    // Catppuccin-dark shaped theme: the configured accent already clears
    // every surface, so it comes back verbatim.
    Settings::Theme readable;
    readable.background = rgb(0x2b, 0x2b, 0x2b);
    readable.foreground = rgb(0xcd, 0xd6, 0xf4);
    readable.accent = rgb(0xcb, 0xa6, 0xf7);
    readable.muted = rgb(0xa6, 0xad, 0xc8);
    readable.surface = rgb(0x31, 0x32, 0x44);
    readable.selection = rgb(0xcb, 0xa6, 0xf7);
    const PaletteColors preserved = effectivePalette(readable, false, highContrastBlack());
    CHECK(preserved.accent == readable.accent);
}

TEST_CASE("muted is corrected against the blended details-pane surface") {
    // Cross-hue custom theme: the 0.55-alpha surface-over-background blend
    // (150,106,115) has luminance below both endpoint luminances, so a
    // muted that clears both solid surfaces (4.70:1 and 6.15:1) still fails
    // on the blend the details pane actually draws (3.23:1, uncorrected).
    Settings::Theme theme;
    theme.background = rgb(0xff, 0x00, 0xff);
    theme.foreground = rgb(0x00, 0x00, 0x00);
    theme.accent = rgb(0x00, 0x00, 0x00);
    theme.muted = rgb(0x28, 0x28, 0x28);
    theme.surface = rgb(0x40, 0xc0, 0x00);
    theme.selection = rgb(0x00, 0x00, 0x00);
    // Opaque tint: this cross-hue custom theme is the documented case
    // where dual-extreme 4.6 is impossible (spec §4.2); pin to solid
    // spans to test the details-blend correction itself.
    theme.backdropOpacity = 1.0f;
    const Rgb detailsBlend = blendOver(theme.surface, theme.background, 0.55);
    REQUIRE(contrastRatio(theme.muted, theme.background) >= kCorrectedTextContrastRatio);
    REQUIRE(contrastRatio(theme.muted, theme.surface) >= kCorrectedTextContrastRatio);
    REQUIRE(contrastRatio(theme.muted, detailsBlend) < kCorrectedTextContrastRatio);

    const PaletteColors palette = effectivePalette(theme, false, highContrastBlack());
    checkCorrectedReadable(palette.muted, palette.background, "details-corrected muted on background");
    checkCorrectedReadable(palette.muted, palette.surface, "details-corrected muted on surface");
    checkCorrectedReadable(palette.muted, detailsBlend, "details-corrected muted on details blend");
}

TEST_CASE("high contrast muted also clears the button-face surface") {
    // HC `surface` is COLOR_BTNFACE, which need not match COLOR_WINDOW: a
    // muted derived against the window color alone can fail on button face
    // (details pane and tiles draw muted text there).
    SystemPalette system = highContrastWhite();
    system.buttonFace = rgb(0x77, 0x77, 0x77);
    const PaletteColors palette = effectivePalette(Settings::Theme{}, true, system);
    CHECK(palette.surface == system.buttonFace);
    CHECK(palette.muted != palette.foreground);
    checkReadable(palette.muted, palette.background, "HC muted on window");
    checkReadable(palette.muted, palette.surface, "HC muted on button face");

    // The stock black/white HC palettes keep clearing their surface too.
    for (const SystemPalette& stock : {highContrastBlack(), highContrastWhite()}) {
        const PaletteColors p = effectivePalette(Settings::Theme{}, true, stock);
        checkReadable(p.muted, p.surface, "stock HC muted on button face");
    }
}

TEST_CASE("high contrast accent is corrected against the button-face surface") {
    // The accent (letter-tile glyph) draws on COLOR_BTNFACE in HC. A
    // highlight that reads on the window (5.93:1) can fail on a differing
    // button face (1.33:1); the accent must clear both at 4.5:1.
    SystemPalette system = highContrastWhite();
    system.highlight = rgb(100, 100, 100);
    system.buttonFace = rgb(0x77, 0x77, 0x77);
    REQUIRE(contrastRatio(system.highlight, system.window) >= kMinimumTextContrastRatio);
    REQUIRE(contrastRatio(system.highlight, system.buttonFace) < kMinimumTextContrastRatio);

    const PaletteColors palette = effectivePalette(Settings::Theme{}, true, system);
    CHECK(palette.accent != system.highlight);
    checkReadable(palette.accent, palette.background, "HC accent on window");
    checkReadable(palette.accent, palette.surface, "HC accent on button face");

    // Stock palettes (button face == window) keep the highlight verbatim.
    for (const SystemPalette& stock : {highContrastBlack(), highContrastWhite()}) {
        const PaletteColors p = effectivePalette(Settings::Theme{}, true, stock);
        CHECK(p.accent == stock.highlight);
    }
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

TEST_CASE("AW7 the primary cap keeps its accent only while it out-contrasts muted") {
    using tapir::render::accentOutContrastsMuted;
    const Rgb lightGround = rgb(255, 255, 255);
    // A strong accent beats a mid gray on the light ground: accent stays.
    CHECK(accentOutContrastsMuted(rgb(0, 0, 0), rgb(120, 120, 120), lightGround));
    // Nord-light's dark accent measures below muted on white: foreground.
    CHECK_FALSE(
        accentOutContrastsMuted(rgb(94, 129, 172), rgb(76, 86, 106), lightGround));
    // On a dark ground the bright accent wins.
    CHECK(accentOutContrastsMuted(rgb(136, 192, 208), rgb(120, 120, 120),
                                  rgb(20, 20, 20)));
    // A tie keeps the accent - never demote the emphasis without cause.
    CHECK(accentOutContrastsMuted(rgb(76, 86, 106), rgb(76, 86, 106), lightGround));
}

TEST_CASE("ghost text sits between muted and foreground, status text is foreground") {
    // Default catppuccin-dark shaped theme (see the preservation test above):
    // muted and foreground need no correction there.
    Settings::Theme theme;
    theme.background = rgb(0x2b, 0x2b, 0x2b);
    theme.foreground = rgb(0xcd, 0xd6, 0xf4);
    theme.accent = rgb(0xcb, 0xa6, 0xf7);
    theme.muted = rgb(0xa6, 0xad, 0xc8);
    theme.surface = rgb(0x31, 0x32, 0x44);
    theme.selection = rgb(0xcb, 0xa6, 0xf7);

    const PaletteColors palette = effectivePalette(theme, false, highContrastBlack());

    CHECK(palette.statusText == palette.foreground);
    const double mutedLuminance = relativeLuminance(palette.muted);
    const double ghostLuminance = relativeLuminance(palette.ghostText);
    const double foregroundLuminance = relativeLuminance(palette.foreground);
    CHECK(ghostLuminance > mutedLuminance);
    CHECK(ghostLuminance < foregroundLuminance);
    // Exactly a 0.85-muted / 0.15-foreground blend (AV1): a step off muted,
    // so the ghost reads as a suggestion rather than typed text.
    CHECK(palette.ghostText == blendOver(palette.foreground, palette.muted, 0.15));
}

TEST_CASE("ghost text clears the corrected contrast floor on every preset") {
    for (const auto& name : tapir::themes::builtinPresetNames()) {
        for (tapir::ThemeMode mode : {tapir::ThemeMode::Dark, tapir::ThemeMode::Light}) {
            const auto preset = tapir::themes::builtinPalette(name, mode);
            REQUIRE(preset.has_value());
            Settings::Theme theme;
            theme.background = preset->background;
            theme.foreground = preset->foreground;
            theme.accent = preset->accent;
            theme.muted = preset->muted;
            theme.surface = preset->surface;
            theme.selection = preset->selection;
            const PaletteColors palette =
                effectivePalette(theme, false, highContrastBlack());
            CHECK(contrastRatio(palette.ghostText, palette.background) >=
                  kCorrectedTextContrastRatio);
        }
    }
}

TEST_CASE("ghost and status tokens map consistently in high contrast") {
    const PaletteColors palette = effectivePalette(Settings::Theme{}, true, highContrastBlack());
    CHECK(palette.ghostText == palette.muted);
    CHECK(palette.statusText == palette.foreground);
}

TEST_CASE("disabled cap text steps muted halfway to the ground, never the ghost") {
    // AV2: a dimmed cap draws in a dedicated disabled token for key AND
    // label - the muted color stepped toward the ground, distinct from the
    // ghost completion token.
    Settings::Theme theme;
    theme.background = rgb(0x2b, 0x2b, 0x2b);
    theme.foreground = rgb(0xcd, 0xd6, 0xf4);
    theme.accent = rgb(0xcb, 0xa6, 0xf7);
    theme.muted = rgb(0xa6, 0xad, 0xc8);
    theme.surface = rgb(0x31, 0x32, 0x44);
    theme.selection = rgb(0xcb, 0xa6, 0xf7);
    const PaletteColors palette = effectivePalette(theme, false, highContrastBlack());
    CHECK(palette.disabledText == blendOver(palette.background, palette.muted, 0.5));
    CHECK(palette.disabledText != palette.ghostText);
    // On a dark ground it recedes below muted (the dimmest cap text).
    CHECK(relativeLuminance(palette.disabledText) <
          relativeLuminance(palette.muted));
    // High contrast keeps the muted derivative: no extra dimming.
    const PaletteColors hc =
        effectivePalette(Settings::Theme{}, true, highContrastBlack());
    CHECK(hc.disabledText == hc.muted);
}

TEST_CASE("Z3 backdrop opacity floor keeps the 4.6 correction at every opacity") {
    // The configured opacity is clamped to a legible floor (0.75); below
    // 0.95 the correction additionally runs against worst-case grounds:
    // each surface blended over a pure-black and a pure-white backdrop at
    // the effective opacity (the acrylic tint draws over an unknown
    // compositor backdrop). All six text tokens must clear 4.6:1 on the
    // grounds they render on, for every builtin preset.
    CHECK(effectiveBackdropOpacity(0.0f) == doctest::Approx(0.75));
    CHECK(effectiveBackdropOpacity(0.5f) == doctest::Approx(0.75));
    CHECK(effectiveBackdropOpacity(0.85f) == doctest::Approx(0.85));
    CHECK(effectiveBackdropOpacity(0.95f) == doctest::Approx(0.95));
    CHECK(effectiveBackdropOpacity(1.0f) == doctest::Approx(1.0));

    const Rgb black{0, 0, 0};
    const Rgb white{255, 255, 255};
    for (const float configured : {0.0f, 0.5f, 0.75f, 0.85f}) {
        const double opacity = effectiveBackdropOpacity(configured);
        const auto overBackdrop = [&](Rgb surface, Rgb backdrop) {
            return blendOver(surface, backdrop, opacity);
        };
        for (const auto& name : tapir::themes::builtinPresetNames()) {
            for (tapir::ThemeMode mode : {tapir::ThemeMode::Dark, tapir::ThemeMode::Light}) {
                CAPTURE(configured);
                const auto preset = tapir::themes::builtinPalette(name, mode);
                REQUIRE(preset.has_value());
                Settings::Theme theme;
                theme.background = preset->background;
                theme.foreground = preset->foreground;
                theme.accent = preset->accent;
                theme.muted = preset->muted;
                theme.surface = preset->surface;
                theme.selection = preset->selection;
                theme.backdropOpacity = configured;
                const PaletteColors palette =
                    effectivePalette(theme, false, highContrastBlack());
                const Rgb grounds[] = {
                    overBackdrop(palette.background, black),
                    overBackdrop(palette.background, white),
                    overBackdrop(palette.surface, black),
                    overBackdrop(palette.surface, white),
                };
                const Rgb tokens[] = {palette.foreground, palette.muted, palette.accent,
                                      palette.ghostText, palette.statusText, palette.failureText};
                for (const Rgb token : tokens) {
                    for (const Rgb ground : grounds) {
                        CAPTURE(contrastRatio(token, ground));
                        CHECK(contrastRatio(token, ground) >= kCorrectedTextContrastRatio);
                    }
                }
            }
        }
    }
}

TEST_CASE("Z3 boundary: worst-case correction holds at 0.949/0.95/0.99 and exactly 1.0") {
    // Oracle blocker (pass-13 re-gate): the worst-case correction must NOT
    // switch off at the default 0.95 — nord-light accent measured 4.38:1
    // vs bg-over-black there. At exactly 1.0 the tint is opaque, so the
    // solid-ground correction is exact and the extreme grounds coincide
    // with the solid surfaces. All builtin presets, corrected tokens
    // (fg/muted/accent/ghost + failure span) vs BOTH extreme grounds.
    const Rgb black{0, 0, 0};
    const Rgb white{255, 255, 255};
    for (const float configured : {0.949f, 0.95f, 0.99f, 1.0f}) {
        const double opacity = effectiveBackdropOpacity(configured);
        const auto overBackdrop = [&](Rgb surface, Rgb backdrop) {
            return blendOver(surface, backdrop, opacity);
        };
        for (const auto& name : tapir::themes::builtinPresetNames()) {
            for (tapir::ThemeMode mode : {tapir::ThemeMode::Dark, tapir::ThemeMode::Light}) {
                CAPTURE(configured);
                const auto preset = tapir::themes::builtinPalette(name, mode);
                REQUIRE(preset.has_value());
                Settings::Theme theme;
                theme.background = preset->background;
                theme.foreground = preset->foreground;
                theme.accent = preset->accent;
                theme.muted = preset->muted;
                theme.surface = preset->surface;
                theme.selection = preset->selection;
                theme.backdropOpacity = configured;
                const PaletteColors palette =
                    effectivePalette(theme, false, highContrastBlack());
                const Rgb grounds[] = {
                    overBackdrop(palette.background, black),
                    overBackdrop(palette.background, white),
                    overBackdrop(palette.surface, black),
                    overBackdrop(palette.surface, white),
                };
                const Rgb tokens[] = {palette.foreground, palette.muted, palette.accent,
                                      palette.ghostText, palette.failureText};
                for (const Rgb token : tokens) {
                    for (const Rgb ground : grounds) {
                        CAPTURE(contrastRatio(token, ground));
                        CHECK(contrastRatio(token, ground) >= kCorrectedTextContrastRatio);
                    }
                }
            }
        }
    }
}

TEST_CASE("muted stays derived from foreground while preserving contrast") {
    const PaletteColors p = effectivePalette(Settings::Theme{}, true, highContrastWhite());
    CHECK(p.muted != p.foreground);
    CHECK(p.muted != p.background);
    CHECK(contrastRatio(p.muted, p.background) >= kMinimumTextContrastRatio);
}

TEST_CASE("AT9 selection fill sources by ground and always reads") {
    using tapir::render::kMinimumSelectionWashWeber;
    using tapir::render::SelectionFill;
    using tapir::render::selectionFill;
    int index = 0;
    for (const auto& name : tapir::themes::builtinPresetNames()) {
        for (tapir::ThemeMode mode : {tapir::ThemeMode::Dark, tapir::ThemeMode::Light}) {
            CAPTURE(index);
            const auto preset = tapir::themes::builtinPalette(name, mode);
            REQUIRE(preset.has_value());
            Settings::Theme theme;
            theme.background = preset->background;
            theme.foreground = preset->foreground;
            theme.accent = preset->accent;
            theme.muted = preset->muted;
            theme.surface = preset->surface;
            theme.selection = preset->selection;
            theme.backdropOpacity = 1.0f;
            const PaletteColors palette = effectivePalette(theme, false, highContrastBlack());
            const SelectionFill fill = selectionFill(palette, false);
            // The painted wash lifts the ground's relative luminance by at
            // least the documented minimum on every builtin preset/mode.
            const Rgb painted = blendOver(fill.color, palette.background, fill.alpha);
            const double ground = relativeLuminance(palette.background);
            CHECK(std::abs(relativeLuminance(painted) - ground) / ground >=
                  kMinimumSelectionWashWeber);
            // Dark grounds keep the theme's selection hue; bright grounds
            // cannot (their selection tokens sit almost on the background),
            // so the contrast-guaranteed foreground supplies the tint.
            if (mode == tapir::ThemeMode::Dark) {
                CHECK(fill == SelectionFill{palette.selection, 0.10f});
            } else {
                CHECK(fill.color == palette.foreground);
            }
            ++index;
        }
    }
    // A selection token identical to the background cannot carry the wash.
    PaletteColors flat;
    flat.background = rgb(236, 239, 244);
    flat.foreground = rgb(46, 52, 64);
    flat.selection = flat.background;
    CHECK(selectionFill(flat, false).color == flat.foreground);
    // High contrast keeps the solid system selection.
    const PaletteColors hc = effectivePalette(Settings::Theme{}, true, highContrastWhite());
    CHECK(selectionFill(hc, true) == SelectionFill{hc.selection, 1.0f});
}
