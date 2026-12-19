#include "settings_ui.h"

#include "constants.h"
#include "hotkey.h"
#include "render.h"
#include "render_palette.h"
#include "settings_keys.h"
#include "themes.h"
#include "update_check.h"
#include "util/config_path.h"
#include "util/stats_format.h"
#include "util/text.h"
#include "util/update_manifest.h"

#include <d2d1.h>
#include <dwrite.h>
#include <dwmapi.h>
#include <oleacc.h>
#include <shellapi.h>
#include <shellscalingapi.h>
#include <uiautomationcore.h>
#include <uiautomationclient.h>
#include <uiautomationcoreapi.h>
#include <windowsx.h>
#include <wrl/client.h>
#include <wrl/implements.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <filesystem>
#include <iterator>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace tapir::settings {
namespace {

using Microsoft::WRL::ComPtr;
using tapir::util::updatemanifest::kReleasesUrl;

enum class Kind { Bool, Int, Float, Text, Hotkey, Color, Cycle, List };

struct Field {
    tapir::settings_keys::FieldId key;
    const wchar_t* label;
    int tab;
    Kind kind;
    // AI11: one-line explanation shown above the footer for the focused or
    // hovered field and exposed to AT (MSAA description/help, UIA HelpText).
    std::wstring help;
};

// The product name is owned by constants.h; never type it into prose.
std::wstring withAppName(const wchar_t* before, const wchar_t* after) {
    return std::wstring(before) + std::wstring(kAppName) + after;
}

// AJ12: the window's product name is built from kAppName, never typed.
std::wstring settingsWindowName() {
    return std::wstring(kAppName) + L" Settings";
}

const Field kFields[] = {
    {tapir::settings_keys::FieldId::GeneralVersion, L"Config version", 0, Kind::Int,
     withAppName(L"Config version - the schema version ", L" writes to config.toml.")},
    {tapir::settings_keys::FieldId::GeneralHotkey, L"Hotkey", 0, Kind::Hotkey,
     L"Hotkey - the global shortcut that shows the popup (Ctrl, Alt, Shift or Win plus one key)."},
    {tapir::settings_keys::FieldId::GeneralAnimations, L"Animations", 0, Kind::Bool,
     L"Animations - motion for show, hide and list changes; also follows the Windows setting."},
    {tapir::settings_keys::FieldId::GeneralStartWithWindows, L"Start with Windows", 0, Kind::Bool,
     withAppName(L"Start with Windows - launch ", L" at sign-in through an HKCU Run entry (opt in).")},
    {tapir::settings_keys::FieldId::ThemeBackdrop, L"Backdrop", 1, Kind::Cycle,
     L"Backdrop - the system material behind the popup: acrylic, mica or none."},
    {tapir::settings_keys::FieldId::ThemeBackdropOpacity, L"Backdrop opacity", 1, Kind::Float,
     L"Backdrop opacity - tint strength over the backdrop; values below 0.75 are floored for legibility."},
    {tapir::settings_keys::FieldId::ThemeFont, L"Font", 1, Kind::Text,
     L"Font - the UI font family; falls back to Segoe UI when unavailable."},
    {tapir::settings_keys::FieldId::ThemeBackground, L"Background", 1, Kind::Color,
     L"Background - the popup's base color (tinted over the backdrop)."},
    {tapir::settings_keys::FieldId::ThemeForeground, L"Foreground", 1, Kind::Color,
     L"Foreground - main text color; automatically adjusted to keep text readable (4.6:1 contrast)."},
    {tapir::settings_keys::FieldId::ThemeAccent, L"Accent", 1, Kind::Color,
     L"Accent - matches, selection pill, caret and active chrome."},
    {tapir::settings_keys::FieldId::ThemeMuted, L"Muted", 1, Kind::Color,
     L"Muted - secondary text: placeholders, subtitles, timestamps; automatically adjusted to keep text readable."},
    {tapir::settings_keys::FieldId::ThemeSurface, L"Surface", 1, Kind::Color,
     L"Surface - cards and tiles behind the list (menu card, icon tiles)."},
    {tapir::settings_keys::FieldId::ThemeSelection, L"Selection", 1, Kind::Color,
     L"Selection - the selected-row fill and the active mode pill."},
    {tapir::settings_keys::FieldId::WindowMonitor, L"Monitor", 2, Kind::Cycle,
     L"Monitor - where the popup opens: cursor monitor, active window's, primary or an index."},
    {tapir::settings_keys::FieldId::WindowPosition, L"Position", 2, Kind::Cycle,
     L"Position - upper-center keeps the search row anchored in the top third; center centers the popup."},
    // AN6: plain wording for the same semantics (the 320 floor stays in
    // the help text, the error line, and ui-spec's DIP geometry docs).
    {tapir::settings_keys::FieldId::WindowWidth, L"Width", 2, Kind::Int,
     L"Width - how wide the popup list is; at least 320. The details pane adds its own width."},
    {tapir::settings_keys::FieldId::WindowCompact, L"Compact mode", 2, Kind::Bool,
     L"Compact mode - an empty query shows only the search row, like Spotlight."},
    {tapir::settings_keys::FieldId::WindowMaxVisibleRows, L"Max visible rows", 2, Kind::Int,
     L"Max visible rows - how many result rows show before the list scrolls."},
    {tapir::settings_keys::FieldId::WindowDetailsPane, L"Details pane", 2, Kind::Bool,
     L"Details pane - open the clipboard preview pane at startup (toggle at runtime with Ctrl+D)."},
    {tapir::settings_keys::FieldId::HistoryMaxEntries, L"Max entries", 3, Kind::Int,
     L"Max entries - clipboard items kept; pinned items are exempt from the cap."},
    // AN6: plain name for the same byte cap (the stored limit is bytes
    // of the entry text; most characters take about 2 bytes each).
    {tapir::settings_keys::FieldId::HistoryMaxEntryBytes, L"Max entry size", 3, Kind::Int,
     L"Max entry size - the largest single clipboard entry saved, in bytes (about 2 bytes per character)."},
    {tapir::settings_keys::FieldId::HistoryIgnoreProcesses, L"Ignored processes", 3, Kind::List,
     L"Ignored processes - process names whose clipboard copies are never captured."},
    {tapir::settings_keys::FieldId::IndexSources, L"Index sources", 4, Kind::List,
     L"Index sources - where the app list comes from (shell apps folder, Start Menu)."},
    {tapir::settings_keys::FieldId::PrivacyEncryptHistory, L"Encrypt history", 4, Kind::Bool,
     L"Encrypt history - protect history.dat with Windows DPAPI (recommended)."},
    {tapir::settings_keys::FieldId::ThemePreset, L"Theme", 1, Kind::Cycle,
     L"Theme - a builtin color preset; individual colors below can still override it."},
    {tapir::settings_keys::FieldId::ThemeMode, L"Theme mode", 1, Kind::Cycle,
     L"Theme mode - dark or light system colors (high contrast overrides both)."},
};
constexpr int kFieldCount = static_cast<int>(std::size(kFields));
static_assert(std::size(kFields) == tapir::settings_keys::kKeyCount);

constexpr const wchar_t* kTabs[] = {L"General", L"Appearance", L"Window", L"History",
                                    L"Advanced"};
constexpr int kTabCount = static_cast<int>(std::size(kTabs));

constexpr int kFocusTabs = -1;
constexpr int kFocusOk = -2;
constexpr int kFocusCancel = -3;
constexpr int kHoverReleases = -4;
constexpr int kHoverRestoreAll = -5;
// Per-field reset buttons share one hover code range, -1000 - field index.
constexpr int kHoverResetBase = -1000;
constexpr float kRowHeight = 30.0f;
constexpr float kRowGap = 3.0f;
constexpr float kResetButtonWidth = 44.0f;
constexpr float kResetButtonGap = 6.0f;
constexpr float kButtonHeight = 32.0f;

struct State {
    HWND hwnd = nullptr;
    DoneCallback done = nullptr;
    Settings draft;
    std::wstring values[kFieldCount];
    // Values as opened, for the Cancel dirty check (AH14).
    std::wstring initialValues[kFieldCount];
    std::wstring edit;
    std::size_t caret = 0;
    int tab = 0;
    int focus = kFocusTabs;
    int hover = -999;
    bool recording = false;
    bool trackingMouse = false;
    bool closing = false;
    // AJ2: vertical scroll of the content column (rows + releases block) in
    // DIP. Clamped to the content extent so rows can never escape the frame
    // at short client heights; wheel, PageUp/PageDown and focus moves drive
    // it.
    float scrollY = 0.0f;
    // AJ4: Windows text-size factor and the resolved palette (the same
    // effectivePalette the popup paints with, so high contrast is honoured
    // instead of drawing raw theme colors).
    float textScale = 1.0f;
    render::PaletteColors palette{};
    std::wstring brushSignature;
    Rgb backgroundColor{};
    unsigned dpi = 96;
    std::wstring error;
    // AN6: the field `error` belongs to (-1 = none / dialog-level), so a
    // later valid field-exit clears only its own field's message.
    int errorField = -1;
    std::wstring versionText;
    std::wstring updateStatusText;
    std::wstring statusCounts;
    std::wstring statusFiles;
    std::wstring url;

    ComPtr<ID2D1Factory> factory;
    ComPtr<ID2D1HwndRenderTarget> target;
    ComPtr<IDWriteFactory> write;
    ComPtr<IDWriteTextFormat> labelFormat;
    ComPtr<IDWriteTextFormat> valueFormat;
    ComPtr<IDWriteTextFormat> smallFormat;
    ComPtr<ID2D1SolidColorBrush> backgroundBrush;
    ComPtr<ID2D1SolidColorBrush> surfaceBrush;
    ComPtr<ID2D1SolidColorBrush> textBrush;
    ComPtr<ID2D1SolidColorBrush> mutedBrush;
    ComPtr<ID2D1SolidColorBrush> accentBrush;
    ComPtr<ID2D1SolidColorBrush> focusBorderBrush;
    ComPtr<ID2D1SolidColorBrush> mutedBorderBrush;
    ComPtr<ID2D1SolidColorBrush> failureBrush;
    // AN6: scratch brush for the colour-field preview chips (recoloured
    // per chip from the parsed field value).
    ComPtr<ID2D1SolidColorBrush> chipBrush;
};

std::optional<State> g_state;

const wchar_t* class_name() noexcept { return L"tapir-settings-window"; }

// AH1: accessibility hooks (defined with the MSAA client object below).
void notifySettingsFocus(const State& state);
LRESULT settingsAccessibleObject(WPARAM wParam);
// AI2: native UIA fragment root for the UiaRootObjectId probe.
LRESULT settingsRawObject(HWND hwnd, WPARAM wParam, LPARAM lParam);
// AJ12: drop the cached MSAA/UIA provider globals when the dialog closes, so
// no stale HWND/provider outlives it.
void releaseSettingsAccessibility();

std::wstring trim(std::wstring_view text) {
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end && (text[begin] == L' ' || text[begin] == L'\t')) ++begin;
    while (end > begin && (text[end - 1] == L' ' || text[end - 1] == L'\t')) --end;
    return std::wstring(text.substr(begin, end - begin));
}

std::vector<std::wstring> splitList(std::wstring_view text) {
    std::vector<std::wstring> out;
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t comma = text.find(L',', start);
        const std::wstring item = trim(text.substr(
            start, comma == std::wstring_view::npos ? std::wstring_view::npos : comma - start));
        if (!item.empty()) out.push_back(item);
        if (comma == std::wstring_view::npos) break;
        start = comma + 1;
    }
    return out;
}

bool parseHexColor(std::wstring_view text, Rgb& out) {
    if (text.size() != 7 || text.front() != L'#') return false;
    unsigned value = 0;
    for (std::size_t i = 1; i < 7; ++i) {
        const wchar_t c = text[i];
        unsigned digit = 0;
        if (c >= L'0' && c <= L'9') digit = static_cast<unsigned>(c - L'0');
        else if (c >= L'a' && c <= L'f') digit = static_cast<unsigned>(c - L'a') + 10;
        else if (c >= L'A' && c <= L'F') digit = static_cast<unsigned>(c - L'A') + 10;
        else return false;
        value = value * 16 + digit;
    }
    out = Rgb{static_cast<std::uint8_t>((value >> 16) & 0xff),
              static_cast<std::uint8_t>((value >> 8) & 0xff),
              static_cast<std::uint8_t>(value & 0xff)};
    return true;
}

D2D1_COLOR_F toColor(Rgb rgb, float alpha = 1.0f) {
    return D2D1::ColorF(rgb.r / 255.0f, rgb.g / 255.0f, rgb.b / 255.0f, alpha);
}

// Read-only measurement: never creates a file just to report a size.
std::wstring fileSizeText(const std::wstring& path) {
    if (path.empty()) return util::stats::kMissingFile;
    std::error_code error;
    const std::uintmax_t size = std::filesystem::file_size(path, error);
    if (error) return util::stats::kMissingFile;
    return util::stats::FormatBytes(static_cast<std::uint64_t>(size));
}

std::string quotedValue(std::wstring_view text) {
    std::wstring out = L"\"";
    for (const wchar_t c : text) {
        if (c == L'\\' || c == L'"') out += L'\\';
        out += c;
    }
    out += L'"';
    return util::wideToUtf8(out);
}

std::string arrayLiteral(const std::vector<std::wstring>& items) {
    std::string out = "[";
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i != 0) out += ", ";
        out += quotedValue(items[i]);
    }
    out += "]";
    return out;
}

void cycleOptions(int field, std::vector<std::wstring>& out) {
    // AM1: keyed by FieldId, never by position - the old switch on raw
    // indices shipped the monitor vocabulary for the Backdrop field (4)
    // and the backdrop vocabulary for Monitor (13, via default). The
    // static vocabularies live in settings_keys::cycleVocabulary; only
    // the preset list is dynamic.
    if (field < 0 || field >= kFieldCount) return;
    const auto fieldId = kFields[field].key;
    for (const wchar_t* value : tapir::settings_keys::cycleVocabulary(fieldId)) {
        out.emplace_back(value);
    }
    if (fieldId == tapir::settings_keys::FieldId::ThemePreset) {
        for (std::wstring_view name : tapir::themes::builtinPresetNames()) {
            out.emplace_back(name);
        }
    }
}

void initializeValues(State& state) {
    // One mapping (config_writer::settingsText) from Settings to editor text, so
    // nothing here can drift from the canonical defaults in config.h.
    for (int i = 0; i < kFieldCount; ++i) {
        state.values[i] = config_writer::settingsText(
            state.draft, tapir::settings_keys::dottedName(kFields[i].key));
    }
}

// AJ4: the six editable color values, in kFields order (background,
// foreground, accent, muted, surface, selection). Any theme edit - direct
// color typing, a preset/mode cycle, or a reset - changes at least one of
// them, so this signature is the one trigger for rebuilding the brushes
// (AJ12: theme edits used to leave the window painted with the old colors).
void applyWindowChrome(const State& state);

// AJ12: the live draft theme follows the edited color values, so a theme edit
// repaints with the new colors instead of the palette captured at open.
void syncDraftThemeFromValues(State& state) {
    const auto parseInto = [](const std::wstring& text, Rgb& out) {
        Rgb parsed{};
        if (parseHexColor(text, parsed)) out = parsed;
    };
    parseInto(state.values[7], state.draft.theme.background);
    parseInto(state.values[8], state.draft.theme.foreground);
    parseInto(state.values[9], state.draft.theme.accent);
    parseInto(state.values[10], state.draft.theme.muted);
    parseInto(state.values[11], state.draft.theme.surface);
    parseInto(state.values[12], state.draft.theme.selection);
    // AL14/AJ4 caveat: backdrop opacity (values[5]) joins the draft too,
    // so the live palette grounds use the EDITED opacity, not the
    // open-time one. Unparseable intermediate text keeps the last value.
    try {
        const double opacity = std::stod(state.values[5]);
        if (opacity >= 0.0 && opacity <= 1.0) {
            state.draft.theme.backdropOpacity = static_cast<float>(opacity);
        }
    } catch (...) {
    }
}

std::wstring themeSignature(const State& state) {
    std::wstring signature;
    for (const int index : {7, 8, 9, 10, 11, 12}) {
        signature += state.values[index];
        signature += L'|';
    }
    // AL14: opacity edits alone must also rebuild the brushes (the draft
    // sync above already follows the edited value).
    signature += state.values[5];
    signature += L'|';
    signature += render::highContrastActive() ? L"hc" : L"theme";
    return signature;
}

bool ensureBrushes(State& state) {
    const std::wstring signature = themeSignature(state);
    if (state.backgroundBrush != nullptr && signature == state.brushSignature) return true;
    state.brushSignature = signature;
    syncDraftThemeFromValues(state);
    // AJ4: the popup's resolved palette - 4.6:1 text correction, the
    // worst-case backdrop spans and Windows high contrast all apply here,
    // instead of painting the raw draft theme.
    state.palette = render::effectivePalette(state.draft.theme);
    const render::PaletteColors& colors = state.palette;
    state.backgroundColor = colors.background;
    applyWindowChrome(state);
    const auto make = [&](D2D1_COLOR_F color, ComPtr<ID2D1SolidColorBrush>& brush) {
        brush.Reset();
        return SUCCEEDED(state.target->CreateSolidColorBrush(color, brush.GetAddressOf()));
    };
    return make(toColor(colors.background), state.backgroundBrush) &&
           make(toColor(colors.surface, 0.72f), state.surfaceBrush) &&
           make(toColor(colors.foreground), state.textBrush) &&
           make(toColor(colors.muted), state.mutedBrush) &&
           make(toColor(colors.accent), state.accentBrush) &&
           make(toColor(colors.accent), state.focusBorderBrush) &&
           make(toColor(colors.muted, 0.45f), state.mutedBorderBrush) &&
           make(toColor(colors.failureText), state.failureBrush);
}

