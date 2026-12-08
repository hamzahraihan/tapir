#include <doctest.h>
#include <fstream>
#include <iterator>
#include <string>
#include "config.h"

#ifndef TAPIR_SOURCE_DIR
#error "TAPIR_SOURCE_DIR must point at the repository root"
#endif

// The capture fixtures are the only config files that never reach a user, so
// nothing else would notice a broken one. A typo there does not fail: the parser
// warns and keeps the default for that key, which would quietly make
// tools/capture.ps1 render the defaults and look fine. Parse the fixture here so
// a stale one fails CI instead.

namespace {

tapir::config::ParseResult parseFixture(const char* name) {
    const std::string path = std::string(TAPIR_SOURCE_DIR) + "/tools/fixtures/" + name;
    std::ifstream input(path, std::ios::binary);
    REQUIRE_MESSAGE(input, "capture fixture not found: ", path);
    const std::string text{std::istreambuf_iterator<char>(input),
                           std::istreambuf_iterator<char>()};
    return tapir::config::parse(text);
}

} // namespace

TEST_CASE("the high contrast capture fixture parses without warnings") {
    const tapir::config::ParseResult parsed = parseFixture("capture-high-contrast.toml");

    CHECK(parsed.valid);
    CHECK(parsed.diagnostics.empty());
    CHECK(parsed.settings.window.widthDip == 680);
    CHECK(parsed.settings.window.maxVisibleRows == 8);
    CHECK(parsed.settings.theme.backdrop == tapir::Backdrop::None);
}

TEST_CASE("the alternate capture fixture parses without warnings") {
    const tapir::config::ParseResult parsed = parseFixture("capture-mica-light.toml");

    CHECK(parsed.valid);
    CHECK(parsed.diagnostics.empty());

    // Pin what the fixture is for: if these drift, the shot proves something
    // other than "a different appearance renders through the same harness".
    CHECK(parsed.settings.window.widthDip == 760);
    CHECK(parsed.settings.theme.preset == L"nord");
    CHECK(parsed.settings.theme.mode == tapir::ThemeMode::Light);
    CHECK(parsed.settings.theme.backdrop == tapir::Backdrop::Mica);
    CHECK(parsed.settings.theme.backdropOpacity == doctest::Approx(0.85f));

    // A fixture must not change the demo's own content: the curated app list and
    // clipboard come from --demo, not from a config file.
    const tapir::Settings defaults = tapir::defaultSettings();
    CHECK(parsed.settings.history == defaults.history);
    CHECK(parsed.settings.index == defaults.index);
    CHECK(parsed.settings.privacy == defaults.privacy);
}
