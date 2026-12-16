#pragma once

#include <array>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>

namespace tapir::settings_keys {

// Stable ids for Settings fields. The dotted TOML key for each field lives in
// kKeys below; Settings rendering and persistence both use that shared table.
enum class FieldId {
    GeneralVersion,
    GeneralHotkey,
    GeneralAnimations,
    GeneralStartWithWindows,
    ThemeBackdrop,
    ThemeBackdropOpacity,
    ThemeFont,
    ThemeBackground,
    ThemeForeground,
    ThemeAccent,
    ThemeMuted,
    ThemeSurface,
    ThemeSelection,
    WindowMonitor,
    WindowPosition,
    WindowWidth,
    WindowCompact,
    WindowMaxVisibleRows,
    WindowDetailsPane,
    HistoryMaxEntries,
    HistoryMaxEntryBytes,
    HistoryIgnoreProcesses,
    IndexSources,
    PrivacyEncryptHistory,
    ThemePreset,
    ThemeMode,
};

struct KeySpec {
    std::string_view section;
    std::string_view key;
    FieldId field;
};

inline constexpr KeySpec kKeys[] = {
    {"general", "version", FieldId::GeneralVersion},
    {"general", "hotkey", FieldId::GeneralHotkey},
    {"general", "animations", FieldId::GeneralAnimations},
    {"general", "start_with_windows", FieldId::GeneralStartWithWindows},
    {"theme", "backdrop", FieldId::ThemeBackdrop},
    {"theme", "backdrop_opacity", FieldId::ThemeBackdropOpacity},
    {"theme", "font", FieldId::ThemeFont},
    {"theme", "background", FieldId::ThemeBackground},
    {"theme", "foreground", FieldId::ThemeForeground},
    {"theme", "accent", FieldId::ThemeAccent},
    {"theme", "muted", FieldId::ThemeMuted},
    {"theme", "surface", FieldId::ThemeSurface},
    {"theme", "selection", FieldId::ThemeSelection},
    {"window", "monitor", FieldId::WindowMonitor},
    {"window", "position", FieldId::WindowPosition},
    {"window", "width", FieldId::WindowWidth},
    {"window", "compact", FieldId::WindowCompact},
    {"window", "max_visible_rows", FieldId::WindowMaxVisibleRows},
    {"window", "details_pane", FieldId::WindowDetailsPane},
    {"history", "max_entries", FieldId::HistoryMaxEntries},
    {"history", "max_entry_bytes", FieldId::HistoryMaxEntryBytes},
    {"history", "ignore_processes", FieldId::HistoryIgnoreProcesses},
    {"index", "sources", FieldId::IndexSources},
    {"privacy", "encrypt_history", FieldId::PrivacyEncryptHistory},
    {"theme", "preset", FieldId::ThemePreset},
    {"theme", "mode", FieldId::ThemeMode},
};

inline constexpr std::size_t kKeyCount = sizeof(kKeys) / sizeof(kKeys[0]);

[[nodiscard]] inline const KeySpec* findField(FieldId field) noexcept {
    for (const KeySpec& key : kKeys) {
        if (key.field == field) return &key;
    }
    return nullptr;
}

[[nodiscard]] inline const KeySpec* findDotted(std::string_view dotted) noexcept {
    for (const KeySpec& key : kKeys) {
        const std::size_t sectionLength = key.section.size();
        const std::size_t keyLength = key.key.size();
        if (dotted.size() != sectionLength + keyLength + 1) continue;
        if (dotted.substr(0, sectionLength) != key.section) continue;
        if (dotted[sectionLength] != '.') continue;
        if (dotted.substr(sectionLength + 1) != key.key) continue;
        return &key;
    }
    return nullptr;
}

[[nodiscard]] inline std::string dottedName(FieldId field) {
    const KeySpec* key = findField(field);
    if (key == nullptr) return {};
    std::string name;
    name.reserve(key->section.size() + key->key.size() + 1);
    name.append(key->section);
    name.push_back('.');
    name.append(key->key);
    return name;
}

// AM1: the static cycle vocabularies, keyed by field (never by position):
// every value here must be valid for its own field's TOML key - the
// backdrop vocabulary for theme.backdrop, the monitor vocabulary for
// window.monitor (words plus indices 1..8). ThemePreset has no static
// vocabulary (the builtin preset names are dynamic; the Settings UI
// fills those from themes::builtinPresetNames()).
[[nodiscard]] inline std::span<const wchar_t* const> cycleVocabulary(
    FieldId field) noexcept {
    static constexpr std::array<const wchar_t*, 3> kBackdrop{
        L"acrylic", L"mica", L"none"};
    static constexpr std::array<const wchar_t*, 11> kMonitor{
        L"cursor", L"active", L"primary", L"1", L"2", L"3",
        L"4",      L"5",      L"6",       L"7", L"8"};
    static constexpr std::array<const wchar_t*, 2> kPosition{
        L"upper-center", L"center"};
    static constexpr std::array<const wchar_t*, 2> kSources{
        L"appsfolder", L"startmenu"};
    static constexpr std::array<const wchar_t*, 2> kMode{L"dark", L"light"};
    switch (field) {
    case FieldId::ThemeBackdrop:
        return kBackdrop;
    case FieldId::WindowMonitor:
        return kMonitor;
    case FieldId::WindowPosition:
        return kPosition;
    case FieldId::IndexSources:
        return kSources;
    case FieldId::ThemeMode:
        return kMode;
    default:
        return {};
    }
}

} // namespace tapir::settings_keys