// AJ4: the popup's text tiers scale with the Windows text-size setting, so
// Settings' three formats do too (row height follows in layout()).
bool createFormats(State& state) {
    if (state.write == nullptr) return false;
    const float scale = std::max(1.0f, state.textScale);
    const std::wstring& family = state.draft.theme.font;
    const wchar_t* chosen = family.empty() ? L"Segoe UI" : family.c_str();
    const auto make = [&](float size, DWRITE_FONT_WEIGHT weight,
                          ComPtr<IDWriteTextFormat>& format) {
        return SUCCEEDED(state.write->CreateTextFormat(
            chosen, nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
            size * scale, L"en-US", format.GetAddressOf()));
    };
    // Transactional: build into locals and only replace the live formats when
    // every one succeeded, so a failed live text-size change keeps the old
    // formats instead of leaving nulls behind a paint.
    ComPtr<IDWriteTextFormat> label;
    ComPtr<IDWriteTextFormat> value;
    ComPtr<IDWriteTextFormat> smallTier; // `small` is a Windows header macro
    if (!make(12.0f, DWRITE_FONT_WEIGHT_NORMAL, label) ||
        !make(12.0f, DWRITE_FONT_WEIGHT_NORMAL, value) ||
        !make(11.0f, DWRITE_FONT_WEIGHT_NORMAL, smallTier)) {
        return false;
    }
    state.labelFormat = std::move(label);
    state.valueFormat = std::move(value);
    state.smallFormat = std::move(smallTier);
    return true;
}

// AJ4: DWM chrome for the dialog, matching the popup's use of the system
// material attributes: rounded corners and the immersive dark title bar
// derived from the RESOLVED background (so high contrast follows too).
void applyWindowChrome(const State& state) {
    constexpr int kCornerPreferenceAttribute = 33;
    constexpr int kCornerRound = 2;
    constexpr int kDarkModeAttribute = 20; // DWMWA_USE_IMMERSIVE_DARK_MODE
    if (state.hwnd == nullptr) return;
    const Rgb& background = state.palette.background;
    const float luminance = 0.2126f * background.r + 0.7152f * background.g +
                            0.0722f * background.b;
    const BOOL darkMode = luminance < 128.0f ? TRUE : FALSE;
    DwmSetWindowAttribute(state.hwnd, kDarkModeAttribute, &darkMode, sizeof(darkMode));
    const int corner = kCornerRound;
    DwmSetWindowAttribute(state.hwnd, kCornerPreferenceAttribute, &corner, sizeof(corner));
}

bool recreateTarget(State& state) {
    if (state.hwnd == nullptr || state.factory == nullptr) return false;
    RECT rect{};
    GetClientRect(state.hwnd, &rect);
    const D2D1_SIZE_U size{static_cast<UINT32>(std::max(1L, rect.right - rect.left)),
                           static_cast<UINT32>(std::max(1L, rect.bottom - rect.top))};
    if (FAILED(state.factory->CreateHwndRenderTarget(
            D2D1::RenderTargetProperties(),
            D2D1::HwndRenderTargetProperties(state.hwnd, size),
            state.target.ReleaseAndGetAddressOf()))) {
        return false;
    }
    state.target->SetDpi(static_cast<float>(state.dpi), static_cast<float>(state.dpi));
    state.backgroundBrush.Reset();
    state.surfaceBrush.Reset();
    state.textBrush.Reset();
    state.mutedBrush.Reset();
    state.accentBrush.Reset();
    state.focusBorderBrush.Reset();
    state.mutedBorderBrush.Reset();
    state.failureBrush.Reset();
    state.chipBrush.Reset();
    return ensureBrushes(state);
}

bool createResources(State& state) {
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,
                                 state.factory.GetAddressOf()))) {
        return false;
    }
    RECT rect{};
    GetClientRect(state.hwnd, &rect);
    const D2D1_SIZE_U size{static_cast<UINT32>(std::max(1L, rect.right - rect.left)),
                           static_cast<UINT32>(std::max(1L, rect.bottom - rect.top))};
    const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties();
    const D2D1_HWND_RENDER_TARGET_PROPERTIES hwndProps =
        D2D1::HwndRenderTargetProperties(state.hwnd, size);
    if (FAILED(state.factory->CreateHwndRenderTarget(props, hwndProps,
                                                     state.target.GetAddressOf()))) {
        return false;
    }
    state.target->SetDpi(static_cast<float>(state.dpi), static_cast<float>(state.dpi));
    if (!ensureBrushes(state)) return false;
    ComPtr<IUnknown> raw;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(raw.GetAddressOf())))) {
        return false;
    }
    if (FAILED(raw.As(&state.write))) return false;
    return createFormats(state);
}

int rowCount(int tab);

struct Layout {
    float width = 0.0f;
    float height = 0.0f;
    float sidebarWidth = 168.0f;
    float tabX = 16.0f;
    float tabY = 72.0f;
    float tabHeight = 36.0f;
    float contentX = 200.0f;
    float contentY = 72.0f;
    float contentWidth = 0.0f;
    float contentHeight = 0.0f;
    float labelX = 28.0f;
    float controlX = 0.0f;
    float controlWidth = 0.0f;
    float footerY = 0.0f;
    // AJ2: live scroll offset and the clipped content viewport. The viewport
    // bottom leaves the help band (footerY-18..footerY-2) untouched, so a
    // scrolled row can never overdraw it.
    float scrollY = 0.0f;
    float viewportTop = 0.0f;
    float viewportBottom = 0.0f;
    // AJ4: Windows text-size factor and the metrics derived from it, so the
    // rows grow with the fonts instead of clipping them.
    float scale = 1.0f;
    float rowHeight = kRowHeight;
    float rowPitch = kRowHeight + kRowGap;
    // AL2: responsive metrics. `stacked` puts each field label on its own
    // line above a full-width control (the minimum-size/large-text layout;
    // the floor itself is unchanged). The band heights scale with the
    // text factor so footer/help/title text is never boxed smaller than
    // its font.
    bool stacked = false;
    float labelBandHeight = 0.0f; // stacked only: label line + gap
    float titleBandHeight = 38.0f;
    float footerBandHeight = 52.0f;
    float buttonHeight = 32.0f;
    float helpBandHeight = 36.0f; // AM22: two small-tier lines (was one, clipped)
};

Layout layout(State& state) {
    Layout result;
    if (state.target != nullptr) {
        const D2D1_SIZE_F size = state.target->GetSize();
        result.width = size.width;
        result.height = size.height;
    }
    result.scale = std::max(1.0f, state.textScale);
    result.rowHeight = kRowHeight * result.scale;
    result.rowPitch = (kRowHeight + kRowGap) * result.scale;
    // AL2: the sidebar yields width at narrow sizes (tabs keep a legible
    // share) instead of starving the content column at the floor.
    if (result.width > 0.0f) {
        result.sidebarWidth =
            std::clamp(result.width * 0.27f, 108.0f, 168.0f);
    }
    result.contentX = 16.0f + result.sidebarWidth + 20.0f;
    // AL2: footer/help/title bands and buttons scale with the text
    // factor (52/36/38 DIP and the 32 DIP buttons at factor 1.0; the
    // help band is two small-tier lines since AM22).
    result.footerBandHeight = 52.0f * result.scale;
    result.footerY = result.height - result.footerBandHeight;
    result.buttonHeight = std::max(32.0f, 30.0f * result.scale);
    result.helpBandHeight = 36.0f * result.scale; // AM22: two-line help band
    result.titleBandHeight = 38.0f * result.scale;
    result.contentWidth = std::max(10.0f, result.width - result.contentX - 24.0f);
    result.contentHeight = std::max(10.0f, result.footerY - 16.0f - result.contentY);
    result.labelX = result.contentX + 20.0f;
    // AL2: two-column geometry with a responsive label column; when the
    // control column would fall below a legible width (the 560 DIP floor
    // at 1.0x, the 606 DIP floor at 1.5x), rows STACK: label line above a
    // full-width control, pitch grown to fit both. The window floor is
    // unchanged — the layout adapts inside it.
    const float labelColumn =
        std::clamp(result.contentWidth * 0.36f, 84.0f * result.scale,
                   176.0f * result.scale);
    const float twoColumnControlWidth =
        std::max(60.0f, result.width - (result.contentX + labelColumn) - 28.0f);
    result.stacked = twoColumnControlWidth < 260.0f * result.scale;
    if (result.stacked) {
        result.labelBandHeight = 20.0f * result.scale;
        result.rowPitch = result.labelBandHeight + result.rowHeight +
                          kRowGap * result.scale;
        result.controlX = result.labelX;
        result.controlWidth =
            std::max(60.0f, result.width - result.controlX - 28.0f);
    } else {
        result.controlX = result.contentX + labelColumn;
        result.controlWidth = twoColumnControlWidth;
    }
    // The five tabs share the sidebar's remaining height at large factors
    // instead of running past the footer.
    result.tabHeight = std::min(
        result.tabHeight * result.scale,
        std::max(24.0f, (result.footerY - result.tabY - 16.0f) / kTabCount));
    // The tab title band above the rows is drawn UNCLIPPED, so the scrollable
    // viewport starts below it - a scrolled row can never paint over it.
    result.viewportTop = result.contentY + result.titleBandHeight;
    result.viewportBottom = std::max(
        result.viewportTop,
        result.footerY - result.helpBandHeight - 4.0f * result.scale);
    // Clamp here so every caller (draw, hit-testing, focus) sees the same
    // offset: after a resize that shrinks the extent there is no stale frame.
    // AL2/B: the extent is measured from contentY while the viewport
    // starts a title band lower — the maximum is therefore extent minus
    // the viewport-bottom offset from contentY (the old viewportHeight
    // basis overscrolled by exactly that band, 38 DIP at factor 1.0).
    const float extent = 44.0f + static_cast<float>(rowCount(state.tab)) * result.rowPitch +
                         8.0f + 80.0f * result.scale + 8.0f;
    const float maxScroll =
        std::max(0.0f, extent - (result.viewportBottom - result.contentY));
    state.scrollY = std::clamp(state.scrollY, 0.0f, maxScroll);
    result.scrollY = state.scrollY;
    return result;
}

// AJ2: scrollable content extent below contentY (rows, then the releases
// block with its version lines), plus one small margin.
float contentExtentDip(const Layout& layout, int tab) {
    return 44.0f + static_cast<float>(rowCount(tab)) * layout.rowPitch + 8.0f +
           80.0f * layout.scale + 8.0f;
}

float maxScrollDip(const Layout& layout, int tab) {
    // AL2/B: same contentY basis as layout()'s clamp (see there) — the
    // viewport-bottom offset from contentY, not the bare viewport height.
    const float viewportBottomFromContentY = layout.viewportBottom - layout.contentY;
    return std::max(0.0f, contentExtentDip(layout, tab) - viewportBottomFromContentY);
}

void clampScroll(State& state, const Layout& layout) {
    state.scrollY = std::min(std::max(0.0f, state.scrollY), maxScrollDip(layout, state.tab));
}

// AJ2: keyboard focus must land in view - Tab used to be able to focus a row
// that a short window had pushed below the fold.
void ensureFocusVisible(State& state, const Layout& layout) {
    if (state.focus < 0 || state.focus >= kFieldCount) return;
    if (kFields[state.focus].tab != state.tab) return;
    int row = 0;
    for (int i = 0; i < state.focus; ++i) {
        if (kFields[i].tab == state.tab) ++row;
    }
    const float top = layout.contentY + 44.0f + layout.labelBandHeight +
                      static_cast<float>(row) * layout.rowPitch;
    const float bottom = top + layout.rowHeight;
    if (top < layout.viewportTop + state.scrollY) {
        state.scrollY = top - layout.viewportTop;
    } else if (bottom > layout.viewportBottom + state.scrollY) {
        state.scrollY = bottom - layout.viewportBottom;
    }
    state.scrollY = std::min(std::max(0.0f, state.scrollY), maxScrollDip(layout, state.tab));
}

int rowCount(int tab) {
    int count = 0;
    for (const Field& field : kFields) {
        if (field.tab == tab) ++count;
    }
    return count;
}

D2D1_RECT_F rowRect(const Layout& layout, int row) {
    // AL2: in the stacked layout the control sits below its label band.
    const float y = layout.contentY + 44.0f + layout.labelBandHeight -
                    layout.scrollY + row * layout.rowPitch;
    return D2D1::RectF(layout.controlX, y,
                       layout.controlX + layout.controlWidth - kResetButtonWidth -
                           kResetButtonGap,
                       y + layout.rowHeight);
}

D2D1_RECT_F resetButtonRect(const Layout& layout, int row) {
    // AM2: same basis as rowRect - in the stacked layout the control (and
    // its Reset button) sits below the label band.
    const float y = layout.contentY + 44.0f + layout.labelBandHeight -
                    layout.scrollY + row * layout.rowPitch;
    return D2D1::RectF(layout.controlX + layout.controlWidth - kResetButtonWidth, y + 3.0f,
                       layout.controlX + layout.controlWidth, y + layout.rowHeight - 3.0f);
}

D2D1_RECT_F restoreAllRect(const Layout& layout) {
    const float y = layout.tabY + kTabCount * layout.tabHeight + 14.0f;
    return D2D1::RectF(layout.tabX + 6.0f, y, layout.tabX + layout.sidebarWidth - 6.0f,
                       y + kButtonHeight);
}

D2D1_RECT_F releasesRect(const Layout& layout, int tab) {
    const float y = layout.contentY + 44.0f - layout.scrollY +
                    rowCount(tab) * layout.rowPitch + 8.0f;
    return D2D1::RectF(layout.contentX, y + 50.0f * layout.scale,
                       layout.contentX + 180.0f * layout.scale,
                       y + 80.0f * layout.scale);
}

bool releasesVisible(const Layout& layout, const D2D1_RECT_F& rect) {
    // AJ2: the block scrolls with the content, so it must be fully inside the
    // clipped viewport to draw or take clicks.
    return rect.top >= layout.viewportTop && rect.bottom <= layout.viewportBottom;
}

// AN14: a row (its stacked label band included) paints and takes
// clicks only when fully inside the scroll viewport - a row straddling
// the viewport edge clips cleanly at the boundary instead of showing a
// cut-off sliver (the Appearance tab's Muted row at the default size).
bool rowUnitFullyVisible(const Layout& layout, const D2D1_RECT_F& controlRect) {
    const float top = layout.stacked ? controlRect.top - layout.labelBandHeight
                                     : controlRect.top;
    return top >= layout.viewportTop && controlRect.bottom <= layout.viewportBottom;
}

int fieldAtPoint(State& state, float x, float y, const Layout& layout) {
    if (y < layout.viewportTop || y > layout.viewportBottom) return -1;
    int row = 0;
    for (int i = 0; i < kFieldCount; ++i) {
        if (kFields[i].tab != state.tab) continue;
        const D2D1_RECT_F control = rowRect(layout, row++);
        if (!rowUnitFullyVisible(layout, control)) continue;
        D2D1_RECT_F rect = control;
        // AL2: the stacked label band belongs to its field for clicking.
        if (layout.stacked) rect.top -= layout.labelBandHeight;
        if (x >= rect.left && x <= rect.right && y >= rect.top && y <= rect.bottom) return i;
    }
    return -1;
}

int tabAtPoint(float x, float y, const Layout& layout) {
    if (x < layout.tabX || x > layout.tabX + layout.sidebarWidth) return -1;
    if (y < layout.tabY || y > layout.tabY + layout.tabHeight * kTabCount) return -1;
    const int index = static_cast<int>((y - layout.tabY) / layout.tabHeight);
    return index >= 0 && index < kTabCount ? index : -1;
}

int resetAtPoint(const State& state, float x, float y, const Layout& layout) {
    if (y < layout.viewportTop || y > layout.viewportBottom) return -1;
    int row = 0;
    for (int i = 0; i < kFieldCount; ++i) {
        if (kFields[i].tab != state.tab) continue;
        const int rowIndex = row++;
        // AN14: an unpainted partial row's Reset button is not clickable.
        if (!rowUnitFullyVisible(layout, rowRect(layout, rowIndex))) continue;
        const D2D1_RECT_F rect = resetButtonRect(layout, rowIndex);
        if (x >= rect.left && x <= rect.right && y >= rect.top && y <= rect.bottom) return i;
    }
    return -1;
}

bool restoreAllAtPoint(float x, float y, const Layout& layout) {
    const D2D1_RECT_F rect = restoreAllRect(layout);
    if (rect.bottom > layout.footerY - 8.0f) return false; // window shrunk; button hidden
    return x >= rect.left && x <= rect.right && y >= rect.top && y <= rect.bottom;
}

void drawText(ID2D1RenderTarget* target, IDWriteTextFormat* format, const std::wstring& text,
              const D2D1_RECT_F& rect, ID2D1Brush* brush) {
    if (text.empty()) return;
    target->DrawText(text.c_str(), static_cast<UINT32>(text.size()), format, rect, brush,
                     D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

// AH16: measured width of a text prefix in the value format. The old caret
// x was a flat 6.5 DIP per character, wrong for a proportional font (and
// blind to surrogate pairs).
float measuredTextWidth(State& state, IDWriteTextFormat* format, std::wstring_view text) {
    if (text.empty() || state.write == nullptr || format == nullptr) return 0.0f;
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(state.write->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()),
                                            format, 10000.0f, 100.0f,
                                            layout.GetAddressOf())) ||
        layout == nullptr) {
        return 0.0f;
    }
    DWRITE_TEXT_METRICS metrics{};
    if (FAILED(layout->GetMetrics(&metrics))) return 0.0f;
    return metrics.widthIncludingTrailingWhitespace;
}

// AL2: the Record button's width scales with the text (its label is
// small-tier text), wider while recording ("Recording"). One helper so
// the painted button and the click hit-test can never disagree.
float hotkeyButtonWidthDip(float scale, bool recording) {
    return std::max(76.0f, 62.0f * scale) * (recording ? 1.18f : 1.0f);
}

