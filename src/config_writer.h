#pragma once

#include "config.h"

#include <span>
#include <string>
#include <string_view>

namespace tapir::config_writer {

// A single dotted configuration key and the TOML literal that should replace it.
// For example {"general.animations", "false"} or {"theme.accent", "\"#cba6f7\""}.
struct Value {
    std::string key;
    std::string text;
};

// Returns `original` with each dotted key's value replaced in place. Comments,
// blank lines, unknown keys, key order, indentation, and line endings elsewhere
// are preserved. Missing keys are appended to their table; missing tables are
// created at the end of the file. Pure: no I/O and no global state.
std::string patch(std::string_view original, std::span<const Value> values);

// The unquoted value text the Settings editor shows for one dotted key, for
// example L"acrylic" for "theme.backdrop", L"#2b2b2b" for "theme.background",
// or L"a, b" for a list. This is the single mapping from a Settings value to
// the text the editor edits, so resetting a field to the canonical defaults in
// config.h only needs defaultSettings(). Returns an empty string for an
// unknown key. Pure.
std::wstring settingsText(const Settings& settings, std::string_view key);

// "#2b2b2b": the editor's form for a theme color. Pure.
std::wstring colorText(Rgb color);

} // namespace tapir::config_writer