void draw(State& state) {
    if (state.target == nullptr && !recreateTarget(state)) return;
    const Layout lay = layout(state);

    if (!ensureBrushes(state)) return;
    const Rgb background = state.backgroundColor;
    ComPtr<ID2D1SolidColorBrush>& backgroundBrush = state.backgroundBrush;
    ComPtr<ID2D1SolidColorBrush>& surfaceBrush = state.surfaceBrush;
    ComPtr<ID2D1SolidColorBrush>& textBrush = state.textBrush;
    ComPtr<ID2D1SolidColorBrush>& mutedBrush = state.mutedBrush;
    ComPtr<ID2D1SolidColorBrush>& accentBrush = state.accentBrush;

    state.target->BeginDraw();
    state.target->Clear(toColor(background));
    state.target->FillRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(lay.tabX, lay.contentY - 12.0f,
                                      lay.tabX + lay.sidebarWidth,
                                      lay.footerY - 8.0f),
                          8.0f, 8.0f),
        surfaceBrush.Get());
    state.target->FillRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(lay.contentX, lay.contentY - 4.0f,
                                      lay.contentX + lay.contentWidth,
                                      lay.footerY - 8.0f),
                          6.0f, 6.0f),
        surfaceBrush.Get());

    // AR10: the active tab is a solid accent chip here, while the popup's
    // mode pill is an accent-text wash. Intentional: this is a navigation
    // rail on an opaque window (the Fluent NavigationView idiom), whereas
    // the popup pill is a toggle inside the search field that shares the
    // row-selection wash.
    for (int i = 0; i < kTabCount; ++i) {
        const D2D1_RECT_F rect = D2D1::RectF(lay.tabX + 6.0f, lay.tabY + i * lay.tabHeight,
                                             lay.tabX + lay.sidebarWidth - 6.0f,
                                             lay.tabY + (i + 1) * lay.tabHeight - 4.0f);
        if (i == state.tab || state.hover == kFocusTabs - 100 - i) {
            state.target->FillRoundedRectangle(D2D1::RoundedRect(rect, 6.0f, 6.0f),
                                               accentBrush.Get());
        }
        if (i == state.tab) {
            state.target->FillRectangle(
                D2D1::RectF(rect.left + 8.0f, rect.top + 6.0f,
                            rect.left + 11.0f, rect.bottom - 6.0f),
                backgroundBrush.Get());
        }
        D2D1_RECT_F textRect = rect;
        textRect.left += 20.0f;
        drawText(state.target.Get(), state.valueFormat.Get(), kTabs[i], textRect,
                 (i == state.tab) ? backgroundBrush.Get()
                                  : (state.hover == kFocusTabs - 100 - i ? textBrush.Get()
                                                                         : mutedBrush.Get()));
    }

    const D2D1_RECT_F restoreAll = restoreAllRect(lay);
    const bool restoreHovered = state.hover == kHoverRestoreAll;
    if (restoreAll.bottom <= lay.footerY - 8.0f) {
        if (restoreHovered) {
            state.target->FillRoundedRectangle(D2D1::RoundedRect(restoreAll, 5.0f, 5.0f),
                                               accentBrush.Get());
        } else {
            state.target->DrawRoundedRectangle(D2D1::RoundedRect(restoreAll, 5.0f, 5.0f),
                                               state.mutedBorderBrush.Get(), 1.0f);
        }
        D2D1_RECT_F restoreText = restoreAll;
        restoreText.left += 10.0f;
        drawText(state.target.Get(), state.smallFormat.Get(), L"Restore all defaults",
                 restoreText, restoreHovered ? backgroundBrush.Get() : textBrush.Get());
    }

    drawText(state.target.Get(), state.labelFormat.Get(), kTabs[state.tab],
             D2D1::RectF(lay.contentX + 20.0f, lay.contentY + 2.0f,
                         lay.contentX + lay.contentWidth - 16.0f,
                         lay.contentY + lay.titleBandHeight - 4.0f),
             textBrush.Get());

    // AJ2: every row and the releases block scroll inside this clip, so a
    // short window can never paint a row over the footer or the help band.
    clampScroll(state, lay);
    const Layout clipped = layout(state);
    state.target->PushAxisAlignedClip(
        D2D1::RectF(0.0f, clipped.viewportTop, clipped.width, clipped.viewportBottom),
        D2D1_ANTIALIAS_MODE_ALIASED);

    int row = 0;
    for (int i = 0; i < kFieldCount; ++i) {
        if (kFields[i].tab != state.tab) continue;
        const int rowIndex = row++;
        // Post-clamp layout: rows and reset buttons agree with the clip and
        // the hit-test layout even in the frame after a clamping resize.
        const D2D1_RECT_F rect = rowRect(clipped, rowIndex);
        // AN14: clean boundary clipping - a row straddling the viewport
        // edge is not painted at all (hit-testing agrees, so no
        // invisible row is clickable either).
        if (!rowUnitFullyVisible(clipped, rect)) continue;
        // AL2: stacked rows draw the label on its own line above the
        // control, full width; two-column rows keep the label column.
        const D2D1_RECT_F labelRect =
            clipped.stacked
                ? D2D1::RectF(lay.labelX,
                              rect.top - clipped.labelBandHeight, rect.right,
                              rect.top - 2.0f * clipped.scale)
                : D2D1::RectF(lay.labelX, rect.top, lay.controlX - 10.0f,
                              rect.bottom);
        drawText(state.target.Get(), state.labelFormat.Get(), kFields[i].label, labelRect,
                 mutedBrush.Get());
        const bool focused = state.focus == i;
        ID2D1SolidColorBrush* borderBrush =
            focused ? state.focusBorderBrush.Get() : state.mutedBorderBrush.Get();
        const D2D1_RECT_F frame = D2D1::RectF(rect.left, rect.top + 3.0f, rect.right,
                                              rect.bottom - 3.0f);

        switch (kFields[i].kind) {
        case Kind::Bool: {
            const D2D1_RECT_F box = D2D1::RectF(rect.left + 4.0f, frame.top + 4.0f,
                                                rect.left + 24.0f, frame.bottom - 4.0f);
            const bool on = state.values[i] == L"true";
            if (on) state.target->FillRoundedRectangle(D2D1::RoundedRect(box, 4.0f, 4.0f),
                                                  accentBrush.Get());
            else state.target->DrawRoundedRectangle(D2D1::RoundedRect(box, 4.0f, 4.0f),
                                               borderBrush, 1.0f);
            drawText(state.target.Get(), state.valueFormat.Get(), on ? L"Enabled" : L"Disabled",
                     D2D1::RectF(box.right + 10.0f, frame.top, rect.right, frame.bottom),
                     textBrush.Get());
            break;
        }
        case Kind::Cycle: {
            state.target->FillRoundedRectangle(D2D1::RoundedRect(frame, 5.0f, 5.0f),
                                          surfaceBrush.Get());
            state.target->DrawRoundedRectangle(D2D1::RoundedRect(frame, 5.0f, 5.0f),
                                          borderBrush, 1.0f);
            // AJ12: every cycle field takes Left/Right, so every one shows
            // the same hint (only Monitor used to).
            // AL2: the hint reservation scales with the text, so the
            // value never truncates underneath it at large factors.
            const float hintW = 34.0f * lay.scale;
            D2D1_RECT_F textRect = frame;
            textRect.right -= hintW + 2.0f * lay.scale;
            drawText(state.target.Get(), state.valueFormat.Get(), state.values[i], textRect,
                     textBrush.Get());
            drawText(state.target.Get(), state.smallFormat.Get(), L"< >",
                     D2D1::RectF(frame.right - hintW, frame.top, frame.right, frame.bottom),
                     mutedBrush.Get());
            break;
        }
        case Kind::Hotkey: {
            const float buttonWidth =
                hotkeyButtonWidthDip(lay.scale, state.recording);
            const D2D1_RECT_F field = D2D1::RectF(frame.left, frame.top,
                                                  frame.right - buttonWidth - 8.0f, frame.bottom);
            state.target->FillRoundedRectangle(D2D1::RoundedRect(field, 5.0f, 5.0f),
                                          surfaceBrush.Get());
            state.target->DrawRoundedRectangle(D2D1::RoundedRect(field, 5.0f, 5.0f),
                                          borderBrush, 1.0f);
            const std::wstring shown = state.recording ? L"Press keys..." : state.values[i];
            drawText(state.target.Get(), state.valueFormat.Get(), shown, field, textBrush.Get());
            const D2D1_RECT_F button = D2D1::RectF(frame.right - buttonWidth, frame.top,
                                                   frame.right, frame.bottom);
            // AN15: the label must not sit in the raw accent on the
            // surface fill (dark-on-dark in the dark presets). Idle it
            // takes the corrected foreground token (textBrush, cleared
            // 4.6:1 on this surface) with a muted border so it reads as
            // a button; while recording it mirrors OK (accent fill,
            // background text).
            if (state.recording) {
                state.target->FillRoundedRectangle(D2D1::RoundedRect(button, 5.0f, 5.0f),
                                              accentBrush.Get());
                drawText(state.target.Get(), state.smallFormat.Get(), L"Recording", button,
                         backgroundBrush.Get());
            } else {
                state.target->FillRoundedRectangle(D2D1::RoundedRect(button, 5.0f, 5.0f),
                                              surfaceBrush.Get());
                state.target->DrawRoundedRectangle(D2D1::RoundedRect(button, 5.0f, 5.0f),
                                              state.mutedBorderBrush.Get(), 1.0f);
                drawText(state.target.Get(), state.smallFormat.Get(), L"Record", button,
                         textBrush.Get());
            }
            break;
        }
        default: {
            // AJ12: the config schema version is owned by the app - shown,
            // never edited (validation already pins it to 1).
            const bool readOnly =
                kFields[i].key == tapir::settings_keys::FieldId::GeneralVersion;
            if (!readOnly) {
                state.target->FillRoundedRectangle(D2D1::RoundedRect(frame, 5.0f, 5.0f),
                                              surfaceBrush.Get());
                state.target->DrawRoundedRectangle(D2D1::RoundedRect(frame, 5.0f, 5.0f),
                                              borderBrush, 1.0f);
            }
            const std::wstring& shown =
                (focused && state.focus == i && !readOnly) ? state.edit : state.values[i];
            // AN6: colour fields carry a preview chip at the field's
            // right edge, painted from the parsed shown value (the edit
            // buffer while focused, so typing updates it live); invalid
            // hex gets a muted chip instead of a stale colour. The text
            // and caret stop short of the chip.
            const bool isColor = kFields[i].kind == Kind::Color && !readOnly;
            const float chipW = isColor ? 22.0f * clipped.scale : 0.0f;
            const float chipLeft = frame.right - 8.0f * clipped.scale - chipW;
            const float textRight = isColor ? chipLeft - 6.0f * clipped.scale
                                            : frame.right - 8.0f;
            drawText(state.target.Get(), state.valueFormat.Get(), shown,
                     D2D1::RectF(frame.left + 8.0f, frame.top, textRight, frame.bottom),
                     readOnly ? mutedBrush.Get() : textBrush.Get());
            if (isColor) {
                const D2D1_RECT_F chip =
                    D2D1::RectF(chipLeft, frame.top + 4.0f * clipped.scale, frame.right - 8.0f * clipped.scale,
                                frame.bottom - 4.0f * clipped.scale);
                Rgb parsed{};
                ID2D1SolidColorBrush* chipFill = state.mutedBorderBrush.Get();
                if (parseHexColor(trim(shown), parsed)) {
                    if (state.chipBrush == nullptr) {
                        state.target->CreateSolidColorBrush(toColor(parsed),
                                                            state.chipBrush.GetAddressOf());
                    }
                    if (state.chipBrush != nullptr) {
                        state.chipBrush->SetColor(toColor(parsed));
                        chipFill = state.chipBrush.Get();
                    }
                }
                if (chipFill != nullptr) {
                    state.target->FillRoundedRectangle(
                        D2D1::RoundedRect(chip, 3.0f * clipped.scale, 3.0f * clipped.scale), chipFill);
                }
                state.target->DrawRoundedRectangle(
                    D2D1::RoundedRect(chip, 3.0f * clipped.scale, 3.0f * clipped.scale),
                    borderBrush, 1.0f);
            }
            if (focused && state.focus == i && !state.recording && !readOnly) {
                // AH16: measured prefix instead of a 6.5 DIP/char estimate.
                const std::size_t caret = std::min(state.caret, state.edit.size());
                const float caretX =
                    frame.left + 8.0f +
                    measuredTextWidth(state, state.valueFormat.Get(),
                                      std::wstring_view(state.edit).substr(0, caret));
                if (caretX < textRight - 2.0f) {
                    state.target->FillRectangle(
                        D2D1::RectF(caretX, frame.top + 4.0f, caretX + 1.0f, frame.bottom - 4.0f),
                        accentBrush.Get());
                }
            }
            break;
        }
        }

        const D2D1_RECT_F resetButton = resetButtonRect(clipped, rowIndex);
        const bool resetHovered = state.hover == kHoverResetBase - i;
        if (resetHovered) {
            state.target->FillRoundedRectangle(D2D1::RoundedRect(resetButton, 5.0f, 5.0f),
                                               accentBrush.Get());
        }
        D2D1_RECT_F resetText = resetButton;
        resetText.left += 5.0f;
        drawText(state.target.Get(), state.smallFormat.Get(), L"Reset", resetText,
                 resetHovered ? backgroundBrush.Get() : mutedBrush.Get());
    }

    const D2D1_RECT_F releases = releasesRect(clipped, state.tab);
    if (releasesVisible(clipped, releases)) {
        const float infoY = releases.top - 50.0f;
        drawText(state.target.Get(), state.valueFormat.Get(), state.versionText,
                 D2D1::RectF(lay.contentX, infoY, lay.contentX + lay.contentWidth,
                             infoY + 20.0f),
                 textBrush.Get());
        drawText(state.target.Get(), state.smallFormat.Get(), state.updateStatusText,
                 D2D1::RectF(lay.contentX, infoY + 22.0f, lay.contentX + lay.contentWidth,
                             infoY + 42.0f),
                 mutedBrush.Get());
        const bool hovered = state.hover == kHoverReleases;
        state.target->FillRoundedRectangle(D2D1::RoundedRect(releases, 5.0f, 5.0f),
                                           hovered ? accentBrush.Get() : surfaceBrush.Get());
        // AN15: the fill alone read as plain text (the surface fill is
        // the same token as the card behind it) - give the link the
        // same bordered-button chrome as Restore/Cancel.
        if (!hovered) {
            state.target->DrawRoundedRectangle(D2D1::RoundedRect(releases, 5.0f, 5.0f),
                                          state.mutedBorderBrush.Get(), 1.0f);
        }
        D2D1_RECT_F releasesText = releases;
        releasesText.left += 10.0f * clipped.scale;
        drawText(state.target.Get(), state.valueFormat.Get(), L"Open releases page", releasesText,
                 hovered ? backgroundBrush.Get() : textBrush.Get());
    }

    state.target->PopAxisAlignedClip();

    // AJ2: a quiet proportional scrollbar at the content column's right edge
    // when the active tab's content is taller than the viewport, so the
    // scrolling is discoverable instead of hidden.
    {
        const float viewportHeight = std::max(0.0f, clipped.viewportBottom - clipped.viewportTop);
        const float extent = contentExtentDip(clipped, state.tab);
        const float maxScroll = maxScrollDip(clipped, state.tab);
        if (maxScroll > 0.0f) {
            const float trackTop = clipped.viewportTop;
            const float trackHeight = viewportHeight;
            const float thumbHeight =
                std::max(24.0f, trackHeight * trackHeight / std::max(extent, 1.0f));
            const float thumbTop =
                trackTop + (trackHeight - thumbHeight) * (state.scrollY / maxScroll);
            const float x = clipped.width - 12.0f;
            state.target->FillRoundedRectangle(
                D2D1::RoundedRect(
                    D2D1::RectF(x, trackTop, x + 3.0f, trackTop + trackHeight), 1.5f, 1.5f),
                state.mutedBorderBrush.Get());
            state.target->FillRoundedRectangle(
                D2D1::RoundedRect(
                    D2D1::RectF(x, thumbTop, x + 3.0f, thumbTop + thumbHeight), 1.5f, 1.5f),
                state.mutedBrush.Get());
        }
    }

    // AI11: explain a technical field label while it is hovered or focused.
    const int helpField =
        (state.hover >= 0 && state.hover < kFieldCount)
            ? state.hover
            : ((state.focus >= 0 && state.focus < kFieldCount) ? state.focus : -1);
    if (helpField >= 0 && !kFields[helpField].help.empty()) {
        // AL2: the help band scales with the small-tier font.
        drawText(state.target.Get(), state.smallFormat.Get(), kFields[helpField].help,
                 D2D1::RectF(lay.contentX, lay.footerY - lay.helpBandHeight,
                             lay.width - 24.0f,
                             lay.footerY - 2.0f * lay.scale),
                 mutedBrush.Get());
    }

    const D2D1_RECT_F footerStatus = D2D1::RectF(
        lay.contentX, lay.footerY + 4.0f, lay.width - 196.0f, lay.height - 6.0f);
    if (state.error.empty()) {
        // AL2: each footer line box scales with the small-tier font.
        drawText(state.target.Get(), state.smallFormat.Get(), state.statusCounts,
                 D2D1::RectF(footerStatus.left, footerStatus.top, footerStatus.right,
                             footerStatus.top + 18.0f * lay.scale),
                 textBrush.Get());
        drawText(state.target.Get(), state.smallFormat.Get(), state.statusFiles,
                 D2D1::RectF(footerStatus.left,
                             footerStatus.top + 18.0f * lay.scale,
                             footerStatus.right, footerStatus.bottom),
                 mutedBrush.Get());
    } else {
        // AJ12: the uniform severity rule - a failure carries the same marker
        // and failure color the popup's status line uses, not a bare accent
        // sentence.
        drawText(state.target.Get(), state.smallFormat.Get(), L"\u2715 " + state.error,
                 footerStatus,
                 state.failureBrush != nullptr ? state.failureBrush.Get() : accentBrush.Get());
    }
    const D2D1_RECT_F cancel = D2D1::RectF(lay.width - 176.0f, lay.footerY,
                                           lay.width - 96.0f,
                                           lay.footerY + lay.buttonHeight);
    const D2D1_RECT_F ok = D2D1::RectF(lay.width - 88.0f, lay.footerY,
                                       lay.width - 16.0f,
                                       lay.footerY + lay.buttonHeight);
    state.target->FillRoundedRectangle(D2D1::RoundedRect(cancel, 5.0f, 5.0f), surfaceBrush.Get());
    state.target->FillRoundedRectangle(D2D1::RoundedRect(ok, 5.0f, 5.0f), accentBrush.Get());
    drawText(state.target.Get(), state.valueFormat.Get(), L"Cancel", cancel, textBrush.Get());
    drawText(state.target.Get(), state.valueFormat.Get(), L"OK", ok, backgroundBrush.Get());

    const HRESULT result = state.target->EndDraw();
    if (result == D2DERR_RECREATE_TARGET) {
        state.target.Reset();
        InvalidateRect(state.hwnd, nullptr, FALSE);
    }
}

void destroyWindow() {
    if (!g_state.has_value()) return;
    State& state = *g_state;
    state.closing = true;
    const HWND hwnd = state.hwnd;
    state.hwnd = nullptr;
    if (hwnd != nullptr) DestroyWindow(hwnd);
    g_state.reset();
    releaseSettingsAccessibility();
}

// AN6: one field's validation message (empty = valid), shared by the
// OK gate (validate below, unchanged messages/order) and the new
// validate-on-field-exit in setFocus. Messages only; no state touched.
std::wstring fieldError(const State& state, int i) {
    const std::wstring text = trim(state.values[i]);
    switch (kFields[i].kind) {
    case Kind::Bool:
    case Kind::Cycle:
        return {};
    case Kind::Int: {
        std::size_t used = 0;
        int value = 0;
        try {
            value = std::stoi(text, &used);
        } catch (...) {
            return L"Enter a whole number.";
        }
        if (used != text.size()) {
            return L"Enter a whole number.";
        }
        if (i == 0) {
            if (value != 1) {
                return L"Config version must be 1.";
            }
        } else if (kFields[i].key ==
                   tapir::settings_keys::FieldId::WindowWidth) {
            // AH10: the popup enforces a 320 floor (config.cpp keeps
            // the default below it) - saving 200 here used to be silently
            // rejected on reload. Validate at the same floor. The field
            // is found by id, not by a hardcoded row index.
            if (value < 320) {
                return L"Width must be at least 320.";
            }
        } else if (value <= 0) {
            return L"Enter a number greater than zero.";
        }
        return {};
    }
    case Kind::Float: {
        std::size_t used = 0;
        float value = 0.0f;
        try {
            value = std::stof(text, &used);
        } catch (...) {
            return L"Enter a number from 0.0 to 1.0.";
        }
        if (used != text.size() || value < 0.0f || value > 1.0f) {
            return L"Enter a number from 0.0 to 1.0.";
        }
        return {};
    }
    case Kind::Color: {
        Rgb parsed{};
        if (!parseHexColor(text, parsed)) {
            return L"Use a color like #2b2b2b.";
        }
        return {};
    }
    case Kind::Hotkey:
        if (!hotkey::parse(text).has_value()) {
            return L"Use Ctrl, Alt, Shift, or Win with one key.";
        }
        return {};
    case Kind::Text:
        if (text.empty()) {
            return L"This field cannot be empty.";
        }
        return {};
    case Kind::List: {
        const auto items = splitList(text);
        if (i == 22) {
            for (const std::wstring& item : items) {
                if (item != L"appsfolder" && item != L"startmenu") {
                    return L"Use appsfolder and startmenu.";
                }
            }
        }
        return {};
    }
    }
    return {};
}

int validate(State& state) {
    for (int i = 0; i < kFieldCount; ++i) {
        std::wstring message = fieldError(state, i);
        if (!message.empty()) {
            state.error = std::move(message);
            state.errorField = i;
            return i;
        }
    }
    state.error.clear();
    state.errorField = -1;
    return -1;
}

// AN6: validate the field being left (after its edit is committed in
// setFocus) and show its message immediately, instead of waiting for
// OK. The move itself is not blocked - OK still jumps to the first
// invalid field with the same message, exactly as before.
void validateFieldOnExit(State& state, int field) {
    std::wstring message = fieldError(state, field);
    if (!message.empty()) {
        state.error = std::move(message);
        state.errorField = field;
    } else if (state.errorField == field) {
        state.error.clear();
        state.errorField = -1;
    }
}

void commitEdit(State& state) {
    if (state.focus >= 0 && state.focus < kFieldCount &&
        kFields[state.focus].kind != Kind::Bool && kFields[state.focus].kind != Kind::Cycle) {
        state.values[state.focus] = state.edit;
    }
}

// AH14: any field value differs from what the dialog opened with, or the
// focused edit buffer has uncommitted text.
bool hasUnsavedEdits(const State& state) {
    for (int i = 0; i < kFieldCount; ++i) {
        if (state.values[i] != state.initialValues[i]) return true;
    }
    return state.focus >= 0 && state.focus < kFieldCount &&
           state.edit != state.values[state.focus];
}

void setFocus(State& state, int focus) {
    if (state.focus == focus) return;
    const int outgoing = state.focus;
    commitEdit(state);
    // AN6: leaving a field validates it now (focus-out / Tab-away /
    // click-away all pass through here), in addition to the OK gate.
    if (outgoing >= 0 && outgoing < kFieldCount) {
        validateFieldOnExit(state, outgoing);
    }
    state.focus = focus;
    state.edit.clear();
    state.caret = 0;
    if (focus >= 0 && focus < kFieldCount &&
        kFields[focus].kind != Kind::Bool && kFields[focus].kind != Kind::Cycle) {
        state.edit = state.values[focus];
        state.caret = state.edit.size();
    }
    // AJ2: keyboard focus always lands in the clipped viewport.
    ensureFocusVisible(state, layout(state));
    InvalidateRect(state.hwnd, nullptr, FALSE);
    // AH1: let assistive tech follow keyboard focus through the exposed tree.
    notifySettingsFocus(state);
}

bool isEditable(const State& state, int focus) {
    return focus >= 0 && focus < kFieldCount && kFields[focus].tab == state.tab &&
           kFields[focus].kind != Kind::Bool && kFields[focus].kind != Kind::Cycle &&
           // AJ12: the schema version is app-owned, not a user value.
           kFields[focus].key != tapir::settings_keys::FieldId::GeneralVersion;
}

void cycleField(State& state, int field, int step) {
    std::vector<std::wstring> options;
    cycleOptions(field, options);
    if (options.empty()) return;
    const auto found = std::find(options.begin(), options.end(), state.values[field]);
    std::size_t index = 0;
    if (found != options.end()) {
        index = static_cast<std::size_t>(found - options.begin());
    }
    index = (index + static_cast<std::size_t>(step) + options.size()) % options.size();
    state.values[field] = options[index];
    if (kFields[field].key == tapir::settings_keys::FieldId::ThemePreset ||
        kFields[field].key == tapir::settings_keys::FieldId::ThemeMode) {
        const ThemeMode mode = state.values[25] == L"light" ? ThemeMode::Light : ThemeMode::Dark;
        const auto palette = tapir::themes::builtinPalette(state.values[24], mode);
        if (palette) {
            state.values[7] = config_writer::colorText(palette->background);
            state.values[8] = config_writer::colorText(palette->foreground);
            state.values[9] = config_writer::colorText(palette->accent);
            state.values[10] = config_writer::colorText(palette->muted);
            state.values[11] = config_writer::colorText(palette->surface);
            state.values[12] = config_writer::colorText(palette->selection);
        }
    }
    InvalidateRect(state.hwnd, nullptr, FALSE);
}

// Resetting only rewrites the editor's in-memory value from the canonical
// default in config.h. Nothing is written to config.toml until OK, so Cancel
// after a reset still leaves the file untouched.
void resetField(State& state, int field) {
    if (field < 0 || field >= kFieldCount) return;
    state.values[field] = config_writer::settingsText(
        defaultSettings(), tapir::settings_keys::dottedName(kFields[field].key));
    if (state.focus == field) {
        state.edit = state.values[field];
        state.caret = state.edit.size();
    }
    state.error.clear();
    state.errorField = -1;
    InvalidateRect(state.hwnd, nullptr, FALSE);
}

void resetAllFields(State& state) {
    const Settings defaults = defaultSettings();
    for (int i = 0; i < kFieldCount; ++i) {
        state.values[i] = config_writer::settingsText(
            defaults, tapir::settings_keys::dottedName(kFields[i].key));
    }
    if (state.focus >= 0 && state.focus < kFieldCount) {
        state.edit = state.values[state.focus];
        state.caret = state.edit.size();
    }
    state.error.clear();
    state.errorField = -1;
    InvalidateRect(state.hwnd, nullptr, FALSE);
}

// AM15: Restore all defaults used to execute instantly from the button,
// Ctrl+Shift+R and AT Invoke alike. Confirm first, mirroring the
// dirty-Cancel prompt (cancel(), MB_DEFBUTTON2 = default No); saying No
// leaves every value untouched. Nothing reaches config.toml until OK
// either way, so Cancel/Esc after a confirmed restore still discards.
void confirmResetAll(State& state) {
    const std::wstring title = settingsWindowName();
    const int answer = MessageBoxW(
        state.hwnd,
        L"Restore all defaults? Every value in this window will be reset.",
        title.c_str(), MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);
    if (answer == IDYES) resetAllFields(state);
}

void accept(State& state) {
    commitEdit(state);
    const int invalid = validate(state);
    if (invalid >= 0) {
        state.tab = kFields[invalid].tab;
        setFocus(state, invalid);
        InvalidateRect(state.hwnd, nullptr, FALSE);
        return;
    }
    Result result;
    result.ok = true;
    for (int i = 0; i < kFieldCount; ++i) {
        config_writer::Value value;
        value.key = tapir::settings_keys::dottedName(kFields[i].key);
        const std::wstring text = trim(state.values[i]);
        switch (kFields[i].kind) {
        case Kind::Bool:
            value.text = util::wideToUtf8(text);
            break;
        case Kind::Int:
        case Kind::Float:
            value.text = util::wideToUtf8(text);
            break;
        case Kind::Hotkey:
        case Kind::Text:
        case Kind::Color:
            value.text = quotedValue(text);
            break;
        case Kind::Cycle:
            if (i == 13 && !text.empty() && text.front() >= L'0' && text.front() <= L'9') {
                value.text = util::wideToUtf8(text);
            } else {
                value.text = quotedValue(text);
            }
            break;
        case Kind::List:
            value.text = arrayLiteral(splitList(text));
            break;
        }
        result.values.push_back(std::move(value));
    }
    const DoneCallback done = state.done;
    // AJ5: a failed apply keeps the dialog (and every edit) alive and shows
    // the failure; only an applied result closes it.
    if (done != nullptr) {
        const std::wstring failure = done(result);
        if (!failure.empty()) {
            state.error = failure;
            state.errorField = -1;
            InvalidateRect(state.hwnd, nullptr, FALSE);
            return;
        }
    }
    destroyWindow();
}

void cancel(State& state) {
    // AH14: Cancel/Esc/WM_CLOSE on a dirty draft asks first - one Esc used
    // to discard a whole editing session with no warning.
    if (hasUnsavedEdits(state)) {
        const std::wstring title = settingsWindowName();
        const int answer = MessageBoxW(
            state.hwnd, L"Discard your changes?", title.c_str(),
            MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);
        if (answer != IDYES) return;
    }
    const DoneCallback done = state.done;
    Result result;
    result.ok = false;
    if (done != nullptr) done(result);
    destroyWindow();
}

void recordKey(State& state, WPARAM key) {
    if (key == VK_ESCAPE) {
        state.recording = false;
        InvalidateRect(state.hwnd, nullptr, FALSE);
        return;
    }
    if (key == VK_CONTROL || key == VK_MENU || key == VK_SHIFT || key == VK_LWIN ||
        key == VK_RWIN) {
        return;
    }
    unsigned modifiers = 0;
    if (GetKeyState(VK_CONTROL) & 0x8000) modifiers |= hotkey::Ctrl;
    if (GetKeyState(VK_MENU) & 0x8000) modifiers |= hotkey::Alt;
    if (GetKeyState(VK_SHIFT) & 0x8000) modifiers |= hotkey::Shift;
    if ((GetKeyState(VK_LWIN) & 0x8000) || (GetKeyState(VK_RWIN) & 0x8000)) {
        modifiers |= hotkey::Win;
    }
    std::wstring name;
    if (key >= 'A' && key <= 'Z') name = static_cast<wchar_t>(key);
    else if (key >= '0' && key <= '9') name = static_cast<wchar_t>(key);
    else if (key >= VK_F1 && key <= VK_F12) {
        name = L"F" + std::to_wstring(key - VK_F1 + 1);
    } else if (key == VK_SPACE) {
        name = L"Space";
    } else {
        state.error = L"That key cannot be used as a hotkey.";
        return;
    }
    std::wstring text;
    if (modifiers & hotkey::Ctrl) text += L"Ctrl+";
    if (modifiers & hotkey::Alt) text += L"Alt+";
    if (modifiers & hotkey::Shift) text += L"Shift+";
    if (modifiers & hotkey::Win) text += L"Win+";
    text += name;
    if (modifiers == 0 || !hotkey::parse(text).has_value()) {
        state.error = L"Use at least one modifier key.";
        return;
    }
    state.values[1] = text;
    state.recording = false;
    state.error.clear();
    InvalidateRect(state.hwnd, nullptr, FALSE);
}

void onKeyDown(State& state, WPARAM key) {
    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    if (state.recording) {
        recordKey(state, key);
        return;
    }
    if (ctrl && key == 'R') {
        // Ctrl+R reverts the focused field; Ctrl+Shift+R restores every field.
        if ((GetKeyState(VK_SHIFT) & 0x8000) != 0) {
            confirmResetAll(state);
        } else if (state.focus >= 0 && state.focus < kFieldCount) {
            resetField(state, state.focus);
        }
        return;
    }
    switch (key) {
    case VK_ESCAPE:
        cancel(state);
        return;
    case VK_RETURN:
        accept(state);
        return;
    case VK_PRIOR:
    case VK_NEXT: {
        // AJ2: page the content column when it is taller than the viewport.
        const Layout lay = layout(state);
        const float page =
            std::max(kRowHeight, lay.viewportBottom - lay.viewportTop - kRowHeight);
        state.scrollY += key == VK_PRIOR ? -page : page;
        clampScroll(state, lay);
        InvalidateRect(state.hwnd, nullptr, FALSE);
        return;
    }
    case VK_TAB: {
        const bool back = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        int next = state.focus - 1;
        if (back) {
            if (state.focus == kFocusTabs) next = kFocusCancel;
            else if (state.focus == kFocusCancel) next = kFocusOk;
            else if (state.focus == kFocusOk) {
                const int last = rowCount(state.tab) - 1;
                next = last >= 0 ? last : kFocusTabs;
            } else if (state.focus <= 0) next = kFocusTabs;
            else {
                int index = state.focus - 1;
                while (index >= 0 && kFields[index].tab != state.tab) --index;
                next = index >= 0 ? index : kFocusTabs;
            }
        } else {
            if (state.focus == kFocusTabs) {
                next = -1;
                for (int i = 0; i < kFieldCount; ++i) {
                    if (kFields[i].tab == state.tab) { next = i; break; }
                }
                if (next < 0) next = kFocusOk;
            } else if (state.focus >= 0) {
                int index = state.focus + 1;
                while (index < kFieldCount && kFields[index].tab != state.tab) ++index;
                next = index < kFieldCount ? index : kFocusOk;
            } else if (state.focus == kFocusOk) next = kFocusCancel;
            else next = kFocusTabs;
        }
        setFocus(state, next);
        return;
    }
    case VK_LEFT:
        if (state.focus == kFocusTabs) {
            state.tab = (state.tab + kTabCount - 1) % kTabCount;
            state.scrollY = 0.0f;
            InvalidateRect(state.hwnd, nullptr, FALSE);
        } else if (isEditable(state, state.focus)) {
            // AM5: editable fields move the caret (focus lands caret-at-end,
            // so without this Left was dead); cycle fields still cycle.
            if (state.caret > 0) {
                --state.caret;
                InvalidateRect(state.hwnd, nullptr, FALSE);
            }
        } else if (state.focus >= 0 && kFields[state.focus].kind == Kind::Cycle) {
            cycleField(state, state.focus, -1);
        }
        return;
    case VK_RIGHT:
        if (state.focus == kFocusTabs) {
            state.tab = (state.tab + 1) % kTabCount;
            state.scrollY = 0.0f;
            InvalidateRect(state.hwnd, nullptr, FALSE);
        } else if (isEditable(state, state.focus)) {
            // AM5: caret movement in editable fields (see VK_LEFT).
            if (state.caret < state.edit.size()) {
                ++state.caret;
                InvalidateRect(state.hwnd, nullptr, FALSE);
            }
        } else if (state.focus >= 0 && kFields[state.focus].kind == Kind::Cycle) {
            cycleField(state, state.focus, 1);
        }
        return;
    case VK_SPACE:
        if (state.focus >= 0 && kFields[state.focus].kind == Kind::Bool) {
            state.values[state.focus] =
                state.values[state.focus] == L"true" ? L"false" : L"true";
            InvalidateRect(state.hwnd, nullptr, FALSE);
        }
        return;
    case VK_BACK:
        if (isEditable(state, state.focus) && !state.edit.empty() && state.caret > 0) {
            state.edit.erase(state.caret - 1, 1);
            --state.caret;
            InvalidateRect(state.hwnd, nullptr, FALSE);
        }
        return;
    case VK_DELETE:
        if (isEditable(state, state.focus) && state.caret < state.edit.size()) {
            state.edit.erase(state.caret, 1);
            InvalidateRect(state.hwnd, nullptr, FALSE);
        }
        return;
    case VK_HOME:
        if (isEditable(state, state.focus)) {
            state.caret = 0;
            InvalidateRect(state.hwnd, nullptr, FALSE);
        }
        return;
    case VK_END:
        if (isEditable(state, state.focus)) {
            state.caret = state.edit.size();
            InvalidateRect(state.hwnd, nullptr, FALSE);
        }
        return;
    default:
        break;
    }
    if (ctrl && key >= 'A' && key <= 'Z') return;
    if (isEditable(state, state.focus) && key >= VK_LEFT && key <= VK_DOWN) {
        if (key == VK_LEFT && state.caret > 0) --state.caret;
        if (key == VK_RIGHT && state.caret < state.edit.size()) ++state.caret;
        InvalidateRect(state.hwnd, nullptr, FALSE);
    }
}

LRESULT CALLBACK wndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_CREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        State* state = reinterpret_cast<State*>(create->lpCreateParams);
        if (state != nullptr) {
            state->hwnd = hwnd;
            state->dpi = GetDpiForWindow(hwnd);
            if (!createResources(*state)) {
                destroyWindow();
                return -1;
            }
            RECT rect{};
            GetClientRect(hwnd, &rect);
            state->target->Resize(D2D1::SizeU(
                static_cast<UINT32>(std::max(1L, rect.right - rect.left)),
                static_cast<UINT32>(std::max(1L, rect.bottom - rect.top))));
        }
        return 0;
    }
    // AJ2: minimum-size guard - WM_GETMINMAXINFO arrives before WM_CREATE, so
    // this branch must not depend on the per-window State. 560x360 DIP keeps
    // the five tabs, one full row and the footer usable; a smaller work area
    // wins over the floor so the dialog never leaves the screen.
    if (message == WM_GETMINMAXINFO) {
        // Fill the system defaults first (max track = work area, etc.); this
        // handler used to return without them, leaving the caller's zeroed
        // fields in place and making some resizes silently no-op.
        DefWindowProcW(hwnd, message, wParam, lParam);
        auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
        if (info != nullptr) {
            const unsigned dpi = GetDpiForWindow(hwnd);
            const float scale = dpi != 0 ? static_cast<float>(dpi) / 96.0f : 1.0f;
            // The floor must also fit the scaled label column, so it grows
            // with the Windows text-size factor like the layout does.
            // AL2: the floor itself is unchanged by the responsive layout —
            // at the floor the rows stack (label above control) instead of
            // the window growing further.
            const float textScale = render::textScaleFactor();
            const float minWidthDip = std::max(560.0f, 342.0f + 176.0f * textScale);
            int minWidth = static_cast<int>(minWidthDip * scale);
            int minHeight = static_cast<int>(360.0f * textScale * scale);
            MONITORINFO monitor{};
            monitor.cbSize = sizeof(monitor);
            if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor)) {
                minWidth = std::min(
                    minWidth, static_cast<int>(monitor.rcWork.right - monitor.rcWork.left));
                minHeight = std::min(
                    minHeight, static_cast<int>(monitor.rcWork.bottom - monitor.rcWork.top));
            }
            info->ptMinTrackSize.x =
                std::min<LONG>(static_cast<LONG>(minWidth), info->ptMaxTrackSize.x);
            info->ptMinTrackSize.y =
                std::min<LONG>(static_cast<LONG>(minHeight), info->ptMaxTrackSize.y);
        }
        return 0;
    }
    State* state = reinterpret_cast<State*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (state == nullptr) return DefWindowProcW(hwnd, message, wParam, lParam);

    switch (message) {
    case WM_MOUSEWHEEL: {
        // AJ2: wheel scrolls the content column; the clamp keeps overscroll
        // from accumulating.
        const Layout lay = layout(*state);
        const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
        state->scrollY -= static_cast<float>(delta) / static_cast<float>(WHEEL_DELTA) *
                          3.0f * (kRowHeight + kRowGap);
        clampScroll(*state, lay);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        BeginPaint(hwnd, &paint);
        draw(*state);
        EndPaint(hwnd, &paint);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_GETOBJECT:
        // AH1: expose the custom-drawn controls as an MSAA client object
        // (UIA reaches it through the MSAA proxy). Same OBJID_CLIENT
        // contract the popup answers. AI2: UIA's UiaRootObjectId probe gets
        // the native fragment root instead, so the UIA tree has real
        // children rather than an empty proxy walk.
        if (static_cast<LONG>(lParam) == UiaRootObjectId) {
            return settingsRawObject(hwnd, wParam, lParam);
        }
        if (static_cast<LONG>(lParam) == OBJID_CLIENT) {
            return settingsAccessibleObject(wParam);
        }
        break;
    case WM_SIZE:
        if (state->target != nullptr) {
            state->target->Resize(D2D1::SizeU(
                static_cast<UINT32>(std::max<int>(1, LOWORD(lParam))),
                static_cast<UINT32>(std::max<int>(1, HIWORD(lParam)))));
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_DPICHANGED:
        state->dpi = static_cast<unsigned>(LOWORD(wParam));
        // Apply the system-suggested rect (the popup does the same), so the
        // window lands at the right place and size for the new DPI; the
        // resize arrives as WM_SIZE.
        if (const auto* suggested = reinterpret_cast<const RECT*>(lParam)) {
            SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                         suggested->right - suggested->left,
                         suggested->bottom - suggested->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        }
        if (state->target != nullptr) {
            state->target->SetDpi(static_cast<float>(state->dpi),
                                  static_cast<float>(state->dpi));
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_SETTINGCHANGE:
    case WM_THEMECHANGED: {
        // AJ4: apply a live text-size change (the palette follows the
        // high-contrast state on its own through the brush signature).
        const float scale = render::textScaleFactor();
        if (scale != state->textScale) {
            // AL14/AJ4 caveat: assign the new scale only AFTER the formats
            // built at it succeed — otherwise layout metrics would use the
            // new scale against the old (smaller) live formats and clip.
            // createFormats is transactional: on failure the old formats
            // stay live, and the failure is surfaced instead of ignored.
            const float previousScale = state->textScale;
            state->textScale = scale;
            if (!createFormats(*state)) {
                state->textScale = previousScale;
                state->error = L"Could not apply the new text size; keeping the last one.";
            }
            clampScroll(*state, layout(*state));
        }
        state->brushSignature.clear();
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        onKeyDown(*state, wParam);
        return 0;
    case WM_CHAR: {
        if (state->recording) return 0;
        if (isEditable(*state, state->focus) && wParam >= 32 && wParam != 127) {
            if (state->caret <= state->edit.size()) {
                state->edit.insert(state->caret, 1, static_cast<wchar_t>(wParam));
                ++state->caret;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        return 0;
    }
    case WM_LBUTTONDOWN: {
        const Layout lay = layout(*state);
        const float x = static_cast<float>(GET_X_LPARAM(lParam)) * 96.0f /
                        static_cast<float>(state->dpi);
        const float y = static_cast<float>(GET_Y_LPARAM(lParam)) * 96.0f /
                        static_cast<float>(state->dpi);
        const D2D1_RECT_F releases = releasesRect(lay, state->tab);
        if (releasesVisible(lay, releases) && x >= releases.left && x <= releases.right &&
            y >= releases.top && y <= releases.bottom) {
            ShellExecuteW(nullptr, L"open", state->url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return 0;
        }
        if (y >= lay.footerY && y <= lay.footerY + lay.buttonHeight) {
            if (x >= lay.width - 88.0f && x <= lay.width - 16.0f) {
                accept(*state);
                return 0;
            }
            if (x >= lay.width - 176.0f && x <= lay.width - 96.0f) {
                cancel(*state);
                return 0;
            }
        }
        if (restoreAllAtPoint(x, y, lay)) {
            confirmResetAll(*state);
            return 0;
        }
        const int tab = tabAtPoint(x, y, lay);
        if (tab >= 0) {
            state->tab = tab;
            state->scrollY = 0.0f;
            setFocus(*state, kFocusTabs);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        // The per-field reset button sits outside the row's value box, so it is
        // tested before the field itself.
        const int reset = resetAtPoint(*state, x, y, lay);
        if (reset >= 0) {
            setFocus(*state, reset);
            resetField(*state, reset);
            return 0;
        }
        const int field = fieldAtPoint(*state, x, y, lay);
        if (field >= 0) {
            if (state->focus == field && kFields[field].kind == Kind::Hotkey) {
                const float buttonLeft =
                    rowRect(lay, 0).right -
                    hotkeyButtonWidthDip(lay.scale, state->recording);
                if (x >= buttonLeft) {
                    state->recording = !state->recording;
                    state->error.clear();
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                }
            }
            setFocus(*state, field);
            if (kFields[field].kind == Kind::Bool) {
                state->values[field] = state->values[field] == L"true" ? L"false" : L"true";
            } else if (kFields[field].kind == Kind::Cycle) {
                // AM16: the painted "< >" hint is clickable - its left
                // half cycles back, the rest of the field forward (the
                // old forward-only click hid the backwards direction).
                const float frameRight = rowRect(lay, 0).right;
                const float hintLeft = frameRight - 34.0f * lay.scale;
                const int step =
                    (x >= hintLeft && x < hintLeft + 17.0f * lay.scale) ? -1 : 1;
                cycleField(*state, field, step);
            } else if (kFields[field].kind == Kind::Hotkey) {
                state->recording = true;
                state->error.clear();
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        commitEdit(*state);
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (!state->trackingMouse) {
            TRACKMOUSEEVENT track{};
            track.cbSize = sizeof(track);
            track.dwFlags = TME_LEAVE;
            track.hwndTrack = hwnd;
            TrackMouseEvent(&track);
            state->trackingMouse = true;
        }
        const Layout lay = layout(*state);
        const float x = static_cast<float>(GET_X_LPARAM(lParam)) * 96.0f /
                        static_cast<float>(state->dpi);
        const float y = static_cast<float>(GET_Y_LPARAM(lParam)) * 96.0f /
                        static_cast<float>(state->dpi);
        int hover = -999;
        const int reset = resetAtPoint(*state, x, y, lay);
        const int tab = tabAtPoint(x, y, lay);
        if (restoreAllAtPoint(x, y, lay)) hover = kHoverRestoreAll;
        else if (reset >= 0) hover = kHoverResetBase - reset;
        else if (tab >= 0) hover = kFocusTabs - 100 - tab;
        else {
            const int field = fieldAtPoint(*state, x, y, lay);
            if (field >= 0) hover = field;
            else {
                const D2D1_RECT_F releases = releasesRect(lay, state->tab);
                if (releasesVisible(lay, releases) && x >= releases.left &&
                    x <= releases.right && y >= releases.top && y <= releases.bottom) {
                    hover = kHoverReleases;
                }
            }
        }
        if (hover != state->hover) {
            state->hover = hover;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        state->trackingMouse = false;
        state->hover = -999;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_CLOSE:
        cancel(*state);
        return 0;
    case WM_NCDESTROY:
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

bool registerWindow() {
    static bool registered = false;
    if (registered) return true;
    WNDCLASSW wc{};
    wc.lpfnWndProc = &wndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    wc.lpszClassName = class_name();
    if (RegisterClassW(&wc) == 0) return false;
    registered = true;
    return true;
}

unsigned dpiForCursorMonitor() {
    POINT point{};
    if (!GetCursorPos(&point)) return GetDpiForSystem();
    const HMONITOR monitor = MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST);
    UINT dpiX = 0;
    UINT dpiY = 0;
    if (SUCCEEDED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dpiX, &dpiY)) && dpiX != 0) {
        return static_cast<unsigned>(dpiX);
    }
    return GetDpiForSystem();
}

// AH1: the Settings window is custom-drawn with no child HWNDs, so it had no
// accessibility tree at all. This MSAA client object exposes the painted
// controls as simple children (UIA reaches it through the MSAA proxy):
//
//   Pane "<kAppName> Settings"
//   ├─ PageTab General/Appearance/Window/History/Advanced (selected marked)
//   ├─ PushButton Restore all defaults
//   ├─ per row: StaticText label, control (CheckButton / ComboBox / Text),
//   │  PushButton Reset <label> (+ Record hotkey on the Hotkey row)
//   ├─ PushButton Open releases page / OK / Cancel
//   └─ StaticText version, update status, counts, files (or the error)
//
// Child ids are positions in that live list (1-based), recomputed per call:
// the dialog's state changes only on user action, and clients re-query after
// the events raised below.

enum class SettingsAction {
    None,
    SelectTab,
    FocusField,
    ToggleBool,
    CycleField,
    ToggleRecording,
    ResetField,
    ResetAll,
    OpenReleases,
    Accept,
    Cancel
};

struct SettingsItem {
    std::wstring name;
    std::wstring value;
    // AI11: one-line explanation of a technical field label (AT description
    // and the hint line above the footer).
    std::wstring help;
    long role = ROLE_SYSTEM_STATICTEXT;
    long state = 0;
    SettingsAction action = SettingsAction::None;
    int field = -1;
    int tab = -1;
    D2D1_RECT_F rect{};
    bool hasRect = false;
    bool focusable = false;
    std::wstring defaultAction;
    std::wstring shortcut;
};

void notifySettingsFocus(const State& state); // defined after the accessible object

std::vector<SettingsItem> settingsItems(State& state) {
    std::vector<SettingsItem> items;
    const Layout lay = layout(state);
    const bool laid = state.target != nullptr;

    const auto add = [&items](SettingsItem item) {
        items.push_back(std::move(item));
    };

    for (int i = 0; i < kTabCount; ++i) {
        SettingsItem item;
        item.name = kTabs[i];
        item.role = ROLE_SYSTEM_PAGETAB;
        item.action = SettingsAction::SelectTab;
        item.tab = i;
        item.focusable = true;
        item.defaultAction = L"Select";
        if (i == state.tab) item.state |= STATE_SYSTEM_SELECTED;
        if (state.focus == kFocusTabs && i == state.tab) item.state |= STATE_SYSTEM_FOCUSED;
        if (laid) {
            item.rect = D2D1::RectF(lay.tabX + 6.0f, lay.tabY + i * lay.tabHeight,
                                    lay.tabX + lay.sidebarWidth - 6.0f,
                                    lay.tabY + (i + 1) * lay.tabHeight - 4.0f);
            item.hasRect = true;
        }
        add(std::move(item));
    }
    {
        SettingsItem item;
        item.name = L"Restore all defaults";
        item.role = ROLE_SYSTEM_PUSHBUTTON;
        item.action = SettingsAction::ResetAll;
        item.focusable = true;
        item.defaultAction = L"Press";
        if (laid) {
            item.rect = restoreAllRect(lay);
            item.hasRect = item.rect.bottom <= lay.footerY - 8.0f;
        }
        add(std::move(item));
    }

    int row = 0;
    for (int i = 0; i < kFieldCount; ++i) {
        if (kFields[i].tab != state.tab) continue;
        const D2D1_RECT_F rect = rowRect(lay, row);
        {
            SettingsItem item;
            item.name = kFields[i].label;
            item.help = kFields[i].help;
            item.role = ROLE_SYSTEM_STATICTEXT;
            if (laid) {
                item.rect = D2D1::RectF(lay.labelX, rect.top, lay.controlX - 10.0f,
                                        rect.bottom);
                item.hasRect = true;
            }
            add(std::move(item));
        }
        {
            SettingsItem item;
            item.name = kFields[i].label;
            item.help = kFields[i].help;
            item.field = i;
            item.focusable = true;
            if (laid) {
                item.rect = rect;
                item.hasRect = true;
            }
            if (state.focus == i) item.state |= STATE_SYSTEM_FOCUSED;
            switch (kFields[i].kind) {
            case Kind::Bool:
                item.role = ROLE_SYSTEM_CHECKBUTTON;
                item.value = state.values[i] == L"true" ? L"Enabled" : L"Disabled";
                if (state.values[i] == L"true") item.state |= STATE_SYSTEM_CHECKED;
                item.action = SettingsAction::ToggleBool;
                item.defaultAction = L"Toggle";
                break;
            case Kind::Cycle:
                item.role = ROLE_SYSTEM_COMBOBOX;
                item.value = state.values[i];
                item.action = SettingsAction::CycleField;
                item.defaultAction = L"Next value";
                break;
            case Kind::Hotkey:
                item.role = ROLE_SYSTEM_TEXT;
                item.value = state.values[i];
                item.action = SettingsAction::FocusField;
                item.defaultAction = L"Focus";
                break;
            default:
                item.role = ROLE_SYSTEM_TEXT;
                item.value = state.focus == i ? state.edit : state.values[i];
                item.action = SettingsAction::FocusField;
                item.defaultAction = L"Focus";
                break;
            }
            add(std::move(item));
        }
        {
            SettingsItem item;
            item.name = std::wstring(L"Reset ") + kFields[i].label;
            item.role = ROLE_SYSTEM_PUSHBUTTON;
            item.action = SettingsAction::ResetField;
            item.field = i;
            item.defaultAction = L"Press";
            if (laid) {
                item.rect = resetButtonRect(lay, row);
                item.hasRect = true;
            }
            add(std::move(item));
        }
        if (kFields[i].kind == Kind::Hotkey) {
            SettingsItem item;
            item.name = state.recording ? L"Stop recording the hotkey"
                                        : L"Record the hotkey";
            item.role = ROLE_SYSTEM_PUSHBUTTON;
            item.action = SettingsAction::ToggleRecording;
            item.field = i;
            item.defaultAction = L"Press";
            if (laid) {
                item.rect = D2D1::RectF(
                    rect.right -
                        hotkeyButtonWidthDip(
                            std::max(1.0f, state.textScale), state.recording),
                    rect.top + 3.0f, rect.right,
                                        rect.bottom - 3.0f);
                item.hasRect = true;
            }
            add(std::move(item));
        }
        ++row;
    }

    if (laid) {
        const D2D1_RECT_F releases = releasesRect(lay, state.tab);
        if (releasesVisible(lay, releases)) {
            SettingsItem item;
            item.name = L"Open releases page";
            item.role = ROLE_SYSTEM_PUSHBUTTON;
            item.action = SettingsAction::OpenReleases;
            item.focusable = true;
            item.defaultAction = L"Press";
            item.rect = releases;
            item.hasRect = true;
            add(std::move(item));
        }
    }
    {
        SettingsItem item;
        item.name = state.versionText;
        add(std::move(item));
    }
    {
        SettingsItem item;
        item.name = state.updateStatusText;
        add(std::move(item));
    }
    // AM20: three stable slots (counts, files, error) in every state -
    // an error replaces the counts/files TEXT (the paint does the same),
    // never the slot count, so OK/Cancel child ids do not renumber when
    // an error appears or clears. This one builder feeds both the MSAA
    // simple children and the UIA fragments, so both stay stable.
    {
        SettingsItem counts;
        counts.name = state.error.empty() ? state.statusCounts : std::wstring{};
        add(std::move(counts));
        SettingsItem files;
        files.name = state.error.empty() ? state.statusFiles : std::wstring{};
        add(std::move(files));
        SettingsItem error;
        error.name = state.error;
        add(std::move(error));
    }
    {
        SettingsItem item;
        item.name = L"OK";
        item.role = ROLE_SYSTEM_PUSHBUTTON;
        item.action = SettingsAction::Accept;
        item.focusable = true;
        item.defaultAction = L"Press";
        item.shortcut = L"Enter";
        if (state.focus == kFocusOk) item.state |= STATE_SYSTEM_FOCUSED;
        if (laid) {
            item.rect = D2D1::RectF(lay.width - 88.0f, lay.footerY,
                                    lay.width - 16.0f, lay.footerY + lay.buttonHeight);
            item.hasRect = true;
        }
        add(std::move(item));
    }
    {
        SettingsItem item;
        item.name = L"Cancel";
        item.role = ROLE_SYSTEM_PUSHBUTTON;
        item.action = SettingsAction::Cancel;
        item.focusable = true;
        item.defaultAction = L"Press";
        item.shortcut = L"Esc";
        if (state.focus == kFocusCancel) item.state |= STATE_SYSTEM_FOCUSED;
        if (laid) {
            item.rect = D2D1::RectF(lay.width - 176.0f, lay.footerY,
                                    lay.width - 96.0f, lay.footerY + lay.buttonHeight);
            item.hasRect = true;
        }
        add(std::move(item));
    }
    return items;
}

long focusedSettingsChildId(State& state) {
    const std::vector<SettingsItem> items = settingsItems(state);
    for (std::size_t i = 0; i < items.size(); ++i) {
        if ((items[i].state & STATE_SYSTEM_FOCUSED) != 0) {
            return static_cast<long>(i + 1);
        }
    }
    return 0;
}

void notifySettingsFocus(const State& state) {
    State& mutableState = const_cast<State&>(state);
    const long id = focusedSettingsChildId(mutableState);
    if (id > 0 && state.hwnd != nullptr) {
        NotifyWinEvent(EVENT_OBJECT_FOCUS, state.hwnd, OBJID_CLIENT, id);
    }
}

void performSettingsAction(State& state, const SettingsItem& item) {
    switch (item.action) {
    case SettingsAction::SelectTab:
        state.tab = item.tab;
        // AL2/B: AT tab-select resets the scroll like mouse/keyboard do.
        state.scrollY = 0.0f;
        setFocus(state, kFocusTabs);
        break;
    case SettingsAction::FocusField:
        setFocus(state, item.field);
        break;
    case SettingsAction::ToggleBool:
        setFocus(state, item.field);
        if (item.field >= 0 && item.field < kFieldCount) {
            state.values[item.field] =
                state.values[item.field] == L"true" ? L"false" : L"true";
            InvalidateRect(state.hwnd, nullptr, FALSE);
        }
        break;
    case SettingsAction::CycleField:
        setFocus(state, item.field);
        cycleField(state, item.field, 1);
        break;
    case SettingsAction::ToggleRecording:
        setFocus(state, item.field);
        state.recording = !state.recording;
        state.error.clear();
        InvalidateRect(state.hwnd, nullptr, FALSE);
        break;
    case SettingsAction::ResetField:
        resetField(state, item.field);
        break;
    case SettingsAction::ResetAll:
        confirmResetAll(state);
        break;
    case SettingsAction::OpenReleases:
        ShellExecuteW(nullptr, L"open", state.url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        break;
    case SettingsAction::Accept:
        accept(state);
        return;
    case SettingsAction::Cancel:
        cancel(state);
        return;
    default:
        return;
    }
    notifySettingsFocus(state);
}

// AH1: one raw provider per MSAA simple child, reachable through
// IAccessibleEx::GetObjectForChild (the documented MSAA-to-UIA upgrade path,
// same as the popup). It carries the properties a UIA client needs to read
// the control and the Invoke/Value patterns to operate it.
HRESULT setSettingsBstr(BSTR* out, std::wstring_view text) {
    if (out == nullptr) return E_INVALIDARG;
    BSTR bstr = SysAllocStringLen(text.data(), static_cast<UINT>(text.size()));
    if (bstr == nullptr) return E_OUTOFMEMORY;
    *out = bstr;
    return S_OK;
}

HRESULT setSettingsBstrV(VARIANT* out, std::wstring_view text) {
    if (out == nullptr) return E_INVALIDARG;
    BSTR bstr = nullptr;
    const HRESULT result = setSettingsBstr(&bstr, text);
    if (FAILED(result)) return result;
    out->vt = VT_BSTR;
    out->bstrVal = bstr;
    return S_OK;
}

// AI2: native UIA fragment tree. The MSAA object below stays the legacy
// view; UIA clients get real fragments (root + one per settings item) so a
// Narrator descendant walk is not empty. Defined after SettingsAccessible.
class SettingsRootProvider;
// Defined with the root provider after SettingsAccessible; declared here
// because the child provider's get_FragmentRoot reads it.
extern Microsoft::WRL::ComPtr<IRawElementProviderFragmentRoot> g_settingsRoot;
IRawElementProviderFragment* settingsRootFragment() noexcept;
IRawElementProviderFragment* settingsChildFragment(long childId) noexcept;
long settingsChildCount() noexcept;

// AJ12 thread-safety: deliberately NOT agile (no FtmBase/IMarshal). The
// providers read g_state, which only the UI thread mutates; apartment-bound
// objects make COM marshal every UIA/MSAA call onto that thread instead of
// letting a UIA client thread race the settings state.
class SettingsChildProvider final : public IAccessible,
                                    public IAccessibleEx,
                                    public IRawElementProviderSimple,
                                    public IRawElementProviderFragment,
                                    public IInvokeProvider,
                                    public IValueProvider {
public:
    SettingsChildProvider(long childId, IAccessible* parent)
        : childId_(childId), parent_(parent) {}

    // IUnknown --------------------------------------------------------------
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (ppvObject == nullptr) return E_POINTER;
        *ppvObject = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDispatch) ||
            IsEqualIID(riid, IID_IAccessible)) {
            *ppvObject = static_cast<IAccessible*>(this);
        } else if (IsEqualIID(riid, IID_IAccessibleEx)) {
            *ppvObject = static_cast<IAccessibleEx*>(this);
        } else if (IsEqualIID(riid, IID_IRawElementProviderSimple)) {
            *ppvObject = static_cast<IRawElementProviderSimple*>(this);
        } else if (IsEqualIID(riid, IID_IRawElementProviderFragment)) {
            *ppvObject = static_cast<IRawElementProviderFragment*>(this);
        } else if (IsEqualIID(riid, IID_IInvokeProvider)) {
            *ppvObject = static_cast<IInvokeProvider*>(this);
        } else if (IsEqualIID(riid, IID_IValueProvider)) {
            *ppvObject = static_cast<IValueProvider*>(this);
        } else {
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override {
        return static_cast<ULONG>(std::atomic_fetch_add(&refCount_, 1) + 1);
    }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG refs = static_cast<ULONG>(std::atomic_fetch_sub(&refCount_, 1) - 1);
        if (refs == 0) {
            delete this;
            return 0;
        }
        return refs;
    }

    // IDispatch -------------------------------------------------------------
    HRESULT STDMETHODCALLTYPE GetTypeInfoCount(UINT* pctinfo) override {
        if (pctinfo == nullptr) return E_INVALIDARG;
        *pctinfo = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetTypeInfo(UINT, LCID, ITypeInfo**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetIDsOfNames(REFIID, LPOLESTR*, UINT, LCID,
                                            DISPID*) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE Invoke(DISPID, REFIID, LCID, WORD, DISPPARAMS*,
                                     VARIANT*, EXCEPINFO*, UINT*) override {
        return E_NOTIMPL;
    }

    // IAccessible -----------------------------------------------------------
    // SELF calls delegate to the parent object with this child's id, so one
    // implementation (the flat list in settingsItems) serves both views.
    HRESULT STDMETHODCALLTYPE get_accParent(IDispatch** ppdispParent) override {
        if (ppdispParent == nullptr) return E_INVALIDARG;
        *ppdispParent = nullptr;
        if (parent_.Get() == nullptr) return S_FALSE;
        *ppdispParent = static_cast<IDispatch*>(parent_.Get());
        (*ppdispParent)->AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_accChildCount(long* pcountChildren) override {
        if (pcountChildren == nullptr) return E_INVALIDARG;
        *pcountChildren = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_accChild(VARIANT, IDispatch** ppdispChild) override {
        if (ppdispChild == nullptr) return E_INVALIDARG;
        *ppdispChild = nullptr;
        return S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE get_accName(VARIANT varChild, BSTR* pszName) override {
        return Delegate(varChild, &IAccessible::get_accName, pszName);
    }
    HRESULT STDMETHODCALLTYPE get_accValue(VARIANT varChild, BSTR* pszValue) override {
        return Delegate(varChild, &IAccessible::get_accValue, pszValue);
    }
    HRESULT STDMETHODCALLTYPE get_accDescription(VARIANT varChild,
                                                  BSTR* pszDescription) override {
        return Delegate(varChild, &IAccessible::get_accDescription, pszDescription);
    }
    HRESULT STDMETHODCALLTYPE get_accRole(VARIANT varChild, VARIANT* pvarRole) override {
        return Delegate(varChild, &IAccessible::get_accRole, pvarRole);
    }
    HRESULT STDMETHODCALLTYPE get_accState(VARIANT varChild, VARIANT* pvarState) override {
        return Delegate(varChild, &IAccessible::get_accState, pvarState);
    }
    HRESULT STDMETHODCALLTYPE get_accHelp(VARIANT varChild, BSTR* pszHelp) override {
        return Delegate(varChild, &IAccessible::get_accHelp, pszHelp);
    }
    HRESULT STDMETHODCALLTYPE get_accHelpTopic(BSTR* pszHelpFile, VARIANT varChild,
                                                long* pidTopic) override {
        if (varChild.vt != VT_I4 || varChild.lVal != CHILDID_SELF ||
            parent_.Get() == nullptr) {
            return E_INVALIDARG;
        }
        return parent_->get_accHelpTopic(pszHelpFile, ChildIdVariant(), pidTopic);
    }
    HRESULT STDMETHODCALLTYPE get_accKeyboardShortcut(VARIANT varChild,
                                                       BSTR* pszKeyboardShortcut) override {
        return Delegate(varChild, &IAccessible::get_accKeyboardShortcut,
                        pszKeyboardShortcut);
    }
    HRESULT STDMETHODCALLTYPE get_accFocus(VARIANT* pvarChild) override {
        if (pvarChild == nullptr) return E_INVALIDARG;
        VariantInit(pvarChild);
        if (parent_.Get() == nullptr) return S_FALSE;
        VARIANT focus;
        VariantInit(&focus);
        if (FAILED(parent_->get_accFocus(&focus)) || focus.vt != VT_I4 ||
            focus.lVal != childId_) {
            return S_FALSE;
        }
        pvarChild->vt = VT_I4;
        pvarChild->lVal = CHILDID_SELF;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_accSelection(VARIANT* pvarChildren) override {
        if (pvarChildren == nullptr) return E_INVALIDARG;
        VariantInit(pvarChildren);
        return S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE get_accDefaultAction(VARIANT varChild,
                                                    BSTR* pszDefaultAction) override {
        return Delegate(varChild, &IAccessible::get_accDefaultAction, pszDefaultAction);
    }
    HRESULT STDMETHODCALLTYPE accSelect(long flagsSelect, VARIANT) override {
        if (parent_.Get() == nullptr) return E_INVALIDARG;
        return parent_->accSelect(flagsSelect, ChildIdVariant());
    }
    HRESULT STDMETHODCALLTYPE accLocation(long* pxLeft, long* pyTop, long* pcxWidth,
                                           long* pcyHeight, VARIANT) override {
        if (parent_.Get() == nullptr) return E_INVALIDARG;
        return parent_->accLocation(pxLeft, pyTop, pcxWidth, pcyHeight,
                                    ChildIdVariant());
    }
    HRESULT STDMETHODCALLTYPE accNavigate(long, VARIANT, VARIANT* pvarEndUpAt) override {
        if (pvarEndUpAt == nullptr) return E_INVALIDARG;
        VariantInit(pvarEndUpAt);
        return S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE accHitTest(long xLeft, long yTop, VARIANT* pvarChild) override {
        if (pvarChild == nullptr) return E_INVALIDARG;
        VariantInit(pvarChild);
        pvarChild->vt = VT_I4;
        pvarChild->lVal = CHILDID_SELF;
        if (parent_.Get() == nullptr) return S_FALSE;
        VARIANT hit;
        VariantInit(&hit);
        if (FAILED(parent_->accHitTest(xLeft, yTop, &hit)) || hit.vt != VT_I4 ||
            hit.lVal != childId_) {
            pvarChild->lVal = CHILDID_SELF;
            return S_FALSE;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE accDoDefaultAction(VARIANT) override {
        if (parent_.Get() == nullptr) return E_INVALIDARG;
        return parent_->accDoDefaultAction(ChildIdVariant());
    }
    HRESULT STDMETHODCALLTYPE put_accName(VARIANT, BSTR) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE put_accValue(VARIANT, BSTR) override { return E_NOTIMPL; }

    // IAccessibleEx ----------------------------------------------------------
    HRESULT STDMETHODCALLTYPE GetObjectForChild(long,
                                                IAccessibleEx** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = nullptr;
        return S_FALSE; // a simple child has no children
    }
    HRESULT STDMETHODCALLTYPE GetIAccessiblePair(IAccessible** ppAcc,
                                                  long* pidChild) override {
        if (ppAcc == nullptr || pidChild == nullptr) return E_INVALIDARG;
        *ppAcc = parent_.Get();
        if (*ppAcc != nullptr) (*ppAcc)->AddRef();
        *pidChild = childId_;
        return *ppAcc != nullptr ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE GetRuntimeId(SAFEARRAY** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = nullptr;
        LONG values[2] = {UiaAppendRuntimeId, static_cast<LONG>(900000 + childId_)};
        SAFEARRAY* arr = SafeArrayCreateVector(VT_I4, 0, 2);
        if (arr == nullptr) return E_OUTOFMEMORY;
        LONG i0 = 0, i1 = 1;
        if (SafeArrayPutElement(arr, &i0, &values[0]) != S_OK ||
            SafeArrayPutElement(arr, &i1, &values[1]) != S_OK) {
            SafeArrayDestroy(arr);
            return E_FAIL;
        }
        *pRetVal = arr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ConvertReturnedElement(IRawElementProviderSimple*,
                                                      IAccessibleEx** ppRetValOut) override {
        if (ppRetValOut == nullptr) return E_INVALIDARG;
        *ppRetValOut = nullptr;
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE get_ProviderOptions(ProviderOptions* pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = ProviderOptions_ServerSideProvider;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID patternId,
                                                  IUnknown** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = nullptr;
        const SettingsItem item = currentItem();
        if (patternId == UIA_InvokePatternId && item.action != SettingsAction::None) {
            return QueryInterface(IID_IInvokeProvider, reinterpret_cast<void**>(pRetVal));
        }
        if (patternId == UIA_ValuePatternId && !item.value.empty()) {
            return QueryInterface(IID_IValueProvider, reinterpret_cast<void**>(pRetVal));
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID propertyId,
                                                VARIANT* pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        VariantInit(pRetVal);
        const SettingsItem item = currentItem();
        switch (propertyId) {
        case UIA_NamePropertyId:
            return setSettingsBstrV(pRetVal, item.name);
        case UIA_ControlTypePropertyId:
            pRetVal->vt = VT_I4;
            pRetVal->lVal = controlTypeFor(item.role);
            return S_OK;
        case UIA_ValueValuePropertyId:
            return setSettingsBstrV(pRetVal, item.value);
        case UIA_HelpTextPropertyId:
        case UIA_FullDescriptionPropertyId:
            if (item.help.empty()) return S_OK;
            return setSettingsBstrV(pRetVal, item.help);
        case UIA_IsKeyboardFocusablePropertyId:
            pRetVal->vt = VT_BOOL;
            pRetVal->boolVal = item.focusable ? VARIANT_TRUE : VARIANT_FALSE;
            return S_OK;
        case UIA_HasKeyboardFocusPropertyId:
            pRetVal->vt = VT_BOOL;
            pRetVal->boolVal = (item.state & STATE_SYSTEM_FOCUSED) != 0 ? VARIANT_TRUE
                                                                     : VARIANT_FALSE;
            return S_OK;
        case UIA_IsEnabledPropertyId:
            pRetVal->vt = VT_BOOL;
            pRetVal->boolVal = VARIANT_TRUE;
            return S_OK;
        case UIA_IsControlElementPropertyId:
        case UIA_IsContentElementPropertyId:
            pRetVal->vt = VT_BOOL;
            pRetVal->boolVal = VARIANT_TRUE;
            return S_OK;
        case UIA_IsInvokePatternAvailablePropertyId:
            pRetVal->vt = VT_BOOL;
            pRetVal->boolVal = item.action != SettingsAction::None ? VARIANT_TRUE
                                                                  : VARIANT_FALSE;
            return S_OK;
        case UIA_IsValuePatternAvailablePropertyId:
            pRetVal->vt = VT_BOOL;
            pRetVal->boolVal = !item.value.empty() ? VARIANT_TRUE : VARIANT_FALSE;
            return S_OK;
        default:
            return S_OK;
        }
    }
    HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(
        IRawElementProviderSimple** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = nullptr;
        return S_OK;
    }

    // IRawElementProviderFragment (AI2) --------------------------------------
    HRESULT STDMETHODCALLTYPE Navigate(NavigateDirection direction,
                                      IRawElementProviderFragment** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = nullptr;
        IRawElementProviderFragment* result = nullptr;
        switch (direction) {
        case NavigateDirection_Parent:
            result = settingsRootFragment();
            break;
        case NavigateDirection_NextSibling:
            result = settingsChildFragment(childId_ + 1);
            break;
        case NavigateDirection_PreviousSibling:
            if (childId_ > 1) result = settingsChildFragment(childId_ - 1);
            break;
        default:
            break; // a simple child has no children
        }
        if (result != nullptr) *pRetVal = result;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_BoundingRectangle(UiaRect* pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        pRetVal->left = 0;
        pRetVal->top = 0;
        pRetVal->width = 0;
        pRetVal->height = 0;
        if (!g_state.has_value() || g_state->hwnd == nullptr) return S_OK;
        const std::vector<SettingsItem> items = settingsItems(*g_state);
        if (childId_ < 1 || static_cast<std::size_t>(childId_) > items.size()) return S_OK;
        const SettingsItem& item = items[static_cast<std::size_t>(childId_ - 1)];
        if (!item.hasRect) return S_OK;
        const float scale = static_cast<float>(g_state->dpi) / 96.0f;
        POINT origin{0, 0};
        ClientToScreen(g_state->hwnd, &origin);
        pRetVal->left = origin.x + static_cast<double>(std::lround(item.rect.left * scale));
        pRetVal->top = origin.y + static_cast<double>(std::lround(item.rect.top * scale));
        pRetVal->width = static_cast<double>(
            std::lround((item.rect.right - item.rect.left) * scale));
        pRetVal->height = static_cast<double>(
            std::lround((item.rect.bottom - item.rect.top) * scale));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetEmbeddedFragmentRoots(SAFEARRAY** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetFocus() override {
        if (!g_state.has_value()) return S_OK;
        if (g_state->hwnd != nullptr) ::SetFocus(g_state->hwnd);
        // Same focus move as the MSAA accSelect path, so AT activation and
        // a mouse click land on the same field.
        const SettingsItem item = currentItem();
        if (item.action == SettingsAction::SelectTab) {
            g_state->tab = item.tab;
            setFocus(*g_state, kFocusTabs);
        } else if (item.field >= 0) {
            setFocus(*g_state, item.field);
        }
        InvalidateRect(g_state->hwnd, nullptr, FALSE);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_FragmentRoot(
        IRawElementProviderFragmentRoot** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = nullptr;
        if (!g_settingsRoot) return S_OK;
        g_settingsRoot.CopyTo(pRetVal);
        return S_OK;
    }

    // IInvokeProvider --------------------------------------------------------
    HRESULT STDMETHODCALLTYPE Invoke() override {
        const SettingsItem item = currentItem();
        if (item.action == SettingsAction::None || !g_state.has_value()) {
            return UIA_E_NOTSUPPORTED;
        }
        performSettingsAction(*g_state, item);
        return S_OK;
    }

    // IValueProvider ---------------------------------------------------------
    HRESULT STDMETHODCALLTYPE SetValue(LPCWSTR) override { return UIA_E_NOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE get_Value(BSTR* pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = nullptr;
        const SettingsItem item = currentItem();
        if (item.value.empty()) return S_FALSE;
        return setSettingsBstr(pRetVal, item.value);
    }
    HRESULT STDMETHODCALLTYPE get_IsReadOnly(BOOL* pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = TRUE;
        return S_OK;
    }

private:
    VARIANT ChildIdVariant() const {
        VARIANT v;
        VariantInit(&v);
        v.vt = VT_I4;
        v.lVal = childId_;
        return v;
    }

    template <typename Method, typename... Args>
    HRESULT Delegate(VARIANT varChild, Method method, Args... args) {
        if (varChild.vt != VT_I4 || varChild.lVal != CHILDID_SELF ||
            parent_.Get() == nullptr) {
            return E_INVALIDARG;
        }
        return (parent_.Get()->*method)(ChildIdVariant(), args...);
    }

    SettingsItem currentItem() const {
        if (!g_state.has_value() || childId_ <= 0) return SettingsItem{};
        const std::vector<SettingsItem> items = settingsItems(*g_state);
        const std::size_t index = static_cast<std::size_t>(childId_ - 1);
        if (index >= items.size()) return SettingsItem{};
        return items[index];
    }

    static CONTROLTYPEID controlTypeFor(long role) noexcept {
        switch (role) {
        case ROLE_SYSTEM_PAGETAB: return UIA_TabItemControlTypeId;
        case ROLE_SYSTEM_PUSHBUTTON: return UIA_ButtonControlTypeId;
        case ROLE_SYSTEM_STATICTEXT: return UIA_TextControlTypeId;
        case ROLE_SYSTEM_TEXT: return UIA_EditControlTypeId;
        case ROLE_SYSTEM_CHECKBUTTON: return UIA_CheckBoxControlTypeId;
        case ROLE_SYSTEM_COMBOBOX: return UIA_ComboBoxControlTypeId;
        default: return UIA_CustomControlTypeId;
        }
    }

    long childId_ = 0;
    // Oracle gate: STRONG reference. A client can keep a child proxy alive
    // across Settings close; with a raw pointer the parent (released with the
    // globals on close) could be freed under it. The ComPtr keeps the parent
    // alive exactly as long as a child exists, while the globals themselves
    // are still released when nothing can use them.
    Microsoft::WRL::ComPtr<IAccessible> parent_;
    std::atomic<ULONG> refCount_{1};
};

// AJ12: apartment-bound like SettingsChildProvider (see above) - COM
// marshals legacy MSAA calls to the UI thread as well.
class SettingsAccessible final : public IAccessible,
                                 public IAccessibleEx,
                                 public IServiceProvider {
public:
    SettingsAccessible() = default;

    // IUnknown -------------------------------------------------------------
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (ppvObject == nullptr) return E_POINTER;
        *ppvObject = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDispatch) ||
            IsEqualIID(riid, IID_IAccessible)) {
            *ppvObject = static_cast<IAccessible*>(this);
        } else if (IsEqualIID(riid, IID_IAccessibleEx)) {
            *ppvObject = static_cast<IAccessibleEx*>(this);
        } else if (IsEqualIID(riid, IID_IServiceProvider)) {
            *ppvObject = static_cast<IServiceProvider*>(this);
        } else {
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return static_cast<ULONG>(std::atomic_fetch_add(&refCount_, 1) + 1);
    }

    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG refs = static_cast<ULONG>(std::atomic_fetch_sub(&refCount_, 1) - 1);
        if (refs == 0) {
            delete this;
            return 0;
        }
        return refs;
    }

    // IDispatch -------------------------------------------------------------
    HRESULT STDMETHODCALLTYPE GetTypeInfoCount(UINT* pctinfo) override {
        if (pctinfo == nullptr) return E_INVALIDARG;
        *pctinfo = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetTypeInfo(UINT, LCID, ITypeInfo**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetIDsOfNames(REFIID, LPOLESTR*, UINT, LCID,
                                            DISPID*) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE Invoke(DISPID, REFIID, LCID, WORD, DISPPARAMS*,
                                     VARIANT*, EXCEPINFO*, UINT*) override {
        return E_NOTIMPL;
    }

    // IAccessible -----------------------------------------------------------
    HRESULT STDMETHODCALLTYPE get_accParent(IDispatch** ppdispParent) override {
        if (ppdispParent == nullptr) return E_INVALIDARG;
        *ppdispParent = nullptr;
        return S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE get_accChildCount(long* pcountChildren) override {
        if (pcountChildren == nullptr) return E_INVALIDARG;
        if (!g_state.has_value()) {
            *pcountChildren = 0;
            return S_OK;
        }
        *pcountChildren = static_cast<long>(settingsItems(*g_state).size());
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_accChild(VARIANT varChild, IDispatch** ppdispChild) override {
        if (ppdispChild == nullptr) return E_INVALIDARG;
        *ppdispChild = nullptr;
        // AH1: hand out real child objects (the proxy only walks those into
        // UIA); each self-delegates to this object with its own child id.
        if (!g_state.has_value() || varChild.vt != VT_I4 || varChild.lVal <= 0) {
            return S_FALSE;
        }
        const std::vector<SettingsItem> items = settingsItems(*g_state);
        if (static_cast<std::size_t>(varChild.lVal) > items.size()) return S_FALSE;
        auto* child = new (std::nothrow)
            SettingsChildProvider(varChild.lVal, static_cast<IAccessible*>(this));
        if (child == nullptr) return E_OUTOFMEMORY;
        *ppdispChild = static_cast<IDispatch*>(static_cast<IAccessible*>(child));
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_accName(VARIANT varChild, BSTR* pszName) override {
        if (pszName == nullptr) return E_INVALIDARG;
        *pszName = nullptr;
        if (isSelf(varChild)) return setSettingsBstr(pszName, settingsWindowName().c_str());
        SettingsItem* item = itemFor(varChild);
        if (item == nullptr) return E_INVALIDARG;
        return setSettingsBstr(pszName, item->name);
    }

    HRESULT STDMETHODCALLTYPE get_accValue(VARIANT varChild, BSTR* pszValue) override {
        if (pszValue == nullptr) return E_INVALIDARG;
        *pszValue = nullptr;
        SettingsItem* item = itemFor(varChild);
        if (item == nullptr) return E_INVALIDARG;
        if (item->value.empty()) return S_FALSE;
        return setSettingsBstr(pszValue, item->value);
    }

    HRESULT STDMETHODCALLTYPE get_accDescription(VARIANT varChild,
                                                  BSTR* pszDescription) override {
        if (pszDescription == nullptr) return E_INVALIDARG;
        *pszDescription = nullptr;
        SettingsItem* item = itemFor(varChild);
        if (item == nullptr) return E_INVALIDARG;
        if (item->help.empty()) return S_FALSE;
        return setSettingsBstr(pszDescription, item->help);
    }

    HRESULT STDMETHODCALLTYPE get_accRole(VARIANT varChild, VARIANT* pvarRole) override {
        if (pvarRole == nullptr) return E_INVALIDARG;
        VariantInit(pvarRole);
        pvarRole->vt = VT_I4;
        if (isSelf(varChild)) {
            pvarRole->lVal = ROLE_SYSTEM_PANE;
            return S_OK;
        }
        SettingsItem* item = itemFor(varChild);
        if (item == nullptr) return E_INVALIDARG;
        pvarRole->lVal = item->role;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_accState(VARIANT varChild, VARIANT* pvarState) override {
        if (pvarState == nullptr) return E_INVALIDARG;
        VariantInit(pvarState);
        pvarState->vt = VT_I4;
        if (isSelf(varChild)) {
            pvarState->lVal = STATE_SYSTEM_FOCUSABLE;
            return S_OK;
        }
        SettingsItem* item = itemFor(varChild);
        if (item == nullptr) return E_INVALIDARG;
        long state = item->state;
        if (item->focusable) state |= STATE_SYSTEM_FOCUSABLE;
        pvarState->lVal = state;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_accHelp(VARIANT varChild, BSTR* pszHelp) override {
        if (pszHelp == nullptr) return E_INVALIDARG;
        *pszHelp = nullptr;
        SettingsItem* item = itemFor(varChild);
        if (item == nullptr) return E_INVALIDARG;
        if (item->help.empty()) return S_FALSE;
        return setSettingsBstr(pszHelp, item->help);
    }

    HRESULT STDMETHODCALLTYPE get_accHelpTopic(BSTR* pszHelpFile, VARIANT varChild,
                                                long* pidTopic) override {
        if (pszHelpFile == nullptr || pidTopic == nullptr) return E_INVALIDARG;
        *pszHelpFile = nullptr;
        *pidTopic = 0;
        return itemFor(varChild) != nullptr ? S_FALSE : E_INVALIDARG;
    }

    HRESULT STDMETHODCALLTYPE get_accKeyboardShortcut(VARIANT varChild,
                                                       BSTR* pszKeyboardShortcut) override {
        if (pszKeyboardShortcut == nullptr) return E_INVALIDARG;
        *pszKeyboardShortcut = nullptr;
        SettingsItem* item = itemFor(varChild);
        if (item == nullptr || item->shortcut.empty()) return S_FALSE;
        return setSettingsBstr(pszKeyboardShortcut, item->shortcut);
    }

    HRESULT STDMETHODCALLTYPE get_accFocus(VARIANT* pvarChild) override {
        if (pvarChild == nullptr) return E_INVALIDARG;
        VariantInit(pvarChild);
        pvarChild->vt = VT_I4;
        if (!g_state.has_value()) {
            pvarChild->lVal = CHILDID_SELF;
            return S_OK;
        }
        const long id = focusedSettingsChildId(*g_state);
        pvarChild->lVal = id > 0 ? id : CHILDID_SELF;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_accSelection(VARIANT* pvarChildren) override {
        if (pvarChildren == nullptr) return E_INVALIDARG;
        VariantInit(pvarChildren);
        if (!g_state.has_value()) return S_FALSE;
        const std::vector<SettingsItem> items = settingsItems(*g_state);
        for (std::size_t i = 0; i < items.size(); ++i) {
            if (items[i].role == ROLE_SYSTEM_PAGETAB &&
                (items[i].state & STATE_SYSTEM_SELECTED) != 0) {
                pvarChildren->vt = VT_I4;
                pvarChildren->lVal = static_cast<long>(i + 1);
                return S_OK;
            }
        }
        return S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE get_accDefaultAction(VARIANT varChild,
                                                    BSTR* pszDefaultAction) override {
        if (pszDefaultAction == nullptr) return E_INVALIDARG;
        *pszDefaultAction = nullptr;
        SettingsItem* item = itemFor(varChild);
        if (item == nullptr || item->defaultAction.empty()) return S_FALSE;
        return setSettingsBstr(pszDefaultAction, item->defaultAction);
    }

    HRESULT STDMETHODCALLTYPE accSelect(long flagsSelect, VARIANT varChild) override {
        if (isSelf(varChild)) {
            if (g_state.has_value() && g_state->hwnd != nullptr) ::SetFocus(g_state->hwnd);
            return S_OK;
        }
        SettingsItem* item = itemFor(varChild);
        if (item == nullptr) return E_INVALIDARG;
        if ((flagsSelect & (SELFLAG_TAKEFOCUS | SELFLAG_TAKESELECTION)) == 0) return S_FALSE;
        if (item->action == SettingsAction::SelectTab) {
            g_state->tab = item->tab;
            setFocus(*g_state, kFocusTabs);
        } else if (item->field >= 0) {
            setFocus(*g_state, item->field);
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE accLocation(long* pxLeft, long* pyTop, long* pcxWidth,
                                           long* pcyHeight, VARIANT varChild) override {
        if (pxLeft == nullptr || pyTop == nullptr || pcxWidth == nullptr ||
            pcyHeight == nullptr) {
            return E_INVALIDARG;
        }
        *pxLeft = 0;
        *pyTop = 0;
        *pcxWidth = 0;
        *pcyHeight = 0;
        if (isSelf(varChild)) {
            if (!g_state.has_value() || g_state->hwnd == nullptr) return S_FALSE;
            RECT rect{};
            if (!GetClientRect(g_state->hwnd, &rect)) return S_FALSE;
            POINT origin{0, 0};
            ClientToScreen(g_state->hwnd, &origin);
            *pxLeft = origin.x;
            *pyTop = origin.y;
            *pcxWidth = rect.right - rect.left;
            *pcyHeight = rect.bottom - rect.top;
            return S_OK;
        }
        SettingsItem* item = itemFor(varChild);
        if (item == nullptr) return E_INVALIDARG;
        if (!item->hasRect || !g_state.has_value() || g_state->hwnd == nullptr) {
            return S_FALSE;
        }
        const float scale = static_cast<float>(g_state->dpi) / 96.0f;
        POINT origin{0, 0};
        ClientToScreen(g_state->hwnd, &origin);
        *pxLeft = origin.x + static_cast<long>(std::lround(item->rect.left * scale));
        *pyTop = origin.y + static_cast<long>(std::lround(item->rect.top * scale));
        *pcxWidth = static_cast<long>(
            std::lround((item->rect.right - item->rect.left) * scale));
        *pcyHeight = static_cast<long>(
            std::lround((item->rect.bottom - item->rect.top) * scale));
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE accNavigate(long navDir, VARIANT varStart,
                                           VARIANT* pvarEndUpAt) override {
        if (pvarEndUpAt == nullptr) return E_INVALIDARG;
        VariantInit(pvarEndUpAt);
        if (!g_state.has_value()) return S_FALSE;
        const long count = static_cast<long>(settingsItems(*g_state).size());
        long from = 0;
        if (isSelf(varStart)) from = 0;
        else if (varStart.vt == VT_I4 && varStart.lVal > 0) from = varStart.lVal;
        else return E_INVALIDARG;
        long next = -1;
        switch (navDir) {
        case NAVDIR_FIRSTCHILD:
            next = count > 0 ? 1 : -1;
            break;
        case NAVDIR_LASTCHILD:
            next = count;
            break;
        case NAVDIR_NEXT:
            next = from < count ? from + 1 : -1;
            break;
        case NAVDIR_PREVIOUS:
            next = from > 1 ? from - 1 : -1;
            break;
        default:
            return S_FALSE;
        }
        if (next < 1 || next > count) return S_FALSE;
        pvarEndUpAt->vt = VT_I4;
        pvarEndUpAt->lVal = next;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE accHitTest(long xLeft, long yTop, VARIANT* pvarChild) override {
        if (pvarChild == nullptr) return E_INVALIDARG;
        VariantInit(pvarChild);
        pvarChild->vt = VT_I4;
        pvarChild->lVal = CHILDID_SELF;
        if (!g_state.has_value() || g_state->hwnd == nullptr) return S_OK;
        POINT point{xLeft, yTop};
        if (!ScreenToClient(g_state->hwnd, &point)) return S_OK;
        const float scale = static_cast<float>(g_state->dpi) / 96.0f;
        if (scale <= 0.0f) return S_OK;
        const float xDip = static_cast<float>(point.x) / scale;
        const float yDip = static_cast<float>(point.y) / scale;
        const std::vector<SettingsItem> items = settingsItems(*g_state);
        for (std::size_t i = 0; i < items.size(); ++i) {
            const SettingsItem& item = items[i];
            if (!item.hasRect) continue;
            if (xDip >= item.rect.left && xDip <= item.rect.right &&
                yDip >= item.rect.top && yDip <= item.rect.bottom) {
                pvarChild->lVal = static_cast<long>(i + 1);
                return S_OK;
            }
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE accDoDefaultAction(VARIANT varChild) override {
        SettingsItem* item = itemFor(varChild);
        if (item == nullptr) return E_INVALIDARG;
        if (item->action == SettingsAction::None) return S_FALSE;
        const SettingsItem copy = *item;
        performSettingsAction(*g_state, copy);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE put_accName(VARIANT, BSTR) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE put_accValue(VARIANT, BSTR) override { return E_NOTIMPL; }

    // IServiceProvider ------------------------------------------------------
    HRESULT STDMETHODCALLTYPE QueryService(REFGUID guidService, REFIID riid,
                                            void** ppvObject) override {
        if (ppvObject == nullptr) return E_INVALIDARG;
        *ppvObject = nullptr;
        if (IsEqualIID(guidService, IID_IAccessibleEx) ||
            IsEqualIID(guidService, IID_IUnknown)) {
            return QueryInterface(riid, ppvObject);
        }
        return E_NOINTERFACE;
    }

    // IAccessibleEx ---------------------------------------------------------
    // The simple children (tabs, field controls, buttons, status lines) are
    // handed out here; the parent object itself is the root.
    HRESULT STDMETHODCALLTYPE GetObjectForChild(long idChild,
                                                IAccessibleEx** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = nullptr;
        if (idChild < 1 || !g_state.has_value()) return S_FALSE;
        const std::vector<SettingsItem> items = settingsItems(*g_state);
        if (static_cast<std::size_t>(idChild) > items.size()) return S_FALSE;
        *pRetVal = new (std::nothrow)
            SettingsChildProvider(idChild, static_cast<IAccessible*>(this));
        return *pRetVal != nullptr ? S_OK : E_OUTOFMEMORY;
    }

    HRESULT STDMETHODCALLTYPE GetIAccessiblePair(IAccessible** ppAcc,
                                                  long* pidChild) override {
        if (ppAcc == nullptr || pidChild == nullptr) return E_INVALIDARG;
        *ppAcc = static_cast<IAccessible*>(this);
        (*ppAcc)->AddRef();
        *pidChild = CHILDID_SELF;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetRuntimeId(SAFEARRAY** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = nullptr;
        LONG values[2] = {UiaAppendRuntimeId, 900000};
        SAFEARRAY* arr = SafeArrayCreateVector(VT_I4, 0, 2);
        if (arr == nullptr) return E_OUTOFMEMORY;
        LONG i0 = 0, i1 = 1;
        if (SafeArrayPutElement(arr, &i0, &values[0]) != S_OK ||
            SafeArrayPutElement(arr, &i1, &values[1]) != S_OK) {
            SafeArrayDestroy(arr);
            return E_FAIL;
        }
        *pRetVal = arr;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE ConvertReturnedElement(IRawElementProviderSimple* pIn,
                                                      IAccessibleEx** ppRetValOut) override {
        if (ppRetValOut == nullptr) return E_INVALIDARG;
        *ppRetValOut = nullptr;
        if (pIn == nullptr) return S_OK;
        return pIn->QueryInterface(IID_IAccessibleEx,
                                   reinterpret_cast<void**>(ppRetValOut));
    }

private:
    static bool isSelf(const VARIANT& varChild) noexcept {
        return varChild.vt == VT_I4 && varChild.lVal == CHILDID_SELF;
    }

    // Simple children live only for the duration of one call: the item is
    // rebuilt from live state, then handed out.
    SettingsItem* itemFor(const VARIANT& varChild) {
        if (varChild.vt != VT_I4 || varChild.lVal <= 0 || !g_state.has_value()) {
            return nullptr;
        }
        items_ = settingsItems(*g_state);
        const std::size_t index = static_cast<std::size_t>(varChild.lVal - 1);
        if (index >= items_.size()) return nullptr;
        return &items_[index];
    }

    std::atomic<ULONG> refCount_{1};
    std::vector<SettingsItem> items_;
};

Microsoft::WRL::ComPtr<IAccessible> g_settingsAccessible;

// AI2: the native UIA fragment root for the Settings HWND. Kept alongside the
// MSAA object (legacy clients) and re-created when the Settings HWND is.
// AJ12: apartment-bound like SettingsChildProvider (see above).
class SettingsRootProvider final : public IRawElementProviderSimple,
                                   public IRawElementProviderFragment,
                                   public IRawElementProviderFragmentRoot {
public:
    explicit SettingsRootProvider(HWND hwnd) : hwnd_(hwnd) {}

    // IUnknown --------------------------------------------------------------
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (ppvObject == nullptr) return E_POINTER;
        *ppvObject = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) ||
            IsEqualIID(riid, IID_IRawElementProviderSimple)) {
            *ppvObject = static_cast<IRawElementProviderSimple*>(this);
        } else if (IsEqualIID(riid, IID_IRawElementProviderFragment)) {
            *ppvObject = static_cast<IRawElementProviderFragment*>(this);
        } else if (IsEqualIID(riid, IID_IRawElementProviderFragmentRoot)) {
            *ppvObject = static_cast<IRawElementProviderFragmentRoot*>(this);
        } else {
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override {
        return static_cast<ULONG>(std::atomic_fetch_add(&refCount_, 1) + 1);
    }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG refs = static_cast<ULONG>(std::atomic_fetch_sub(&refCount_, 1) - 1);
        if (refs == 0) {
            delete this;
            return 0;
        }
        return refs;
    }

    // IRawElementProviderSimple ----------------------------------------------
    HRESULT STDMETHODCALLTYPE get_ProviderOptions(ProviderOptions* pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = ProviderOptions_ServerSideProvider;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID,
                                                IUnknown** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID propertyId,
                                              VARIANT* pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        VariantInit(pRetVal);
        switch (propertyId) {
        case UIA_NamePropertyId:
            return setSettingsBstrV(pRetVal, settingsWindowName().c_str());
        case UIA_ControlTypePropertyId:
            pRetVal->vt = VT_I4;
            pRetVal->lVal = UIA_PaneControlTypeId;
            return S_OK;
        case UIA_IsControlElementPropertyId:
        case UIA_IsContentElementPropertyId:
            pRetVal->vt = VT_BOOL;
            pRetVal->boolVal = VARIANT_TRUE;
            return S_OK;
        case UIA_IsKeyboardFocusablePropertyId:
            pRetVal->vt = VT_BOOL;
            pRetVal->boolVal = VARIANT_FALSE;
            return S_OK;
        case UIA_ClassNamePropertyId:
            return setSettingsBstrV(pRetVal, class_name());
        case UIA_FrameworkIdPropertyId:
            return setSettingsBstrV(pRetVal, L"tapir");
        case UIA_NativeWindowHandlePropertyId:
            pRetVal->vt = VT_I4;
            pRetVal->lVal = static_cast<long>(reinterpret_cast<LONG_PTR>(hwnd_));
            return S_OK;
        default:
            return S_OK;
        }
    }
    HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(
        IRawElementProviderSimple** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        if (hwnd_ == nullptr || IsWindow(hwnd_) == FALSE) {
            *pRetVal = nullptr;
            return S_OK;
        }
        return UiaHostProviderFromHwnd(hwnd_, pRetVal);
    }

    // IRawElementProviderFragment --------------------------------------------
    HRESULT STDMETHODCALLTYPE Navigate(NavigateDirection direction,
                                      IRawElementProviderFragment** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = nullptr;
        if (direction == NavigateDirection_FirstChild) {
            *pRetVal = settingsChildFragment(1);
        } else if (direction == NavigateDirection_LastChild) {
            *pRetVal = settingsChildFragment(settingsChildCount());
        }
        // The root has no parent and no siblings.
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_BoundingRectangle(UiaRect* pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        pRetVal->left = 0;
        pRetVal->top = 0;
        pRetVal->width = 0;
        pRetVal->height = 0;
        if (hwnd_ == nullptr || IsWindow(hwnd_) == FALSE) return S_OK;
        RECT rect{};
        if (!GetClientRect(hwnd_, &rect)) return S_OK;
        POINT origin{0, 0};
        ClientToScreen(hwnd_, &origin);
        pRetVal->left = origin.x;
        pRetVal->top = origin.y;
        pRetVal->width = rect.right - rect.left;
        pRetVal->height = rect.bottom - rect.top;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetEmbeddedFragmentRoots(SAFEARRAY** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetFocus() override {
        if (hwnd_ != nullptr) ::SetFocus(hwnd_);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_FragmentRoot(
        IRawElementProviderFragmentRoot** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = static_cast<IRawElementProviderFragmentRoot*>(this);
        AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetRuntimeId(SAFEARRAY** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = nullptr;
        LONG values[2] = {UiaAppendRuntimeId,
                          static_cast<LONG>(reinterpret_cast<LONG_PTR>(hwnd_))};
        SAFEARRAY* arr = SafeArrayCreateVector(VT_I4, 0, 2);
        if (arr == nullptr) return E_OUTOFMEMORY;
        LONG i0 = 0, i1 = 1;
        if (SafeArrayPutElement(arr, &i0, &values[0]) != S_OK ||
            SafeArrayPutElement(arr, &i1, &values[1]) != S_OK) {
            SafeArrayDestroy(arr);
            return E_FAIL;
        }
        *pRetVal = arr;
        return S_OK;
    }

    // IRawElementProviderFragmentRoot ----------------------------------------
    HRESULT STDMETHODCALLTYPE ElementProviderFromPoint(
        double xPoint, double yPoint, IRawElementProviderFragment** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = nullptr;
        if (g_state.has_value() && g_state->hwnd != nullptr) {
            POINT point{static_cast<LONG>(std::lround(xPoint)),
                        static_cast<LONG>(std::lround(yPoint))};
            if (ScreenToClient(g_state->hwnd, &point)) {
                const float scale = static_cast<float>(g_state->dpi) / 96.0f;
                const float xDip = static_cast<float>(point.x) / scale;
                const float yDip = static_cast<float>(point.y) / scale;
                const std::vector<SettingsItem> items = settingsItems(*g_state);
                for (std::size_t i = 0; i < items.size(); ++i) {
                    const SettingsItem& item = items[i];
                    if (!item.hasRect) continue;
                    if (xDip >= item.rect.left && xDip <= item.rect.right &&
                        yDip >= item.rect.top && yDip <= item.rect.bottom) {
                        *pRetVal = settingsChildFragment(static_cast<long>(i + 1));
                        return S_OK;
                    }
                }
            }
        }
        // No child under the point: the root is the element.
        QueryInterface(IID_IRawElementProviderFragment,
                       reinterpret_cast<void**>(pRetVal));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetFocus(IRawElementProviderFragment** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = nullptr;
        if (g_state.has_value()) {
            const long id = focusedSettingsChildId(*g_state);
            if (id > 0) {
                *pRetVal = settingsChildFragment(id);
            }
        }
        if (*pRetVal == nullptr) {
            QueryInterface(IID_IRawElementProviderFragment,
                           reinterpret_cast<void**>(pRetVal));
        }
        return S_OK;
    }

private:
    HWND hwnd_;
    std::atomic<ULONG> refCount_{1};
};

Microsoft::WRL::ComPtr<IRawElementProviderFragmentRoot> g_settingsRoot;
HWND g_settingsRootHwnd = nullptr;
long settingsChildCount() noexcept {
    if (!g_state.has_value()) return 0;
    return static_cast<long>(settingsItems(*g_state).size());
}

IRawElementProviderFragment* settingsRootFragment() noexcept {
    if (!g_settingsRoot) return nullptr;
    IRawElementProviderFragment* fragment = nullptr;
    g_settingsRoot->QueryInterface(IID_IRawElementProviderFragment,
                                   reinterpret_cast<void**>(&fragment));
    return fragment; // already referenced by QueryInterface
}

IRawElementProviderFragment* settingsChildFragment(long childId) noexcept {
    if (!g_state.has_value() || childId < 1 || childId > settingsChildCount()) {
        return nullptr;
    }
    auto* child = new (std::nothrow)
        SettingsChildProvider(childId, g_settingsAccessible.Get());
    if (child == nullptr) return nullptr;
    return static_cast<IRawElementProviderFragment*>(child);
}

// UIA's WM_GETOBJECT with UiaRootObjectId asks for the raw provider directly.
LRESULT settingsRawObject(HWND hwnd, WPARAM wParam, LPARAM lParam) {
    if (!g_settingsRoot || g_settingsRootHwnd != hwnd) {
        g_settingsRoot.Reset();
        g_settingsRoot.Attach(new (std::nothrow) SettingsRootProvider(hwnd));
        g_settingsRootHwnd = hwnd;
    }
    if (!g_settingsRoot) return 0;
    IRawElementProviderSimple* raw = nullptr;
    if (FAILED(g_settingsRoot->QueryInterface(
            IID_IRawElementProviderSimple, reinterpret_cast<void**>(&raw))) ||
        raw == nullptr) {
        return 0;
    }
    Microsoft::WRL::ComPtr<IRawElementProviderSimple> simple;
    simple.Attach(raw);
    return UiaReturnRawElementProvider(hwnd, wParam, lParam, simple.Get());
}


// AJ12: release our references (clients may still hold their own) and clear
// the cached HWND so the next open builds fresh providers.
void releaseSettingsAccessibility() {
    g_settingsRoot.Reset();
    g_settingsRootHwnd = nullptr;
    g_settingsAccessible.Reset();
}

LRESULT settingsAccessibleObject(WPARAM wParam) {
    if (!g_settingsAccessible) {
        g_settingsAccessible.Attach(new (std::nothrow) SettingsAccessible());
    }
    if (!g_settingsAccessible) return 0;
    return LresultFromObject(IID_IAccessible, wParam,
                             static_cast<IAccessible*>(g_settingsAccessible.Get()));
}

} // namespace

bool open(HWND parent, const Settings& current, const Counts& counts, DoneCallback done) {
    if (g_state.has_value()) return false;
    if (!registerWindow()) return false;

    g_state.emplace();
    State& state = *g_state;
    state.done = done;
    state.draft = current;
    initializeValues(state);
    for (int i = 0; i < kFieldCount; ++i) state.initialValues[i] = state.values[i];

    // Snapshot the read-only status once, when the dialog opens. Sizes come from
    // the same config-path resolver the rest of the app uses; no file is created.
    state.statusCounts = util::stats::FormatCounts(counts.indexedApps, counts.clipboardEntries);
    state.statusFiles = util::stats::FormatFiles(
        L"config.toml", fileSizeText(util::config::configPath()), L"history.dat",
        fileSizeText(util::config::historyPath()));

    const auto manifest = tapir::util::updatemanifest::load();
    const std::wstring_view available =
        manifest ? std::wstring_view(manifest->version) : std::wstring_view{};
    const tapir::update::Status status = tapir::update::evaluate(tapir::kAppVersion, available);
    state.versionText = L"Version " + std::wstring(tapir::kAppVersion);
    state.updateStatusText = tapir::update::statusText(status, available);
    state.url = manifest ? std::wstring(manifest->url) : std::wstring(kReleasesUrl);

    state.dpi = dpiForCursorMonitor();
    // AJ4: the same Windows text-size factor the popup honours.
    state.textScale = render::textScaleFactor();

    const float scale = static_cast<float>(state.dpi) / 96.0f;
    int width = static_cast<int>(640.0f * scale * state.textScale);
    // AN14: 628 (was 600) so the Appearance tab's Muted row - the last
    // fully-visible stacked row at the default size - fits whole above
    // the help band instead of straddling the viewport bottom; the next
    // row now clips cleanly at the boundary (rowUnitFullyVisible).
    int height = static_cast<int>(628.0f * scale * state.textScale);
    POINT point{};
    GetCursorPos(&point);
    const HMONITOR monitor = MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    int x = CW_USEDEFAULT;
    int y = CW_USEDEFAULT;
    if (GetMonitorInfoW(monitor, &info)) {
        // AH11: at 150% on a small screen 640x600 DIP is taller than the
        // work area, opening with the title bar and footer off-screen.
        // Clamp to the work area before centering (the window stays
        // resizable and the layout adapts to the client size).
        const int workWidth = info.rcWork.right - info.rcWork.left;
        const int workHeight = info.rcWork.bottom - info.rcWork.top;
        width = std::min(width, workWidth);
        height = std::min(height, workHeight);
        x = info.rcWork.left + (workWidth - width) / 2;
        y = info.rcWork.top + (workHeight - height) / 2;
    }

    const std::wstring title = std::wstring(kAppName) + L" Settings";
    state.hwnd = CreateWindowExW(0, class_name(), title.c_str(), WS_OVERLAPPEDWINDOW,
                                 x, y, width, height, parent, nullptr,
                                 GetModuleHandleW(nullptr), &state);
    if (state.hwnd == nullptr) {
        g_state.reset();
        return false;
    }
    ShowWindow(state.hwnd, SW_SHOW);
    UpdateWindow(state.hwnd);
    return true;
}

void close() {
    if (!g_state.has_value()) return;
    destroyWindow();
}

} // namespace tapir::settings
