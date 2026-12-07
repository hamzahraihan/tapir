#include "window.h"

#include "clipboard.h"
#include "config_writer.h"
#include "constants.h"
#include "diagnostics.h"
#include "gfx.h"
#include "settings_ui.h"
#include "tray.h"
#include "util/config_path.h"
#include "util/history_store.h"
#include "util/text.h"
#include "hotkey.h"
#include "icons.h"
#include "index.h"
#include "index_watch_logic.h"
#include "paste_flow.h"
#include "popup_logic.h"
#include "render.h"
#include "status_format.h"
#include "util/details_layout.h"
#include "util/latency_probe.h"
#include "util/monitor_policy.h"
#include "util/placement.h"
#include "util/shell_notify.h"
#include "util/startup.h"

#include <oleacc.h>
#include <wrl/client.h>
#include <wrl/implements.h>
#include <shellapi.h>
#include <shellscalingapi.h>
#include <windowsx.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <new>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tapir::window {
namespace {

using tapir::kIndexReadyMessage;
using tapir::kProfileMessage;
using tapir::kStartMenuChangedMessage;

bool motionAllowed(const AppState& app) noexcept;
void snapShow(AppState& app);

AppState* stateFromHwnd(HWND hwnd) {
    return reinterpret_cast<AppState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
}

std::wstring_view appSubtitle(const index::App& app) noexcept {
    if (!app.aumid.empty()) return L"UWP";
    if (app.shortLabel == L"AppsFolder" || app.shortLabel == L"App") return L"Win32";
    return app.shortLabel;
}

// Child IDs for the result list are one-based result indices, so a row keeps
// the same ID regardless of how many rows are scrolled into view.
long selectedChildId(const AppState& app) noexcept {
    if (popup::accessibleRowCount(
            popup::listVisible(app.settings.window.compact, app.appsMode, app.text.value()),
            app.moreMenuOpen, app.resultCount) == 0) {
        return CHILDID_SELF;
    }
    if (!popup::resultRowInViewport(app.selected, app.scrollOffset,
                                    app::visibleRowCount(app))) {
        return CHILDID_SELF;
    }
    return static_cast<long>(app.selected + 1);
}

void notifyAccessibleEvent(AppState& app, DWORD event, long childId) noexcept {
    if (!app.visible || app.popup == nullptr) return;
    ::NotifyWinEvent(event, app.popup, OBJID_CLIENT, childId);
}

void notifyStructureChanged(AppState& app) noexcept {
    notifyAccessibleEvent(app, EVENT_OBJECT_REORDER, CHILDID_SELF);
}

void notifyAccessibleFocus(AppState& app) noexcept {
    notifyAccessibleEvent(app, EVENT_OBJECT_FOCUS, selectedChildId(app));
}

void notifyAccessibleSelection(AppState& app) noexcept {
    const long child = selectedChildId(app);
    if (child == CHILDID_SELF) return;
    notifyAccessibleEvent(app, EVENT_OBJECT_SELECTION, child);
    notifyAccessibleEvent(app, EVENT_OBJECT_FOCUS, child);
}

// Opens a config target with its default handler. Missing targets never reach
// the shell: they produce a reason-only log line instead of an error dialog.
void openConfigTarget(util::config::OpenTarget target) {
    const util::config::OpenResolution resolved = util::config::resolveForOpen(target);
    if (resolved.status != util::config::OpenStatus::Ready) {
        diagnostics::append(util::config::logPath(), "tray: cannot open " +
                                                         util::config::describeOpenFailure(resolved) +
                                                         "\n");
        return;
    }
    const HINSTANCE result =
        ShellExecuteW(nullptr, L"open", resolved.path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<std::uintptr_t>(result) > 32) return;

    // A fresh Windows install often has no default handler for .toml or .log.
    // Fall back to a known opener so the action still works in that case.
    const wchar_t* fallback = target == util::config::OpenTarget::ConfigDirectory
                                  ? L"explorer.exe"
                                  : L"notepad.exe";
    const std::wstring quoted = L"\"" + resolved.path + L"\"";
    const HINSTANCE fallbackResult = ShellExecuteW(
        nullptr, L"open", fallback, quoted.c_str(), nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<std::uintptr_t>(fallbackResult) <= 32) {
        diagnostics::append(util::config::logPath(),
                            "tray: shell could not open " + util::wideToUtf8(resolved.path) + "\n");
    }
}

std::filesystem::path probeOutputPath() {
    std::array<wchar_t, 32768> buffer{};
    const DWORD length = GetEnvironmentVariableW(
        L"TAPIR_PROBE_OUT", buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0 || length >= buffer.size()) return {};
    return std::filesystem::path(buffer.data());
}

bool cursorOverTaskbar() {
    const HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (taskbar == nullptr) return false;
    RECT rect{};
    POINT cursor{};
    return GetWindowRect(taskbar, &rect) && GetCursorPos(&cursor) && PtInRect(&rect, cursor);
}

struct MonitorEntry {
    HMONITOR handle = nullptr;
    monitor_policy::Descriptor descriptor{};
};

std::vector<MonitorEntry> g_monitors;
std::vector<monitor_policy::Descriptor> g_descriptors;
std::size_t g_primaryIndex = 0;

unsigned dpiForMonitor(HMONITOR handle) noexcept {
    UINT dpiX = 0;
    UINT dpiY = 0;
    if (SUCCEEDED(GetDpiForMonitor(handle, MDT_EFFECTIVE_DPI, &dpiX, &dpiY)) &&
        dpiX != 0) {
        return static_cast<unsigned>(dpiX);
    }
    return 96;
}

void rebuildDescriptors() {
    g_descriptors.clear();
    for (const auto& entry : g_monitors) g_descriptors.push_back(entry.descriptor);
}

void overrideDpi(HMONITOR handle, unsigned dpi) noexcept {
    for (auto& entry : g_monitors) {
        if (entry.handle == handle) entry.descriptor.dpi = dpi;
    }
    rebuildDescriptors();
}

BOOL CALLBACK collectMonitor(HMONITOR handle, HDC, LPRECT, LPARAM lParam) {
    auto* entries = reinterpret_cast<std::vector<MonitorEntry>*>(lParam);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(handle, &info)) return TRUE;

    const unsigned dpi = dpiForMonitor(handle);

    MonitorEntry entry;
    entry.handle = handle;
    entry.descriptor.work = {info.rcWork.left, info.rcWork.top,
                             info.rcWork.right, info.rcWork.bottom};
    entry.descriptor.dpi = dpi;
    entry.descriptor.primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
    entries->push_back(entry);
    return TRUE;
}

void refreshMonitors() {
    g_monitors.clear();
    g_descriptors.clear();
    g_primaryIndex = 0;
    EnumDisplayMonitors(nullptr, nullptr, collectMonitor,
                        reinterpret_cast<LPARAM>(&g_monitors));
    for (std::size_t i = 0; i < g_monitors.size(); ++i) {
        if (g_monitors[i].descriptor.primary) g_primaryIndex = i;
    }
    rebuildDescriptors();
}

void ensureMonitors() {
    if (g_monitors.empty()) refreshMonitors();
}

bool detailsShown(const AppState& app) noexcept {
    return !app.appsMode && app.settings.window.detailsPane &&
           app.selected < app.resultCount;
}

details_layout::Widths popupWidths(const AppState& app) noexcept {
    const bool show = detailsShown(app);
    return details_layout::partition(
        app.settings.window.widthDip + (show ? details_layout::kWidthDip : 0), show);
}

placement::Rect activeWindowRect(const AppState& app) noexcept {
    HWND target = app.previous;
    if (target == nullptr || IsWindow(target) == FALSE) target = GetForegroundWindow();
    RECT rect{};
    if (target != nullptr && GetWindowRect(target, &rect)) {
        return {rect.left, rect.top, rect.right, rect.bottom};
    }
    return {};
}

struct MonitorChoice {
    placement::Rect work{};
    unsigned dpi = 96;
    bool valid = false;
};

MonitorChoice selectPopupMonitor(const AppState& app) {
    ensureMonitors();

    POINT cursor{};
    GetCursorPos(&cursor);

    if (!g_monitors.empty()) {
        const std::size_t chosen = monitor_policy::select(
            app.settings.window.monitor,
            monitor_policy::Point{static_cast<int>(cursor.x), static_cast<int>(cursor.y)},
            activeWindowRect(app), g_descriptors, g_primaryIndex);
        const std::size_t index = chosen < g_monitors.size()
            ? chosen
            : (g_primaryIndex < g_monitors.size() ? g_primaryIndex : 0);
        return {g_monitors[index].descriptor.work, g_monitors[index].descriptor.dpi, true};
    }

    HMONITOR handle = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(handle, &info)) return {};
    unsigned dpi = 96;
    UINT dpiX = 0;
    UINT dpiY = 0;
    if (SUCCEEDED(GetDpiForMonitor(handle, MDT_EFFECTIVE_DPI, &dpiX, &dpiY)) && dpiX != 0) {
        dpi = static_cast<unsigned>(dpiX);
    }
    return {{info.rcWork.left, info.rcWork.top, info.rcWork.right, info.rcWork.bottom}, dpi, true};
}

MonitorChoice syncDpiToMonitor(AppState& app) {
    const MonitorChoice choice = selectPopupMonitor(app);
    if (choice.valid) app.dpi = choice.dpi;
    return choice;
}

// The section headers drawn for the current palette state. Mirrors the render
// layout: each section starts with a header above its first visible row, so a
// section that starts past the last visible row is dropped.
struct SectionPlan {
    std::array<render::SectionView, 2> sections{};
    std::size_t count = 0;
};

std::size_t launchedRowCount(const AppState& app, std::size_t visible) {
    std::array<std::uint32_t, kMaxResults> launchCounts{};
    const std::size_t rows = std::min(visible, launchCounts.size());
    for (std::size_t i = 0; i < rows; ++i) {
        const fuzzy::Result* result = app::resultAtRow(app, i);
        launchCounts[i] = result != nullptr ? result->launchCount : 0;
    }
    return popup::frequentRowCount(
        std::span<const std::uint32_t>(launchCounts.data(), rows));
}

SectionPlan planSections(const AppState& app) {
    SectionPlan plan;
    if (app.moreMenuOpen) return plan;
    if (!popup::listVisible(app.settings.window.compact, app.appsMode, app.text.value())) {
        return plan;
    }
    const std::size_t visible = std::min(app::visibleRowCount(app), kMaxResults);

    if (!app.appsMode) {
        // Clipboard rows are newest first, so this group really is recency.
        plan.sections[plan.count++] = {L"Recent", 0, visible};
        return plan;
    }
    if (!app.text.value().empty()) {
        if (visible > 1) {
            plan.sections[plan.count++] = {L"Best match", 0, 1};
            plan.sections[plan.count++] = {L"Other", 1, visible - 1};
        } else {
            plan.sections[plan.count++] = {L"Best match", 0, visible};
        }
        return plan;
    }

    // Empty query: the ranking already puts apps with persisted launch counts
    // first, so they form the leading rows and get their own Frequent group.
    // It is ranked by launch count, not by a timestamp, so it is not "Recent".
    const std::size_t launched = launchedRowCount(app, visible);
    if (launched > 0) {
        plan.sections[plan.count++] = {L"Frequent", 0, launched};
        if (visible > launched) {
            plan.sections[plan.count++] = {L"All apps", launched, visible - launched};
        }
        return plan;
    }
    plan.sections[plan.count++] = {L"All apps", 0, visible};
    return plan;
}

int sectionHeaderCount(const AppState& app, bool reserveMaximum = false) {
    if (reserveMaximum) return 2;
    return static_cast<int>(planSections(app).count);
}

int desiredHeightDip(const AppState& app) noexcept {
    if (app.moreMenuOpen) {
        const int rows = app.moreCount > 0 ? static_cast<int>(app.moreCount) : 1;
        return static_cast<int>(render::kSearchRowHeightDip + 8.0f +
                                 static_cast<float>(rows) * render::kMoreMenuRowHeightDip +
                                 12.0f);
    }
    const bool listVisible = popup::listVisible(
        app.settings.window.compact, app.appsMode, app.text.value());
    if (!listVisible) return static_cast<int>(render::kSearchRowHeightDip);
    const int rows = static_cast<int>(app::visibleRowCount(app));
    const int shown = rows > 0 ? rows : 1; // the empty state still occupies one row
    const int headerCount = sectionHeaderCount(app);
    return static_cast<int>(render::kSearchRowHeightDip +
                             static_cast<float>(headerCount) * render::kSectionHeaderHeightDip +
                             static_cast<float>(shown) * render::kResultRowHeightDip +
                             render::kCommandBarHeightDip);
}

int maxHeightDip(const AppState& app) noexcept {
    const int rows = std::max(1, app.settings.window.maxVisibleRows);
    const int headerCount = sectionHeaderCount(app, true);
    const int listHeight = static_cast<int>(
        render::kSearchRowHeightDip +
        static_cast<float>(headerCount) * render::kSectionHeaderHeightDip +
        static_cast<float>(rows) * render::kResultRowHeightDip +
        render::kCommandBarHeightDip);
    const int menuHeight = static_cast<int>(
        render::kSearchRowHeightDip + 8.0f +
        static_cast<float>(kMaxMoreActions) * render::kMoreMenuRowHeightDip + 12.0f);
    return std::max(listHeight, menuHeight);
}

void reposition(AppState& app, int heightDip) {
    HWND hwnd = app.popup;
    if (hwnd == nullptr) return;

    const MonitorChoice choice = syncDpiToMonitor(app);
    if (!choice.valid) return;

    placement::Position position = placement::Position::UpperCenter;
    switch (app.settings.window.position) {
    case WindowPosition::UpperCenter:
        position = placement::Position::UpperCenter;
        break;
    case WindowPosition::Center:
        position = placement::Position::Center;
        break;
    }

    const details_layout::Widths widths = popupWidths(app);
    const placement::Rect r = placement::compute(
        choice.work, widths.listDip + widths.paneDip, heightDip, choice.dpi, position);

    SetWindowPos(hwnd, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                 SWP_NOZORDER | SWP_NOACTIVATE);
}

bool highContrastActive() noexcept {
    HIGHCONTRASTW hc{};
    hc.cbSize = sizeof(hc);
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) != 0 &&
           (hc.dwFlags & HCF_HIGHCONTRASTON) != 0;
}

void draw(AppState& app) {
    if (app.gfx == nullptr) return;
    app::refreshResults(app);

    const std::int64_t nowMs = static_cast<std::int64_t>(GetTickCount64());
    FILETIME nowFiletime{};
    GetSystemTimeAsFileTime(&nowFiletime);
    const std::uint64_t nowTicks =
        (static_cast<std::uint64_t>(nowFiletime.dwHighDateTime) << 32) |
        static_cast<std::uint64_t>(nowFiletime.dwLowDateTime);
    std::wstring footerCharCount;
    std::wstring footerCopied;
    std::array<std::wstring, kMaxResults> timestamps{};

    const std::wstring_view placeholder = app.moreMenuOpen ? L"Filter actions..."
        : app.appsMode ? L"Search apps..." : L"Search clipboard...";
    const wchar_t glyph = app.appsMode ? static_cast<wchar_t>(0xE721) : static_cast<wchar_t>(0xE723);
    render::PaletteView view;
    view.search.text = app.moreMenuOpen ? app.moreFilter : app.text.value();
    view.search.placeholder = placeholder;
    view.search.caret = app.moreMenuOpen ? app.moreFilter.size() : app.text.caret();
    view.search.selection = app.moreMenuOpen
        ? std::pair<std::size_t, std::size_t>{0, 0} : app.text.selection();
    view.search.focused = app.focused;
    view.search.glyph = glyph;
    view.search.ghost = app.moreMenuOpen ? L""
        : popup::ghostSuffix(app::ghostTitle(app), app.text.value());
    if (app.moreMenuOpen) {
        view.search.activeModeLabel = L"Actions";
        view.search.inactiveModeLabel = L"";
        view.search.modeKey = L"";
        view.search.activeModeIndex = 0;
    } else {
        // activeModeIndex selects which label is current; keep label order fixed.
        view.search.activeModeLabel = L"Apps";
        view.search.inactiveModeLabel = L"Clipboard";
        view.search.modeKey = L"Tab";
        view.search.activeModeIndex = app.appsMode ? 0 : 1;
    }
    const details_layout::Widths widths = popupWidths(app);
    view.search.widthDip = static_cast<float>(widths.listDip);
    view.search.heightDip = render::kSearchRowHeightDip;
    view.firstVisibleRow = app.scrollOffset;
    view.highContrast = highContrastActive();
    view.dpi = app.dpi;

    view.details.show = widths.paneDip > 0;
    if (view.details.show) {
        const clipboard::Entry* entry = app::clipboardEntryAtRow(
            app, static_cast<int>(app.selected - app.scrollOffset));
        if (entry != app.detailsEntry) {
            app.detailsEntry = entry;
            app.detailsScrollDip = 0;
        }
        view.details.text = entry != nullptr ? entry->text : std::wstring_view{};
        view.details.label = L"Details";
        view.details.emptyLabel = L"(empty)";
        view.details.scrollDip = app.detailsScrollDip;
        view.details.widthDip = static_cast<float>(widths.paneDip);
        view.details.heightDip = static_cast<float>(desiredHeightDip(app));
        if (entry != nullptr) {
            view.details.monospace = entry->kind == clipboard::ClipboardKind::Code;
            switch (entry->kind) {
            case clipboard::ClipboardKind::Link:
                view.details.footerType = L"Link";
                break;
            case clipboard::ClipboardKind::Code:
                view.details.footerType = L"Code";
                break;
            case clipboard::ClipboardKind::Path:
                view.details.footerType = L"Path";
                break;
            case clipboard::ClipboardKind::Image:
                view.details.footerType = L"Image";
                break;
            default:
                view.details.footerType = L"Text";
                break;
            }
            footerCharCount = std::to_wstring(entry->text.size()) + L" chars";
            view.details.footerCharCount = footerCharCount;
            footerCopied = clipboard::RelativeTime(entry->filetime, nowTicks);
            view.details.footerCopied = footerCopied;
            view.details.showScrollHint = true;
        }
    }

    view.listVisible = !app.moreMenuOpen && popup::listVisible(
        app.settings.window.compact, app.appsMode, app.text.value());

    std::array<render::MenuRowView, kMaxMoreActions> menuRows{};
    if (app.moreMenuOpen) {
        for (std::size_t i = 0; i < app.moreCount && i < menuRows.size(); ++i) {
            menuRows[i] = render::MenuRowView{app.moreItems[i].label, i == app.moreSelected};
        }
        view.menu.rows = menuRows.data();
        view.menu.rowCount = app.moreCount;
    }

    std::array<render::ResultRowView, kMaxResults> rows{};
    const std::size_t visible = std::min(app::visibleRowCount(app), rows.size());
    for (std::size_t i = 0; i < visible; ++i) {
        const fuzzy::Result* result = app::resultAtRow(app, i);
        if (result == nullptr) continue;
        const bool isSelected = i == app.selected - app.scrollOffset;
        if (app.appsMode) {
            const index::App* found = app::appAtRow(app, i);
            if (found == nullptr) continue;
            rows[i].title = found->name;
            rows[i].subtitle = appSubtitle(*found);
            if (view.listVisible && app.gfx != nullptr && app.gfx->iconLoader) {
                rows[i].icon = app.gfx->iconLoader->Get(found->iconKey, app.dpi).Get();
            }
        } else {
            const clipboard::Entry* entry = app::clipboardEntryAtRow(app, i);
            if (entry == nullptr) continue;
            rows[i].title = entry->preview;
            rows[i].kind = entry->kind;
            rows[i].pinned = entry->pinned;
            timestamps[i] = clipboard::RelativeTime(entry->filetime, nowTicks);
            rows[i].timestampLabel = timestamps[i];
            rows[i].tailEllipsis = entry->kind == clipboard::ClipboardKind::Link ||
                                   entry->kind == clipboard::ClipboardKind::Path;
        }
        rows[i].matched = result->matched;
        rows[i].matchedCount = result->matchedCount;
        rows[i].selected = isSelected;
        rows[i].hovered = static_cast<int>(i) == app.hoveredRow;
        if (isSelected && app.selectionAnimation.active()) {
            const float span = static_cast<float>(app.selectionFromRow) -
                               static_cast<float>(app.selectionToRow);
            rows[i].pillOffsetDip =
                span * render::kResultRowHeightDip * (1.0f - app.selectionAnimation.progress(nowMs));
        }
    }
    view.rows = rows.data();
    view.rowCount = visible;

    const SectionPlan sections = planSections(app);
    view.sections = sections.sections.data();
    view.sectionCount = sections.count;
    view.emptyLabel = app.appsMode
                          ? (app.appIndex != nullptr && !app.appIndex->Ready()
                                 ? L"Loading apps..."
                                 : L"No results")
                          : L"No clipboard history";
    view.showEmptyState = popup::needsEmptyState(view.listVisible, app.resultCount);
    view.commands.filterGlyph = static_cast<wchar_t>(0xE71C);
    view.commands.primaryKey = L"Enter";
    view.commands.primaryLabel = app.appsMode ? L" Open" : L" Paste";
    view.commands.moreKey = L"Ctrl+K";
    view.commands.moreLabel = L" Actions";
    view.commands.showMore = true;
    view.commands.showFilter = !app.moreMenuOpen && !app.text.value().empty();
    view.status = app.statusText;
    // Only animation frames wait for the compositor. An input frame is drawn in
    // response to a keystroke and must reach the screen now, not one vblank
    // later, or posted keys queue behind the present (#58).
    const bool paced = app.showAnimation.active() || app.compactAnimation.active() ||
                       app.selectionAnimation.active();
    gfx::render(*app.gfx, view, paced);
    app.probe.finishUi();
}

// The visible half of a failure (#77). `tapir.log` keeps the machine-readable
// line (`paste::failureText`, or the Win32 error behind a refused launch); this
// is the sentence the command bar shows. One line at a time: a new failure
// replaces the old one instead of stacking.
void setStatus(AppState& app, std::wstring_view text) {
    if (text.empty() || app.statusText == text) return;
    app.statusText.assign(text);
    if (app.popup == nullptr || !app.visible) return;
    // MSAA clients read the sentence as the client object's description; the
    // event is what tells an assistive client to read it again.
    notifyAccessibleEvent(app, EVENT_OBJECT_DESCRIPTIONCHANGE, CHILDID_SELF);
    draw(app);
}

void clearStatus(AppState& app) {
    if (app.statusText.empty()) return;
    app.statusText.clear();
    if (app.popup != nullptr && app.visible) draw(app);
}

constexpr UINT_PTR kCompactTimerId = 2;
constexpr UINT_PTR kSelectionTimerId = 6;
constexpr UINT_PTR kReloadTimerId = 3;
constexpr UINT_PTR kHistorySaveTimerId = 4;
constexpr UINT_PTR kIndexRebuildTimerId = 7;
constexpr UINT kFrameIntervalMs = 16;
constexpr UINT kReloadDebounceMs = 300;
constexpr UINT kHistorySaveDebounceMs = 500;

void flushHistory(AppState& app) {
    if (app.historySaveTimerActive && app.popup != nullptr) {
        KillTimer(app.popup, kHistorySaveTimerId);
        app.historySaveTimerActive = false;
    }
    if (app.demoMode || app.clipboard == nullptr) return;
    history_store::Save(app.settings.privacy.encryptHistory, app.clipboard->ToRecords());
}

void scheduleHistorySave(AppState& app) {
    if (app.popup == nullptr) return;
    KillTimer(app.popup, kHistorySaveTimerId);
    if (SetTimer(app.popup, kHistorySaveTimerId, kHistorySaveDebounceMs, nullptr) == 0) {
        flushHistory(app);
    } else {
        app.historySaveTimerActive = true;
    }
}

void markHistoryChanged(AppState& app) {
    if (app.clipboard == nullptr) return;
    app.clipboardRevision = app.clipboard->revision();
    scheduleHistorySave(app);
}

void stopCompactTimer(AppState& app) {
    if (app.compactTimerActive && app.popup != nullptr) {
        KillTimer(app.popup, kCompactTimerId);
        app.compactTimerActive = false;
    }
}

void stopSelectionTimer(AppState& app) {
    if (app.selectionTimerActive && app.popup != nullptr) {
        KillTimer(app.popup, kSelectionTimerId);
        app.selectionTimerActive = false;
    }
}

void snapSelection(AppState& app) {
    if (!app.selectionAnimation.active() && !app.selectionTimerActive) return;
    stopSelectionTimer(app);
    app.selectionAnimation.snap();
    draw(app);
}

void beginSelectionSlide(AppState& app, std::size_t fromRow, std::size_t toRow) {
    app.selectionAnimation.snap();
    if (fromRow == toRow || app.popup == nullptr || !motionAllowed(app)) return;
    app.selectionFromRow = fromRow;
    app.selectionToRow = toRow;
    const std::int64_t now = static_cast<std::int64_t>(GetTickCount64());
    app.selectionAnimation.start(now, anim::kSelectionMs);
    if (SetTimer(app.popup, kSelectionTimerId, kFrameIntervalMs, nullptr) == 0) {
        app.selectionAnimation.snap();
        return;
    }
    app.selectionTimerActive = true;
}

void tickSelection(AppState& app) {
    const std::int64_t now = static_cast<std::int64_t>(GetTickCount64());
    if (!app.selectionAnimation.update(now)) {
        stopSelectionTimer(app);
        draw(app);
        return;
    }
    draw(app);
}

void moveSelectionWithSlide(AppState& app, int delta) {
    const std::size_t before = app.selected - app.scrollOffset;
    const std::size_t beforeSelected = app.selected;
    const std::size_t beforeScroll = app.scrollOffset;
    app::moveSelection(app, delta);
    const std::size_t after = app.selected - app.scrollOffset;
    if (app.scrollOffset != beforeScroll) notifyStructureChanged(app);
    if (app.selected != beforeSelected) notifyAccessibleSelection(app);
    beginSelectionSlide(app, before, after);
}

int currentHeightDip(const AppState& app) noexcept {
    RECT rect{};
    if (app.popup == nullptr || !GetWindowRect(app.popup, &rect)) return 0;
    const std::int64_t px = rect.bottom - rect.top;
    return static_cast<int>((px * 96 + app.dpi / 2) / app.dpi);
}

int currentWidthDip(const AppState& app) noexcept {
    RECT rect{};
    if (app.popup == nullptr || !GetWindowRect(app.popup, &rect)) return 0;
    const std::int64_t px = rect.right - rect.left;
    return static_cast<int>((px * 96 + app.dpi / 2) / app.dpi);
}

void snapCompact(AppState& app) {
    if (!app.compactAnimation.active() && !app.compactTimerActive) return;
    stopCompactTimer(app);
    app.compactAnimation.snap();
    reposition(app, app.compactToHeightDip);
    draw(app);
}

void tickCompact(AppState& app) {
    if (!app.compactAnimation.active()) {
        stopCompactTimer(app);
        return;
    }
    const std::int64_t now = static_cast<std::int64_t>(GetTickCount64());
    const int height = popup::interpolateHeight(
        app.compactFromHeightDip, app.compactToHeightDip,
        app.compactAnimation.progress(now));
    reposition(app, height);
    if (!app.compactAnimation.update(now)) {
        stopCompactTimer(app);
        reposition(app, app.compactToHeightDip);
        draw(app);
    }
}

// Packaged apps are launched by AUMID, so Run as administrator, Open file
// location and Copy path cannot work for them. A missing selection is treated
// the same way: the only action left is Open, which is a no-op without a target.
bool moreTargetIsPackaged(const AppState& app) {
    if (!app.appsMode) return false;
    const index::App* target = app::appAtResult(app, app.selected);
    // Every shell:AppsFolder entry has an AUMID, not just packaged apps. The
    // packaged (MSIX/UWP) ones are the ones whose AUMID joins a package family
    // to an app id with '!', and index::Launch uses the same test to pick
    // IApplicationActivationManager over ShellExecuteEx. Those have no file
    // path and cannot be elevated.
    return target == nullptr ||
           target->aumid.find(L'!') != std::wstring::npos;
}

// Everything that wants a re-enumerated app index funnels through this timer, so
// a burst of triggers collapses into one build. The Start-menu watcher and the
// shell:AppsFolder notification path use different delays; whichever fires
// first arms the timer, and a later trigger may only push it back while the
// burst cap allows (see indexwatch::appsFolderDebounceDelayMs).
void scheduleIndexRebuild(AppState& app, UINT delayMs) {
    if (app.popup == nullptr) return;
    if (delayMs == 0) {
        // Burst cap reached: let the already-armed timer fire instead of
        // restarting it, and let a running build finish.
        if (app.indexRebuildTimerActive) return;
        delayMs = 1;
    }
    KillTimer(app.popup, kIndexRebuildTimerId);
    if (SetTimer(app.popup, kIndexRebuildTimerId, delayMs, nullptr) != 0) {
        app.indexRebuildTimerActive = true;
    } else {
        // No timer available: refresh right away rather than losing the change.
        app.indexRebuildTimerActive = false;
        if (!app.demoMode && app.appIndex != nullptr) {
            app.appIndex->Refresh(app.settings, app.popup, kIndexReadyMessage);
        }
    }
}

// Called from the shell:AppsFolder notification handler. The first trigger of a
// burst opens the window; later ones may only extend it up to the cap.
void scheduleAppsFolderRebuild(AppState& app) {
    const std::uint64_t now = GetTickCount64();
    if (!app.appsFolderBurstActive) {
        app.appsFolderBurstActive = true;
        app.appsFolderBurstStartTick = now;
    }
    const std::uint64_t elapsed = now - app.appsFolderBurstStartTick;
    scheduleIndexRebuild(app,
                         tapir::indexwatch::appsFolderDebounceDelayMs(elapsed));
}

void refreshMoreMenu(AppState& app) {
    if (!app.moreMenuOpen) return;
    app.moreCount = popup::filterMoreActions(app.appsMode, moreTargetIsPackaged(app),
                                             app.moreFilter, app.moreItems);
    if (app.moreSelected >= app.moreCount) {
        app.moreSelected = app.moreCount > 0 ? app.moreCount - 1 : 0;
    }
}

void openMoreMenu(AppState& app) {
    app.moreMenuOpen = true;
    app.moreFilter.clear();
    app.moreSelected = 0;
    app.hoveredRow = -1;
    refreshMoreMenu(app);
    // A painted popup has no HMENU to raise the system menu events, so raise
    // them from the client object. The MSAA-UIA proxy forwards these as
    // MenuOpened/MenuClosed, which gives screen readers an audible boundary.
    notifyAccessibleEvent(app, EVENT_SYSTEM_MENUPOPUPSTART, CHILDID_SELF);
    notifyStructureChanged(app);
}

void onContentChanged(AppState& app) {
    refreshMoreMenu(app);
    snapShow(app);
    app.probe.markInput();
    const std::uint64_t beforeRevision = app.resultsRevision;
    app::refreshResults(app);
    if (app.resultsRevision != beforeRevision) {
        notifyStructureChanged(app);
        notifyAccessibleSelection(app);
    }
    if (app.popup == nullptr) return;
    const int target = desiredHeightDip(app);
    const int current = currentHeightDip(app);
    if (target == current) {
        const details_layout::Widths widths = popupWidths(app);
        if (currentWidthDip(app) != widths.listDip + widths.paneDip) reposition(app, target);
        draw(app);
        return;
    }
    if (!motionAllowed(app) || app.gfx == nullptr) {
        stopCompactTimer(app);
        app.compactAnimation.snap();
        reposition(app, target);
        draw(app);
        return;
    }
    stopCompactTimer(app);
    app.compactFromHeightDip = current;
    app.compactToHeightDip = target;
    app.compactAnimation.reset();
    const std::int64_t now = static_cast<std::int64_t>(GetTickCount64());
    app.compactAnimation.start(now, anim::kCompactMs);
    if (SetTimer(app.popup, kCompactTimerId, kFrameIntervalMs, nullptr) != 0) {
        app.compactTimerActive = true;
        // Render the target content once up front. The swap chain is max-sized
        // and clipped by the window, so resize frames only need to move it.
        draw(app);
    } else {
        app.compactAnimation.snap();
        reposition(app, target);
        draw(app);
    }
}

int rowAtPoint(const AppState& app, int xPx, int yPx) noexcept {
    if (!popup::resultRowHitTestAllowed(
            app.moreMenuOpen,
            popup::listVisible(app.settings.window.compact, app.appsMode, app.text.value()))) {
        return -1;
    }
    const float scale = static_cast<float>(app.dpi) / 96.0f;
    const float xDip = static_cast<float>(xPx) / scale;
    const float yDip = static_cast<float>(yPx) / scale;
    if (xPx < 0) return -1;
    const details_layout::Widths widths = popupWidths(app);
    if (xDip >= static_cast<float>(widths.listDip)) return -1;

    const SectionPlan plan = planSections(app);
    // resultRowAtY works in visible-row space; section boundaries are stored as
    // absolute result indices, so drop headers scrolled off the top and rebase
    // the rest on scrollOffset.
    std::array<std::size_t, 2> headerRows{};
    std::size_t headerCount = 0;
    for (std::size_t i = 0; i < plan.count; ++i) {
        const std::size_t firstRow = plan.sections[i].firstRow;
        if (firstRow < app.scrollOffset) continue;
        headerRows[headerCount++] = firstRow - app.scrollOffset;
    }
    const std::size_t rowCount = std::min(app::visibleRowCount(app), kMaxResults);
    return popup::resultRowAtY(
        yDip, rowCount,
        std::span<const std::size_t>(headerRows.data(), headerCount),
        render::kSearchRowHeightDip, render::kSectionHeaderHeightDip,
        render::kResultRowHeightDip);
}

constexpr UINT_PTR kShowTimerId = 1;
constexpr float kShowRiseDip = 6.0f;

bool clientAreaAnimationsEnabled() noexcept {
    BOOL enabled = FALSE;
    return SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0) != 0 && enabled != FALSE;
}

bool motionAllowed(const AppState& app) noexcept {
    return popup::motionAllowed(app.settings.general.animations,
                                clientAreaAnimationsEnabled());
}

void stopShowTimer(AppState& app) {
    if (app.showTimerActive && app.popup != nullptr) {
        KillTimer(app.popup, kShowTimerId);
        app.showTimerActive = false;
    }
}

float showOffsetPx(const AppState& app, float progress) noexcept {
    return kShowRiseDip * (1.0f - progress) * static_cast<float>(app.dpi) / 96.0f;
}

void setWindowTop(AppState& app, int topPx) {
    if (app.popup == nullptr) return;
    SetWindowPos(app.popup, nullptr, app.showFinalPos.x, topPx, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void snapShow(AppState& app) {
    if (!app.showAnimation.active() && !app.showTimerActive) return;
    stopShowTimer(app);
    app.showAnimation.snap();
    setWindowTop(app, app.showFinalPos.y);
}

void snapActive(AppState& app) {
    snapShow(app);
    snapSelection(app);
    snapCompact(app);
}

void tickShow(AppState& app) {
    if (!app.showAnimation.active() || app.gfx == nullptr) {
        stopShowTimer(app);
        return;
    }
    const std::int64_t now = static_cast<std::int64_t>(GetTickCount64());
    const float progress = app.showAnimation.progress(now);
    setWindowTop(app, app.showFinalPos.y +
                          static_cast<int>(showOffsetPx(app, progress)));
    if (!app.showAnimation.update(now)) {
        stopShowTimer(app);
        setWindowTop(app, app.showFinalPos.y);
    }
}

void refreshSize(AppState& app, bool drawContent = true) {
    RECT rect{};
    if (app.popup == nullptr || !GetWindowRect(app.popup, &rect)) return;
    // Height changes only clip the max-sized swap chain; resizing it here
    // leaves the new area unpainted until the compositor catches up.
    const int widthPx = rect.right - rect.left;
    if (app.gfx->widthPx != widthPx) {
        gfx::resize(*app.gfx, app.dpi, widthPx, app.gfx->heightPx);
        drawContent = true;
    }
    if (drawContent) draw(app);
}

void applySettings(AppState& app) {
    if (app.popup == nullptr) return;
    if (app.demoMode) {
        if (app.gfx != nullptr) gfx::applySettings(*app.gfx, app.popup, app.settings);
        snapActive(app);
        app::refreshResults(app);
        notifyStructureChanged(app);
        reposition(app, desiredHeightDip(app));
        refreshSize(app);
        return;
    }
    hotkey::unregisterHotkey(app.popup, app.hotkeyId);
    const auto combo = hotkey::parse(app.settings.general.hotkey);
    if (!combo || !hotkey::registerHotkey(app.popup, app.hotkeyId, *combo)) {
        const std::wstring message =
            std::wstring(kAppName) + L": the hotkey " + app.settings.general.hotkey +
            L" is already in use by another application. " +
            L"Close that application or change the hotkey in config.toml.";
        MessageBoxW(nullptr, message.c_str(), kAppName.data(), MB_OK | MB_ICONWARNING);
    }
    tapir::util::startup::applyFromSettings(app.settings.general.startWithWindows);
    if (app.clipboard != nullptr) {
        app.clipboard->ApplyLimits(app.settings.history);
        scheduleHistorySave(app);
    }
    if (app.appIndex != nullptr) {
        app.appIndex->Restart(app.settings, app.popup, kIndexReadyMessage);
    }
    if (app.gfx != nullptr)     gfx::applySettings(*app.gfx, app.popup, app.settings);
    snapActive(app);
    app::refreshResults(app);
    notifyStructureChanged(app);
    reposition(app, desiredHeightDip(app));
    refreshSize(app);
}

void reloadSettings(AppState& app) {
    if (app.demoMode) return;
    const auto loaded = app.configWatcher.refresh();
    if (!loaded.changed) return;
    app.settings = loaded.settings;
    applySettings(app);
    tray::setAnimationsChecked(app.settings.general.animations);
}

std::string readConfigText(const std::wstring& path) {
    std::ifstream file(std::filesystem::path(path), std::ios::binary);
    if (!file) return config::defaultText();
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

bool writeConfigText(const std::wstring& path, const std::string& text) {
    const std::wstring temp = path + L".tmp";
    {
        std::ofstream file(std::filesystem::path(temp), std::ios::binary | std::ios::trunc);
        if (!file) return false;
        file.write(text.data(), static_cast<std::streamsize>(text.size()));
        if (!file) return false;
    }
    return MoveFileExW(temp.c_str(), path.c_str(),
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
}

AppState* g_settingsOwner = nullptr;

void commitConfig(AppState& app, std::span<const config_writer::Value> values) {
    if (app.demoMode) return;
    const std::wstring path = util::config::configPath();
    const std::string original = readConfigText(path);
    const std::string patched = config_writer::patch(original, values);
    const auto loaded = config::parse(patched);
    if (!loaded.valid) {
        diagnostics::append(util::config::logPath(), "refusing invalid config write");
        return;
    }
    app.selfWritePending = true;
    app.configWatcher.acknowledge();
    if (!writeConfigText(path, patched)) {
        app.selfWritePending = false;
        diagnostics::append(util::config::logPath(), "config write failed");
        return;
    }
    if (loaded.settings.privacy.encryptHistory != app.settings.privacy.encryptHistory) {
        const bool backedUp = CopyFileW(util::config::historyPath().c_str(),
                                        util::config::historyBackupPath().c_str(), FALSE) != FALSE;
        const bool converted = backedUp &&
            history_store::Save(loaded.settings.privacy.encryptHistory, history_store::Load());
        if (!converted) {
            writeConfigText(path, original);
            app.configWatcher.acknowledge();
            app.selfWritePending = true;
            diagnostics::append(util::config::logPath(),
                                "history encryption conversion failed; config reverted");
            return;
        }
    }
    app.settings = loaded.settings;
    applySettings(app);
    tray::setAnimationsChecked(app.settings.general.animations);
}

void onSettingsDone(const settings::Result& result) {
    AppState* app = g_settingsOwner;
    if (app == nullptr) return;
    if (!result.ok) return;
    commitConfig(*app, result.values);
}

bool copyToClipboard(HWND hwnd, const std::wstring& text) {
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (!OpenClipboard(hwnd)) {
            Sleep(30);
            continue;
        }
        EmptyClipboard();
        const std::size_t bytes = (text.size() + 1) * sizeof(wchar_t);
        HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (memory == nullptr) {
            CloseClipboard();
            return false;
        }
        wchar_t* dest = static_cast<wchar_t*>(GlobalLock(memory));
        if (dest != nullptr) {
            memcpy(dest, text.c_str(), bytes);
            GlobalUnlock(memory);
        }
        SetClipboardData(CF_UNICODETEXT, memory);
        CloseClipboard();
        return true;
    }
    return false;
}

std::wstring pasteFromClipboard(HWND hwnd) {
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (!OpenClipboard(hwnd)) {
            Sleep(30);
            continue;
        }
        HANDLE data = GetClipboardData(CF_UNICODETEXT);
        std::wstring result;
        if (data != nullptr) {
            const wchar_t* src = static_cast<const wchar_t*>(GlobalLock(data));
            if (src != nullptr) {
                result = src;
                GlobalUnlock(data);
            }
        }
        CloseClipboard();
        return result;
    }
    return {};
}

constexpr DWORD kFocusPollSliceMs = 16;
constexpr UINT kPasteKeyCount = 4;

void drainMessages() {
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) {
            PostQuitMessage(0);
            break;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

class ThreadAttach {
public:
    ThreadAttach() = default;
    ThreadAttach(const ThreadAttach&) = delete;
    ThreadAttach& operator=(const ThreadAttach&) = delete;
    ~ThreadAttach() { detach(); }

    void attach(DWORD from, DWORD to) {
        if (from == to || attached_) return;
        from_ = from;
        to_ = to;
        attached_ = AttachThreadInput(from_, to_, TRUE) != FALSE;
    }

    void detach() noexcept {
        if (!attached_) return;
        AttachThreadInput(from_, to_, FALSE);
        attached_ = false;
    }

    bool attached() const noexcept { return attached_; }

private:
    DWORD from_ = 0;
    DWORD to_ = 0;
    bool attached_ = false;
};

bool targetHasFocus(HWND target) noexcept {
    const DWORD thread = GetWindowThreadProcessId(target, nullptr);
    if (thread == 0) return false;
    GUITHREADINFO info{};
    info.cbSize = sizeof(info);
    if (!GetGUIThreadInfo(thread, &info) || info.hwndFocus == nullptr) return false;
    return info.hwndFocus == target || IsChild(target, info.hwndFocus) != FALSE;
}

bool sendCtrlV() noexcept {
    INPUT keys[kPasteKeyCount]{};
    keys[0].type = INPUT_KEYBOARD;
    keys[0].ki.wVk = VK_CONTROL;
    keys[1].type = INPUT_KEYBOARD;
    keys[1].ki.wVk = 'V';
    keys[2] = keys[1];
    keys[2].ki.dwFlags = KEYEVENTF_KEYUP;
    keys[3] = keys[0];
    keys[3].ki.dwFlags = KEYEVENTF_KEYUP;
    return SendInput(kPasteKeyCount, keys, sizeof(INPUT)) == kPasteKeyCount;
}

class PasteGuard {
public:
    explicit PasteGuard(AppState& app) : app_(app) { app_.pasteActive = true; }
    PasteGuard(const PasteGuard&) = delete;
    PasteGuard& operator=(const PasteGuard&) = delete;
    ~PasteGuard() { app_.pasteActive = false; }

private:
    AppState& app_;
};

void runPasteFlow(AppState& app, paste::Mode mode) {
    const clipboard::Entry* entry = nullptr;
    if (app.clipboard != nullptr && app.selected < app.resultCount) {
        entry = app.clipboard->EntryAt(app.results[app.selected].index);
    }
    if (entry == nullptr) {
        OutputDebugStringA("tapir: paste failed - no selected clipboard item\n");
        diagnostics::append(util::config::logPath(),
                            "tapir: paste failed - no selected clipboard item\n");
        setStatus(app, L"Could not paste: nothing is selected");
        return;
    }

    const std::wstring text = entry->text;
    const HWND target = app.previous;
    const DWORD popupThread = GetCurrentThreadId();
    DWORD targetThread = 0;
    ThreadAttach attach;
    PasteGuard guard(app);

    paste::Flow flow(mode);
    paste::Observation observation{};
    while (!flow.done()) {
        observation = {};
        switch (flow.current()) {
        case paste::Action::HidePopup:
            hide(app);
            break;
        case paste::Action::ValidateTarget:
            observation.validTarget = target != nullptr && target != app.popup &&
                                      IsWindow(target) != FALSE &&
                                      GetWindowThreadProcessId(target, &targetThread) != 0;
            break;
        case paste::Action::RestoreDirect:
            observation.restoreSucceeded = SetForegroundWindow(target) != FALSE;
            break;
        case paste::Action::RestoreAttached:
            // Windows restricts SetForegroundWindow when the caller does not own
            // the foreground window; attaching to the target's input queue is the
            // documented workaround. The bounded focus polls below verify the
            // result instead of a one-shot check that could race focus settling.
            attach.attach(popupThread, targetThread);
            SetForegroundWindow(target);
            observation.restoreSucceeded = attach.attached();
            break;
        case paste::Action::PollFocus: {
            const std::int64_t now = static_cast<std::int64_t>(GetTickCount64());
            const std::int64_t wait =
                std::min<std::int64_t>(flow.remainingMs(now), kFocusPollSliceMs);
            MsgWaitForMultipleObjects(0, nullptr, FALSE, static_cast<DWORD>(wait), QS_ALLINPUT);
            drainMessages();
            observation.foregroundOnTarget = GetForegroundWindow() == target;
            observation.targetThreadFocused = targetHasFocus(target);
            break;
        }
        case paste::Action::WriteClipboard:
            observation.clipboardWritten = clipboard::WriteOwnText(text);
            break;
        case paste::Action::SendCtrlV:
            observation.keysSent = sendCtrlV();
            break;
        case paste::Action::DetachThreads:
            attach.detach();
            break;
        case paste::Action::ClearMarker:
            clipboard::clearOwnWriteMarker();
            break;
        case paste::Action::LogFailure: {
            std::string line = "tapir: paste failed - ";
            line += paste::failureText(flow.failure());
            line += "\n";
            OutputDebugStringA(line.c_str());
            diagnostics::append(util::config::logPath(), line);
            // The flow hid the popup before it validated the target, so record
            // the sentence now and bring the popup back below; otherwise a
            // failed paste would be silent on screen.
            setStatus(app, status::pasteFailure(flow.failure()));
            break;
        }
        default:
            break;
        }
        flow.observe(observation, static_cast<std::int64_t>(GetTickCount64()));
    }
    attach.detach();
    // Paste hid the popup to get out of the way. A failure leaves the user
    // with nothing on screen, so bring it back carrying the sentence; success
    // stays hidden because the paste already happened.
    if (flow.failure() != paste::Failure::None) {
        // Keep the stored target: show() would replace it with whatever holds
        // the foreground now. The failed target stays the target, so a retry
        // reports the same failure instead of pasting into a random window.
        const HWND savedTarget = app.previous;
        show(app);
        app.previous = savedTarget;
    }
}

void openSelected(AppState& app) {
    if (app.demoMode) return;
    if (app::launchSelected(app)) {
        hide(app);
        return;
    }
    OutputDebugStringA("tapir: launch failed\n");
    diagnostics::append(util::config::logPath(), "tapir: launch failed\n");
    setStatus(app, status::launchFailure());
}

void activateSelected(AppState& app, bool copyOnly) {
    if (app.pasteActive) return;
    if (app.demoMode) return;
    if (!app.appsMode) {
        runPasteFlow(app, copyOnly ? paste::Mode::CopyOnly : paste::Mode::Paste);
        return;
    }
    openSelected(app);
}

// Reads the row's visible text without touching the renderer's cached layouts.
// The returned view points into the index snapshot or clipboard history and is
// only used for the duration of one accessibility call.
std::wstring_view resultTitle(const AppState& app, std::size_t resultIndex) {
    if (resultIndex >= app.resultCount || resultIndex >= app.results.size()) return {};
    if (app.appsMode) {
        const index::App* found = app::appAtResult(app, resultIndex);
        if (found != nullptr) return found->name;
        return {};
    }
    if (app.clipboard == nullptr) return {};
    const clipboard::Entry* entry = app.clipboard->EntryAt(app.results[resultIndex].index);
    if (entry != nullptr) return entry->preview;
    return {};
}

std::wstring resultSubtitle(const AppState& app, std::size_t resultIndex) {
    if (resultIndex >= app.resultCount || resultIndex >= app.results.size()) return {};
    if (app.appsMode) {
        const index::App* found = app::appAtResult(app, resultIndex);
        return found != nullptr ? std::wstring(appSubtitle(*found)) : std::wstring{};
    }
    if (app.clipboard == nullptr) return {};
    const clipboard::Entry* entry = app.clipboard->EntryAt(app.results[resultIndex].index);
    if (entry == nullptr) return {};
    FILETIME nowFiletime{};
    GetSystemTimeAsFileTime(&nowFiletime);
    const std::uint64_t nowTicks =
        (static_cast<std::uint64_t>(nowFiletime.dwHighDateTime) << 32) |
        static_cast<std::uint64_t>(nowFiletime.dwLowDateTime);
    return clipboard::RelativeTime(entry->filetime, nowTicks);
}

bool rowVisibleInViewport(const AppState& app, std::size_t resultIndex) {
    return popup::resultRowInViewport(resultIndex, app.scrollOffset,
                                      app::visibleRowCount(app));
}

std::size_t sectionHeadersAbove(const AppState& app, std::size_t resultIndex) {
    const SectionPlan plan = planSections(app);
    const std::size_t visibleIndex = resultIndex - app.scrollOffset;
    std::size_t headers = 0;
    for (std::size_t i = 0; i < plan.count; ++i) {
        const std::size_t firstRow = plan.sections[i].firstRow;
        if (firstRow >= app.scrollOffset && firstRow - app.scrollOffset <= visibleIndex) {
            ++headers;
        }
    }
    return headers;
}

bool rowScreenRect(const AppState& app, std::size_t resultIndex, RECT* out) {
    if (out == nullptr || !rowVisibleInViewport(app, resultIndex)) return false;
    const float scale = static_cast<float>(app.dpi) / 96.0f;
    const float topDip =
        render::kSearchRowHeightDip +
        static_cast<float>(sectionHeadersAbove(app, resultIndex)) *
            render::kSectionHeaderHeightDip +
        static_cast<float>(resultIndex - app.scrollOffset) * render::kResultRowHeightDip;
    const float rightDip = static_cast<float>(popupWidths(app).listDip);
    POINT origin{0, 0};
    if (app.popup == nullptr || !ClientToScreen(app.popup, &origin)) return false;
    out->left = origin.x;
    out->top = origin.y + static_cast<LONG>(std::lround(topDip * scale));
    out->right = origin.x + static_cast<LONG>(std::lround(rightDip * scale));
    out->bottom =
        origin.y + static_cast<LONG>(std::lround((topDip + render::kResultRowHeightDip) * scale));
    return true;
}

// Moves the app selection to an arbitrary result index (used by assistive
// technology), keeping the selected row inside the scroll window.
void selectResult(AppState& app, std::size_t resultIndex) {
    if (resultIndex >= app.resultCount) return;
    const std::size_t visible = app::visibleRowCount(app);
    app.selected = resultIndex;
    if (visible > 0) {
        if (app.selected < app.scrollOffset) {
            app.scrollOffset = app.selected;
        } else if (app.selected >= app.scrollOffset + visible) {
            app.scrollOffset = app.selected - visible + 1;
        }
    }
    app.hoveredRow = -1;
    draw(app);
    notifyAccessibleSelection(app);
}

HRESULT setBstr(BSTR* out, std::wstring_view text) {
    if (out == nullptr) return E_INVALIDARG;
    *out = SysAllocStringLen(text.data(), static_cast<UINT>(text.size()));
    return *out != nullptr ? S_OK : E_OUTOFMEMORY;
}

bool isSelfChild(const VARIANT& var) noexcept {
    return var.vt == VT_I4 && var.lVal == CHILDID_SELF;
}

bool childIdFromVariant(const VARIANT& var, long* id) noexcept {
    if (id == nullptr || var.vt != VT_I4 || var.lVal <= 0) return false;
    *id = var.lVal;
    return true;
}

// Minimal MSAA provider for the custom-drawn results. The popup has no child
// HWNDs, so the client object is the list and each result index is a simple
// (one-based) child. UIA's MSAA bridge turns ROLE_SYSTEM_LIST/LISTITEM plus
// STATE_SYSTEM_SELECTED into list items with selection state.
class AccessibleRoot final
    : public Microsoft::WRL::RuntimeClass<
          Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IAccessible> {
public:
    explicit AccessibleRoot(AppState& app) noexcept : app_(app) {}

    AccessibleRoot(const AccessibleRoot&) = delete;
    AccessibleRoot& operator=(const AccessibleRoot&) = delete;

    ~AccessibleRoot() = default;

    // IDispatch (accessibility clients use IAccessible directly)
    HRESULT STDMETHODCALLTYPE GetTypeInfoCount(UINT* pctinfo) override {
        if (pctinfo == nullptr) return E_INVALIDARG;
        *pctinfo = 0;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetTypeInfo(UINT, LCID, ITypeInfo**) override {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetIDsOfNames(REFIID, LPOLESTR*, UINT, LCID, DISPID*) override {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Invoke(DISPID, REFIID, LCID, WORD, DISPPARAMS*, VARIANT*,
                                     EXCEPINFO*, UINT*) override {
        return E_NOTIMPL;
    }

    // IAccessible
    HRESULT STDMETHODCALLTYPE get_accParent(IDispatch** ppdispParent) override {
        if (ppdispParent == nullptr) return E_INVALIDARG;
        *ppdispParent = nullptr;
        return S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE get_accChildCount(long* pcountChildren) override {
        if (pcountChildren == nullptr) return E_INVALIDARG;
        *pcountChildren = childCount();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_accChild(VARIANT varChild, IDispatch** ppdispChild) override {
        if (ppdispChild == nullptr) return E_INVALIDARG;
        *ppdispChild = nullptr;
        long id = 0;
        if (!childIdFromVariant(varChild, &id) || !validChild(id)) return S_FALSE;
        // Results are simple children, not separate IDispatch objects.
        return S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE get_accName(VARIANT varChild, BSTR* pszName) override {
        if (pszName == nullptr) return E_INVALIDARG;
        *pszName = nullptr;
        if (isSelfChild(varChild)) {
            if (app_.moreMenuOpen) return setBstr(pszName, L"More actions");
            return setBstr(pszName, app_.appsMode ? L"Search results" : L"Clipboard history");
        }
        long id = 0;
        if (!childIdFromVariant(varChild, &id) || !validChild(id)) return E_INVALIDARG;
        if (app_.moreMenuOpen) {
            return setBstr(pszName, app_.moreItems[id - 1].label);
        }
        const std::wstring_view title = resultTitle(app_, static_cast<std::size_t>(id - 1));
        return setBstr(pszName, title.empty() ? std::wstring_view(L"(empty)") : title);
    }

    HRESULT STDMETHODCALLTYPE get_accValue(VARIANT, BSTR* pszValue) override {
        if (pszValue == nullptr) return E_INVALIDARG;
        return setBstr(pszValue, L"");
    }

    HRESULT STDMETHODCALLTYPE get_accDescription(VARIANT varChild,
                                                 BSTR* pszDescription) override {
        if (pszDescription == nullptr) return E_INVALIDARG;
        *pszDescription = nullptr;
        if (isSelfChild(varChild)) return setBstr(pszDescription, app_.statusText);
        long id = 0;
        if (!childIdFromVariant(varChild, &id) || !validChild(id)) return E_INVALIDARG;
        if (app_.moreMenuOpen) return setBstr(pszDescription, L"");
        return setBstr(pszDescription, resultSubtitle(app_, static_cast<std::size_t>(id - 1)));
    }

    HRESULT STDMETHODCALLTYPE get_accRole(VARIANT varChild, VARIANT* pvarRole) override {
        if (pvarRole == nullptr) return E_INVALIDARG;
        VariantInit(pvarRole);
        pvarRole->vt = VT_I4;
        if (isSelfChild(varChild)) {
            pvarRole->lVal = app_.moreMenuOpen ? ROLE_SYSTEM_MENUPOPUP : ROLE_SYSTEM_LIST;
            return S_OK;
        }
        long id = 0;
        if (!childIdFromVariant(varChild, &id) || !validChild(id)) return E_INVALIDARG;
        pvarRole->lVal = app_.moreMenuOpen ? ROLE_SYSTEM_MENUITEM : ROLE_SYSTEM_LISTITEM;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_accState(VARIANT varChild, VARIANT* pvarState) override {
        if (pvarState == nullptr) return E_INVALIDARG;
        VariantInit(pvarState);
        pvarState->vt = VT_I4;
        if (isSelfChild(varChild)) {
            pvarState->lVal = STATE_SYSTEM_FOCUSABLE |
                              (app_.focused ? STATE_SYSTEM_FOCUSED : 0);
            return S_OK;
        }
        long id = 0;
        if (!childIdFromVariant(varChild, &id) || !validChild(id)) return E_INVALIDARG;
        const std::size_t index = static_cast<std::size_t>(id - 1);
        if (app_.moreMenuOpen) {
            LONG menuState = STATE_SYSTEM_FOCUSABLE | STATE_SYSTEM_SELECTABLE;
            if (index == app_.moreSelected) {
                menuState |= STATE_SYSTEM_SELECTED;
                if (app_.focused) menuState |= STATE_SYSTEM_FOCUSED;
            }
            pvarState->lVal = menuState;
            return S_OK;
        }
        LONG state = STATE_SYSTEM_FOCUSABLE | STATE_SYSTEM_SELECTABLE;
        if (index == app_.selected) state |= STATE_SYSTEM_SELECTED;
        if (index == app_.selected && app_.focused) state |= STATE_SYSTEM_FOCUSED;
        if (!rowVisibleInViewport(app_, index)) state |= STATE_SYSTEM_INVISIBLE | STATE_SYSTEM_OFFSCREEN;
        pvarState->lVal = state;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_accHelp(VARIANT varChild, BSTR* pszHelp) override {
        if (pszHelp == nullptr) return E_INVALIDARG;
        *pszHelp = nullptr;
        if (isSelfChild(varChild)) return setBstr(pszHelp, L"");
        long id = 0;
        if (!childIdFromVariant(varChild, &id) || !validChild(id)) return E_INVALIDARG;
        if (app_.moreMenuOpen) return setBstr(pszHelp, L"");
        return setBstr(pszHelp, resultSubtitle(app_, static_cast<std::size_t>(id - 1)));
    }

    HRESULT STDMETHODCALLTYPE get_accHelpTopic(BSTR* pszHelpFile, VARIANT, long* pidTopic) override {
        if (pszHelpFile != nullptr) *pszHelpFile = nullptr;
        if (pidTopic != nullptr) *pidTopic = 0;
        return S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE get_accKeyboardShortcut(VARIANT varChild,
                                                      BSTR* pszKeyboardShortcut) override {
        if (pszKeyboardShortcut == nullptr) return E_INVALIDARG;
        *pszKeyboardShortcut = nullptr;
        if (isSelfChild(varChild)) return setBstr(pszKeyboardShortcut, L"");
        long id = 0;
        if (!childIdFromVariant(varChild, &id) || !validChild(id)) return E_INVALIDARG;
        return setBstr(pszKeyboardShortcut, L"");
    }

    HRESULT STDMETHODCALLTYPE get_accFocus(VARIANT* pvarChild) override {
        if (pvarChild == nullptr) return E_INVALIDARG;
        VariantInit(pvarChild);
        if (!app_.focused) return S_FALSE;
        pvarChild->vt = VT_I4;
        pvarChild->lVal = selectedChildId(app_);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_accSelection(VARIANT* pvarChildren) override {
        if (pvarChildren == nullptr) return E_INVALIDARG;
        VariantInit(pvarChildren);
        if (rowCount() == 0) return S_FALSE;
        const long child = selectedChildId(app_);
        if (child == CHILDID_SELF) return S_FALSE;
        pvarChildren->vt = VT_I4;
        pvarChildren->lVal = child;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_accDefaultAction(VARIANT varChild,
                                                   BSTR* pszDefaultAction) override {
        if (pszDefaultAction == nullptr) return E_INVALIDARG;
        *pszDefaultAction = nullptr;
        if (isSelfChild(varChild)) return S_FALSE;
        long id = 0;
        if (!childIdFromVariant(varChild, &id) || !validChild(id)) return E_INVALIDARG;
        if (app_.moreMenuOpen) return setBstr(pszDefaultAction, L"Invoke");
        return setBstr(pszDefaultAction, app_.appsMode ? L"Open" : L"Paste");
    }

    HRESULT STDMETHODCALLTYPE accSelect(long flagsSelect, VARIANT varChild) override {
        if (isSelfChild(varChild)) {
            if ((flagsSelect & SELFLAG_TAKEFOCUS) != 0 && app_.popup != nullptr) {
                SetFocus(app_.popup);
                return S_OK;
            }
            return S_FALSE;
        }
        long id = 0;
        if (!childIdFromVariant(varChild, &id) || !validChild(id)) return E_INVALIDARG;
        if ((flagsSelect & (SELFLAG_TAKESELECTION | SELFLAG_TAKEFOCUS)) == 0) return S_FALSE;
        if ((flagsSelect & SELFLAG_TAKEFOCUS) != 0 && app_.popup != nullptr) {
            SetFocus(app_.popup);
        }
        if (app_.moreMenuOpen) {
            app_.moreSelected = static_cast<std::size_t>(id - 1);
            notifyAccessibleEvent(app_, EVENT_OBJECT_SELECTION, id);
            return S_OK;
        }
        selectResult(app_, static_cast<std::size_t>(id - 1));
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
        RECT rect{};
        if (isSelfChild(varChild)) {
            if (app_.popup == nullptr || !GetClientRect(app_.popup, &rect)) return S_FALSE;
            POINT origin{0, 0};
            if (!ClientToScreen(app_.popup, &origin)) return S_FALSE;
            rect.left += origin.x;
            rect.right += origin.x;
            rect.top += origin.y;
            rect.bottom += origin.y;
        } else {
            long id = 0;
            if (!childIdFromVariant(varChild, &id) || !validChild(id)) return E_INVALIDARG;
            if (app_.moreMenuOpen) return S_FALSE;
            if (!rowScreenRect(app_, static_cast<std::size_t>(id - 1), &rect)) return S_FALSE;
        }
        *pxLeft = rect.left;
        *pyTop = rect.top;
        *pcxWidth = rect.right - rect.left;
        *pcyHeight = rect.bottom - rect.top;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE accNavigate(long navDir, VARIANT varStart,
                                          VARIANT* pvarEndUpAt) override {
        if (pvarEndUpAt == nullptr) return E_INVALIDARG;
        VariantInit(pvarEndUpAt);
        if (isSelfChild(varStart)) {
            if (childCount() == 0) return S_FALSE;
            if (navDir == NAVDIR_FIRSTCHILD || navDir == NAVDIR_LASTCHILD) {
                pvarEndUpAt->vt = VT_I4;
                pvarEndUpAt->lVal = navDir == NAVDIR_FIRSTCHILD ? 1 : childCount();
                return S_OK;
            }
            return S_FALSE;
        }
        long id = 0;
        if (!childIdFromVariant(varStart, &id) || !validChild(id)) return E_INVALIDARG;
        switch (navDir) {
        case NAVDIR_NEXT:
        case NAVDIR_DOWN:
            if (id < childCount()) {
                pvarEndUpAt->vt = VT_I4;
                pvarEndUpAt->lVal = id + 1;
                return S_OK;
            }
            return S_FALSE;
        case NAVDIR_PREVIOUS:
        case NAVDIR_UP:
            if (id > 1) {
                pvarEndUpAt->vt = VT_I4;
                pvarEndUpAt->lVal = id - 1;
                return S_OK;
            }
            return S_FALSE;
        default:
            return S_FALSE;
        }
    }

    HRESULT STDMETHODCALLTYPE accHitTest(long xLeft, long yTop, VARIANT* pvarChild) override {
        if (pvarChild == nullptr) return E_INVALIDARG;
        VariantInit(pvarChild);
        if (app_.popup == nullptr) return S_FALSE;
        POINT point{xLeft, yTop};
        if (!ScreenToClient(app_.popup, &point)) return S_FALSE;
        const int row = rowAtPoint(app_, point.x, point.y);
        pvarChild->vt = VT_I4;
        pvarChild->lVal = row >= 0
                              ? static_cast<long>(app_.scrollOffset +
                                                  static_cast<std::size_t>(row) + 1)
                              : CHILDID_SELF;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE accDoDefaultAction(VARIANT varChild) override {
        long id = 0;
        if (!childIdFromVariant(varChild, &id) || !validChild(id)) return E_INVALIDARG;
        // Menu items are invoked through the keyboard or the mouse handler, not
        // through the list's default action; the list action would launch the
        // selected app behind the open menu.
        if (app_.moreMenuOpen) return S_FALSE;
        selectResult(app_, static_cast<std::size_t>(id - 1));
        activateSelected(app_, false);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE put_accName(VARIANT, BSTR) override {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE put_accValue(VARIANT, BSTR) override {
        return E_NOTIMPL;
    }

private:
    std::size_t rowCount() const noexcept {
        if (!app_.visible) return 0;
        // While the menu owns the client object, its filtered actions are the
        // rows; the result list is not reachable until it closes.
        if (app_.moreMenuOpen) return app_.moreCount;
        return popup::accessibleRowCount(
            popup::listVisible(app_.settings.window.compact, app_.appsMode,
                               app_.text.value()),
            app_.moreMenuOpen, app_.resultCount);
    }

    long childCount() const noexcept { return static_cast<long>(rowCount()); }

    bool validChild(long id) const noexcept {
        return id > 0 && static_cast<std::size_t>(id) <= rowCount();
    }

    AppState& app_;
};

// The MSAA client object is created on the first WM_GETOBJECT and kept alive
// for the rest of the process. It reads live state on every call, so it never
// needs rebuilding, and holding a reference here keeps it valid while a client
// marshals the interface into another process.
Microsoft::WRL::ComPtr<AccessibleRoot> g_accessibleRoot;

LRESULT accessibilityObject(AppState& app, WPARAM wParam) {
    if (!g_accessibleRoot) {
        g_accessibleRoot = Microsoft::WRL::Make<AccessibleRoot>(app);
        if (!g_accessibleRoot) return 0;
    }
    return LresultFromObject(IID_IAccessible, wParam, g_accessibleRoot.Get());
}

void togglePinSelected(AppState& app) {
    // Demo mode owns an in-memory history, so pinning there is safe and lets the
    // demo surface show the pin marker; nothing is written to disk.
    if (app.clipboard == nullptr || app.selected >= app.resultCount) return;
    const std::size_t index = app.results[app.selected].index;
    const clipboard::Entry* entry = app.clipboard->EntryAt(index);
    if (entry != nullptr && app.clipboard->SetPinned(index, !entry->pinned)) {
        markHistoryChanged(app);
    }
}

void deleteSelected(AppState& app) {
    if (app.demoMode) return;
    if (app.clipboard == nullptr || app.selected >= app.resultCount) return;
    if (app.clipboard->Remove(app.results[app.selected].index)) markHistoryChanged(app);
}

void closeMoreMenu(AppState& app) {
    const bool wasOpen = app.moreMenuOpen;
    // Raise the end event before the state flips: an in-process consumer
    // resolves the source while the menu is still committed, so it sees
    // ROLE_SYSTEM_MENUPOPUP. An out-of-process client may resolve it later and
    // see the result list instead; that is acceptable and #48 documents it.
    if (wasOpen) notifyAccessibleEvent(app, EVENT_SYSTEM_MENUPOPUPEND, CHILDID_SELF);
    app.moreMenuOpen = false;
    app.moreCount = 0;
    if (wasOpen) notifyStructureChanged(app);
}

void executeMoreAction(HWND hwnd, AppState& app, popup::MoreAction action) {
    closeMoreMenu(app);
    if (app.demoMode) {
        onContentChanged(app);
        return;
    }
    const index::App* selected = app.appsMode ? app::appAtResult(app, app.selected) : nullptr;
    switch (action) {
    case popup::MoreAction::Open:
        openSelected(app);
        break;
    case popup::MoreAction::RunAsAdmin:
        if (selected != nullptr) {
            SHELLEXECUTEINFOW info{};
            info.cbSize = sizeof(info);
            info.lpVerb = L"runas";
            info.lpFile = selected->target.c_str();
            info.nShow = SW_SHOWNORMAL;
            if (ShellExecuteExW(&info) != FALSE) {
                hide(app);
            } else {
                // Elevation can be refused (UAC cancelled, policy) and the log
                // line alone would leave the popup looking inert.
                diagnostics::append(util::config::logPath(),
                                    "tapir: launch failed - run as administrator refused\n");
                setStatus(app, status::launchFailure());
            }
        }
        break;
    case popup::MoreAction::OpenFileLocation:
        if (selected != nullptr) {
            const std::wstring params = L"/select,\"" + selected->target + L"\"";
            const auto result = ShellExecuteW(nullptr, L"open", L"explorer.exe",
                                              params.c_str(), nullptr, SW_SHOWNORMAL);
            if (reinterpret_cast<std::intptr_t>(result) > 32) {
                hide(app);
            } else {
                diagnostics::append(util::config::logPath(),
                                    "tapir: launch failed - explorer did not open the folder\n");
                setStatus(app, status::launchFailure());
            }
        }
        break;
    case popup::MoreAction::CopyPath:
        if (selected != nullptr) copyToClipboard(hwnd, selected->target);
        break;
    case popup::MoreAction::Paste:
        activateSelected(app, false);
        break;
    case popup::MoreAction::CopyOnly:
        activateSelected(app, true);
        break;
    case popup::MoreAction::TogglePin:
        togglePinSelected(app);
        break;
    case popup::MoreAction::DeleteItem:
        deleteSelected(app);
        break;
    }
}

bool handleMoreMenu(HWND hwnd, AppState& app, WPARAM key) {
    if (!app.moreMenuOpen) return false;
    switch (key) {
    case VK_UP:
        if (app.moreCount > 0) {
            app.moreSelected = (app.moreSelected + app.moreCount - 1) % app.moreCount;
        }
        return true;
    case VK_DOWN:
        if (app.moreCount > 0) {
            app.moreSelected = (app.moreSelected + 1) % app.moreCount;
        }
        return true;
    case VK_PRIOR:
    case VK_NEXT: {
        const std::int64_t delta = key == VK_PRIOR ? -4 : 4;
        const std::int64_t next = static_cast<std::int64_t>(app.moreSelected) + delta;
        app.moreSelected = app.moreCount > 0
            ? static_cast<std::size_t>(std::clamp<std::int64_t>(
                  next, 0, static_cast<std::int64_t>(app.moreCount) - 1))
            : 0;
        return true;
    }
    case VK_BACK:
        if (!app.moreFilter.empty()) app.moreFilter.pop_back();
        return true;
    case VK_RETURN:
        if (app.moreCount > 0) {
            executeMoreAction(hwnd, app, app.moreItems[app.moreSelected].action);
        }
        return true;
    case VK_DELETE:
    case VK_LEFT:
    case VK_RIGHT:
    case VK_HOME:
    case VK_END:
    case 'A':
    case 'C':
    case 'X':
    case 'V':
    case 'P':
        return true;
    default:
        return false;
    }
}

bool handleEditing(HWND hwnd, AppState& app, UINT message, WPARAM wParam) {
    if (message == WM_CHAR) {
        const wchar_t ch = static_cast<wchar_t>(wParam);
        if (ch >= 0x20 && ch != 0x7F) {
            // Typing is a new attempt: the previous failure sentence stops being
            // true. Enter and Tab are handled below this branch, so the keystroke
            // that *causes* a failure never clears the message it produces.
            clearStatus(app);
            if (app.moreMenuOpen) app.moreFilter.push_back(ch);
            else app.text.insert(std::wstring_view(&ch, 1));
        }
        return true;
    }
    if (message != WM_KEYDOWN) return false;

    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    if (handleMoreMenu(hwnd, app, wParam)) return true;
    switch (wParam) {
    case VK_BACK:
        app.text.backspace();
        break;
    case VK_DELETE:
        if (app.appsMode) {
            app.text.deleteForward();
        } else if (ctrl && shift) {
            if (!app.demoMode && app.clipboard != nullptr && app.clipboard->ClearUnpinned()) {
                markHistoryChanged(app);
            }
        } else {
            deleteSelected(app);
        }
        break;
    case VK_LEFT:
        if (ctrl) app.text.moveWordLeft(shift);
        else app.text.moveLeft(shift);
        break;
    case VK_RIGHT:
        if (!ctrl && !shift && popup::tryAcceptGhost(app.text, app::ghostTitle(app))) break;
        if (ctrl) app.text.moveWordRight(shift);
        else app.text.moveRight(shift);
        break;
    case VK_HOME:
        app.text.moveHome(shift);
        break;
    case VK_END:
        app.text.moveEnd(shift);
        break;
    case 'A':
        if (ctrl) app.text.selectAll();
        else return false;
        break;
    case 'K':
        if (!ctrl) return false;
        if (app.moreMenuOpen) {
            closeMoreMenu(app);
        } else {
            openMoreMenu(app);
        }
        break;
    case 'P':
        if (!ctrl || app.appsMode) return false;
        togglePinSelected(app);
        break;
    case 'C':
        if (ctrl) copyToClipboard(hwnd, app.text.selectedText());
        else return false;
        break;
    case 'X':
        if (ctrl) {
            copyToClipboard(hwnd, app.text.selectedText());
            app.text.replace(L"");
        } else return false;
        break;
    case 'V':
        if (ctrl) app.text.replace(pasteFromClipboard(hwnd));
        else return false;
        break;
    case VK_TAB:
        closeMoreMenu(app);
        clearStatus(app);
        app.appsMode = !app.appsMode;
        app.text.clear();
        break;
    case VK_RETURN:
        switch (popup::enterAction(app.appsMode, shift)) {
        case popup::EnterAction::None:
            break;
        case popup::EnterAction::Launch:
            openSelected(app);
            break;
        case popup::EnterAction::Paste:
            activateSelected(app, false);
            break;
        case popup::EnterAction::CopyOnly:
            activateSelected(app, true);
            break;
        }
        break;
    case VK_UP:
        moveSelectionWithSlide(app, -1);
        break;
    case VK_DOWN:
        moveSelectionWithSlide(app, 1);
        break;
    case VK_PRIOR:
        moveSelectionWithSlide(app, -static_cast<int>(app::visibleRowCount(app)));
        break;
    case VK_NEXT:
        moveSelectionWithSlide(app, static_cast<int>(app::visibleRowCount(app)));
        break;
    default:
        return false;
    }
    return true;
}

LRESULT CALLBACK wndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    AppState* app = stateFromHwnd(hwnd);

    // TaskbarCreated arrives as a registered message, so it cannot be a case
    // label. Explorer's restart drops both the shell:AppsFolder registration and
    // the tray icon: re-register and put the icon back.
    if (app != nullptr && app->taskbarCreatedMessage != 0 &&
        message == app->taskbarCreatedMessage) {
        if (!app->demoMode) {
            tapir::util::unregisterAppsFolderNotifications(app->appsFolderNotifyId);
            app->appsFolderNotifyId = tapir::util::registerAppsFolderNotifications(
                hwnd, tapir::kAppsFolderChangedMessage);
            const HICON icon =
                LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(kIconResourceId));
            if (!tray::create(hwnd, icon)) {
                diagnostics::append(util::config::logPath(),
                                    "tray icon registration failed after explorer restart");
            }
        }
        return 0;
    }

    switch (message) {
    case WM_CREATE: {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        app = stateFromHwnd(hwnd);
        if (app) app->popup = hwnd;
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_GETOBJECT:
        // The popup has no child HWNDs. Expose its custom-drawn result list as
        // an MSAA client object; UIA bridges MSAA into its own tree.
        if (app != nullptr && static_cast<LONG>(lParam) == OBJID_CLIENT) {
            return accessibilityObject(*app, wParam);
        }
        break;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(hwnd, &ps);
        if (app) draw(*app);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_HOTKEY:
        if (app) toggle(*app);
        return 0;
    case WM_KEYDOWN:
        if (app) snapActive(*app);
        // Any key except the one that runs an action is a new attempt, so a
        // failure sentence only lives until the user does something else.
        if (app && wParam != VK_RETURN) clearStatus(*app);
        if (wParam == VK_ESCAPE) {
            if (app && app->moreMenuOpen) {
                closeMoreMenu(*app);
                onContentChanged(*app);
            } else if (app && !app->text.value().empty()) {
                app->text.clear();
                onContentChanged(*app);
            } else if (app) {
                hide(*app);
            }
            return 0;
        }
        if (app && handleEditing(hwnd, *app, message, wParam)) {
            onContentChanged(*app);
            return 0;
        }
        break;
    case WM_CHAR:
        if (app) app->probe.begin(static_cast<unsigned>(app->text.value().size()));
        if (app) snapActive(*app);
        if (app && handleEditing(hwnd, *app, message, wParam)) {
            onContentChanged(*app);
            if (app) app->probe.endKeystroke();
            return 0;
        }
        if (app) app->probe.endKeystroke();
        break;
    case WM_MOUSEMOVE: {
        if (app) {
            const int row = rowAtPoint(*app, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            if (row != app->hoveredRow) {
                app->hoveredRow = row;
                draw(*app);
            }
        }
        return 0;
    }
    case WM_LBUTTONDOWN: {
        if (app) {
            const float scale = static_cast<float>(app->dpi) / 96.0f;
            const float xDip = static_cast<float>(GET_X_LPARAM(lParam)) / scale;
            const float yDip = static_cast<float>(GET_Y_LPARAM(lParam)) / scale;
            if (app->moreMenuOpen) {
                const details_layout::Widths widths = popupWidths(*app);
                const int menuRow = popup::moreMenuRowAtPoint(
                    xDip, yDip, static_cast<float>(widths.listDip), app->moreCount,
                    render::kSearchRowHeightDip, render::kMoreMenuRowHeightDip);
                if (menuRow >= 0) {
                    app->moreSelected = static_cast<std::size_t>(menuRow);
                    draw(*app);
                    executeMoreAction(hwnd, *app, app->moreItems[app->moreSelected].action);
                    return 0;
                }
            }
            const int row = rowAtPoint(*app, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            if (row >= 0) {
                const std::size_t before = app->selected - app->scrollOffset;
                const std::size_t beforeSelected = app->selected;
                app->selected = app->scrollOffset + static_cast<std::size_t>(row);
                draw(*app);
                if (app->selected != beforeSelected) notifyAccessibleSelection(*app);
                beginSelectionSlide(*app, before, static_cast<std::size_t>(row));
                activateSelected(*app, false);
            } else {
                SetFocus(hwnd);
            }
        }
        return 0;
    }
    case WM_MOUSEWHEEL:
        if (app) {
            const int notches = -GET_WHEEL_DELTA_WPARAM(wParam) / WHEEL_DELTA;
            const details_layout::Widths widths = popupWidths(*app);
            RECT rect{};
            const bool overPane = widths.paneDip > 0 && GetWindowRect(hwnd, &rect) &&
                (GET_X_LPARAM(lParam) - rect.left) * 96 >=
                    widths.listDip * static_cast<int>(app->dpi);
            if (overPane) {
                const float next = app->detailsScrollDip +
                    static_cast<float>(notches) * 48.0f;
                app->detailsScrollDip = std::max(0.0f, next);
                draw(*app);
            } else {
                const std::size_t beforeScroll = app->scrollOffset;
                app::scrollResults(*app, notches);
                if (app->scrollOffset != beforeScroll) notifyStructureChanged(*app);
                onContentChanged(*app);
            }
        }
        return 0;
    case WM_TIMER:
        if (app && wParam == kShowTimerId) tickShow(*app);
        else if (app && wParam == kSelectionTimerId) tickSelection(*app);
        else if (app && wParam == kCompactTimerId) tickCompact(*app);
        else if (app && wParam == kReloadTimerId) {
            KillTimer(hwnd, kReloadTimerId);
            if (app->selfWritePending) {
                app->selfWritePending = false;
                return 0;
            }
            reloadSettings(*app);
        }
        else if (app && wParam == kHistorySaveTimerId) {
            app->historySaveTimerActive = false;
            flushHistory(*app);
        }
        else if (app && wParam == kIndexRebuildTimerId) {
            KillTimer(hwnd, kIndexRebuildTimerId);
            app->indexRebuildTimerActive = false;
            app->appsFolderBurstActive = false;
            if (!app->demoMode && app->appIndex != nullptr) {
                app->appIndex->Refresh(app->settings, app->popup, kIndexReadyMessage);
            }
        }
        return 0;
    case kSettingsChangedMessage:
        if (app && !app->demoMode && app->popup != nullptr) {
            KillTimer(hwnd, kReloadTimerId);
            SetTimer(hwnd, kReloadTimerId, kReloadDebounceMs, nullptr);
        }
        return 0;
    case kStartMenuChangedMessage:
        if (app && !app->demoMode && app->popup != nullptr) {
            scheduleIndexRebuild(*app, tapir::indexwatch::kIndexRebuildDebounceMs);
        }
        return 0;
    case kAppsFolderChangedMessage:
        // Every notification means "shell:AppsFolder is dirty"; the PIDLs are
        // ignored and the project already has a full rebuild that coalesces.
        if (app && !app->demoMode && app->popup != nullptr) {
            tapir::util::acknowledgeAppsFolderChange(wParam, lParam);
            scheduleAppsFolderRebuild(*app);
        }
        return 0;
    case kIndexReadyMessage:
        if (app) {
            app->probeIndexReady = true;
            onContentChanged(*app);
        }
        return 0;
    case tray::kNotifyMessage:
        if (app && !app->demoMode) {
            const tray::Event event = tray::handleNotify(wParam, lParam);
            if (event == tray::Event::LeftClick) {
                if (app->visible) {
                    hide(*app);
                } else if (GetTickCount64() - app->deactivationTick >= 300) {
                    show(*app);
                }
                app->deactivationTick = 0;
            }
        }
        return 0;
    case tray::kCommandMessage:
        if (app && !app->demoMode) {
            switch (static_cast<tray::Command>(wParam)) {
            case tray::Command::Animations: {
                const bool next = !app->settings.general.animations;
                const std::array<config_writer::Value, 1> values{{
                    {"general.animations", next ? "true" : "false"}}};
                commitConfig(*app, values);
                break;
            }
            case tray::Command::Settings: {
                g_settingsOwner = app;
                settings::Counts counts;
                if (app->appIndex != nullptr) {
                    if (const auto snapshot = app->appIndex->Current()) {
                        counts.indexedApps = snapshot->apps.size();
                    }
                }
                if (app->clipboard != nullptr) {
                    counts.clipboardEntries = app->clipboard->Count();
                }
                settings::open(app->popup, app->settings, counts, &onSettingsDone);
                break;
            }
            case tray::Command::RefreshIndex:
                if (app->appIndex != nullptr) {
                    diagnostics::append(util::config::logPath(),
                                        "tray: app index refresh requested\n");
                    app->appIndex->Refresh(app->settings, app->popup, kIndexReadyMessage,
                                           true);
                }
                break;
            case tray::Command::OpenConfigFolder:
                openConfigTarget(util::config::OpenTarget::ConfigDirectory);
                break;
            case tray::Command::OpenConfigFile:
                openConfigTarget(util::config::OpenTarget::ConfigFile);
                break;
            case tray::Command::OpenLogFile:
                openConfigTarget(util::config::OpenTarget::LogFile);
                break;
            case tray::Command::Restart:
                app->restartRequested = true;
                PostQuitMessage(0);
                break;
            case tray::Command::Quit:
                PostQuitMessage(0);
                break;
            }
        }
        return 0;
    case WM_CLIPBOARDUPDATE:
        if (app != nullptr && !app->demoMode && app->clipboard != nullptr &&
            clipboard::CaptureUpdate(app->settings.history, *app->clipboard)) {
            markHistoryChanged(*app);
            if (app->visible && !app->appsMode) onContentChanged(*app);
        }
        return 0;
    case WM_SETTINGCHANGE:
        if (app && !motionAllowed(*app)) {
            snapSelection(*app);
            snapCompact(*app);
        }
        return 0;
    case WM_SETFOCUS:
        if (app) {
            app->focused = true;
            draw(*app);
            notifyAccessibleFocus(*app);
        }
        return 0;
    case WM_KILLFOCUS:
        if (app) { app->focused = false; draw(*app); }
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(wParam) == WA_INACTIVE) {
            if (app && !app->demoMode) {
                if (app->visible && cursorOverTaskbar()) {
                    app->deactivationTick = GetTickCount64();
                }
                hide(*app);
            }
        }
        return 0;
    case WM_DISPLAYCHANGE:
        refreshMonitors();
        if (app && app->visible) {
            reposition(*app, desiredHeightDip(*app));
            refreshSize(*app);
        }
        return 0;
    case WM_DPICHANGED: {
        const unsigned dpi = static_cast<unsigned>(LOWORD(wParam));
        if (app) {
            // A scale change does not necessarily send WM_DISPLAYCHANGE, so the
            // cached monitor DPIs must be refreshed before placement uses them.
            refreshMonitors();
            const auto* suggested = reinterpret_cast<const RECT*>(lParam);
            if (suggested != nullptr) {
                const POINT point{suggested->left, suggested->top};
                overrideDpi(MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST), dpi);
            }
            app->dpi = dpi;
            reposition(*app, desiredHeightDip(*app));
            RECT rect{};
            if (GetWindowRect(hwnd, &rect)) app->showFinalPos = {rect.left, rect.top};
            refreshSize(*app);
        }
        return 0;
    }
    case WM_SIZE:
        if (app && app->gfx != nullptr) refreshSize(*app, !app->compactTimerActive);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    case icons::kIconReadyMessage:
        // A background worker finished shell icon extraction; convert and
        // cache the HBITMAPs on the UI thread, then repaint the rows.
        if (app && app->gfx && app->gfx->iconLoader) {
            app->gfx->iconLoader->DrainReady();
            draw(*app);
        }
        return 0;
    case kProfileMessage: {
        if (app == nullptr) return 0;
        // All file I/O stays in this handler, outside the WM_CHAR timed path.
        if (wParam == 1) {
            app->probe.enable(true);
            app->probe.reset();
            return 0;
        }
        if (wParam == 4) {
            app->probe.reset();
            return 0;
        }
        const std::filesystem::path out = probeOutputPath();
        if (out.empty()) return 0;
        if (wParam == 2) {
            std::ofstream dump(out, std::ios::binary | std::ios::trunc);
            if (dump) {
                dump << "queryLen\tpublishedQueryLen\tentries\tresults\tioCalls"
                        "\tinputUs\tmatchDoneUs\tsortDoneUs\tuiDoneUs\tvalid\n";
                for (const auto& sample : app->probe.samples) {
                    if (!sample.valid) continue;
                    dump << sample.queryLen << '\t' << sample.publishedQueryLen << '\t'
                         << sample.entries << '\t' << sample.results << '\t'
                         << sample.ioCalls << '\t' << sample.inputUs << '\t'
                         << sample.matchDoneUs << '\t' << sample.sortDoneUs << '\t'
                         << sample.uiDoneUs << '\t' << 1 << '\n';
                }
            }
            app->probe.enable(false);
            return 0;
        }
        if (wParam == 3) {
            const std::filesystem::path status(out.wstring() + L".status");
            std::ofstream dump(status, std::ios::binary | std::ios::trunc);
            if (dump) {
                dump << "indexReady=" << (app->probeIndexReady ? 1 : 0) << '\n'
                     << "indexEntries="
                     << (app->snapshot != nullptr ? app->snapshot->entries.size() : 0)
                     << '\n'
                     << "results=" << app->resultCount << '\n'
                     << "publishedQueryLen=" << app->text.value().size() << '\n'
                     << "ioCalls=" << g_probeIoCalls.load(std::memory_order_relaxed)
                     << '\n';
            }
            return 0;
        }
        return 0;
    }
    default:
        break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

} // namespace

bool create(AppState& app, unsigned dpi) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = wndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
        wc.hIcon = LoadIconW(GetModuleHandleW(nullptr),
                             MAKEINTRESOURCEW(kIconResourceId));
        wc.lpszClassName = kAppName.data();
        wc.hbrBackground = nullptr;
        if (RegisterClassW(&wc) == 0) return false;
        registered = true;
    }

    refreshMonitors();
    POINT cursor{};
    GetCursorPos(&cursor);
    const HMONITOR cursorMonitor = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
    UINT cursorDpiX = 0;
    UINT cursorDpiY = 0;
    if (SUCCEEDED(GetDpiForMonitor(cursorMonitor, MDT_EFFECTIVE_DPI, &cursorDpiX, &cursorDpiY)) &&
        cursorDpiX != 0) {
        app.dpi = static_cast<unsigned>(cursorDpiX);
    } else {
        app.dpi = dpi;
    }

    app.popup = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOREDIRECTIONBITMAP,
        kAppName.data(), kAppName.data(),
        WS_POPUP,
        CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
        nullptr, nullptr, GetModuleHandleW(nullptr), &app);
    if (app.popup == nullptr) return false;
    if (!app.demoMode) ::AddClipboardFormatListener(app.popup);

    reposition(app, maxHeightDip(app));
    RECT rect{};
    GetWindowRect(app.popup, &rect);
    app.gfx = gfx::create(app.popup, app.dpi, rect.right - rect.left, rect.bottom - rect.top,
                          app.settings);
    if (!app.demoMode) {
        const HICON icon = LoadIconW(GetModuleHandleW(nullptr),
                                     MAKEINTRESOURCEW(kIconResourceId));
        if (!tray::create(app.popup, icon)) {
            diagnostics::append(util::config::logPath(), "tray icon registration failed");
        }
        tray::setAnimationsChecked(app.settings.general.animations);
        // The registration is brokered by the shell process, so Explorer's
        // restart drops it; the TaskbarCreated handler re-registers.
        app.taskbarCreatedMessage = RegisterWindowMessageW(L"TaskbarCreated");
        app.appsFolderNotifyId = tapir::util::registerAppsFolderNotifications(
            app.popup, tapir::kAppsFolderChangedMessage);
    }
    ShowWindow(app.popup, SW_HIDE);
    return true;
}

void destroy(AppState& app) {
    flushHistory(app);
    stopShowTimer(app);
    stopCompactTimer(app);
    app.showAnimation.reset();
    app.compactAnimation.reset();
    settings::close();
    if (!app.demoMode) {
        tapir::util::unregisterAppsFolderNotifications(app.appsFolderNotifyId);
        app.appsFolderNotifyId = 0;
        tray::destroy();
    }
    // Drop the provider's own reference. Clients that still hold a marshaled
    // reference keep it alive until they release it.
    if (g_accessibleRoot != nullptr) {
        g_accessibleRoot.Reset();
    }
    if (app.popup != nullptr) {
        KillTimer(app.popup, kIndexRebuildTimerId);
        if (!app.demoMode) ::RemoveClipboardFormatListener(app.popup);
        if (app.startMenuWatcher != nullptr) {
            app.startMenuWatcher->stop();
            app.startMenuWatcher.reset();
        }
        DestroyWindow(app.popup);
        app.popup = nullptr;
    }
    app.visible = false;
}

void show(AppState& app) {
    if (app.popup == nullptr || app.visible) return;
    app.previous = GetForegroundWindow();
    stopCompactTimer(app);
    app.compactAnimation.reset();
    app::refreshResults(app);
    syncDpiToMonitor(app);
    reposition(app, desiredHeightDip(app));
    RECT rect{};
    if (GetWindowRect(app.popup, &rect)) app.showFinalPos = {rect.left, rect.top};
    if (app.gfx != nullptr && motionAllowed(app)) {
        const std::int64_t now = static_cast<std::int64_t>(GetTickCount64());
        app.showAnimation.reset();
        app.showAnimation.start(now, anim::kShowMs);
        setWindowTop(app, app.showFinalPos.y +
                              static_cast<int>(showOffsetPx(app, 0.0f)));
        if (SetTimer(app.popup, kShowTimerId, kFrameIntervalMs, nullptr) != 0) {
            app.showTimerActive = true;
        } else {
            app.showAnimation.snap();
            setWindowTop(app, app.showFinalPos.y);
        }
    }
    draw(app);
    SetWindowPos(app.popup, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    ShowWindow(app.popup, SW_SHOWNOACTIVATE);
    SetForegroundWindow(app.popup);
    app.focused = true;
    draw(app);
    app.visible = true;

    // Prefetch icons for the visible rows before the show animation completes.
    // The worker runs off the UI thread; the top row gets the letter tile until
    // its HBITMAP lands via kIconReadyMessage. No per-row deadline beyond the
    // top row is enforced — rows 2..k arrive as the worker finishes them.
    if (app.appsMode && app.gfx != nullptr && app.gfx->iconLoader &&
        app.snapshot != nullptr) {
        const std::size_t k = app::visibleRowCount(app);
        std::vector<std::wstring> keys;
        keys.reserve(k);
        for (std::size_t i = 0; i < k; ++i) {
            const index::App* found = app::appAtResult(app, i);
            if (found == nullptr) continue;
            if (found->iconKey.empty()) continue;
            keys.push_back(found->iconKey);
        }
        app.gfx->iconLoader->PrimeKeys(std::move(keys), app.dpi);
    }
    if (app.gfx != nullptr) gfx::setVisualState(*app.gfx, 1.0f, 0.0f);
    notifyAccessibleEvent(app, EVENT_OBJECT_SHOW, CHILDID_SELF);
    notifyStructureChanged(app);
    notifyAccessibleFocus(app);

    // Packaged (MSIX) installs are not reliably reported by shell notifications
    // (docs/research/appsfolder-notifications.md section 5), so the index can go
    // stale without any trigger. Refresh after the first frame is up: the cached
    // snapshot already drew, and kIndexReadyMessage repaints when the build lands.
    // Packaged (MSIX) installs are not reliably reported by shell notifications
    // (docs/research/appsfolder-notifications.md section 5), so the index can go
    // stale without any trigger. Refresh after the first frame is up: the cached
    // snapshot already drew, and kIndexReadyMessage repaints when the build lands.
    if (!app.demoMode && app.appIndex != nullptr && !app.indexRebuildTimerActive) {
        const auto age = app.appIndex->SnapshotAge();
        const std::uint64_t ageSeconds =
            age.has_value()
                ? static_cast<std::uint64_t>(
                      std::chrono::duration_cast<std::chrono::seconds>(*age).count())
                : UINT64_MAX;
        if (tapir::indexwatch::snapshotIsStale(ageSeconds)) {
            app.appIndex->Refresh(app.settings, app.popup, kIndexReadyMessage);
        }
    }
}

void hide(AppState& app) {
    if (app.popup == nullptr || !app.visible) return;
    clearStatus(app);
    closeMoreMenu(app);
    stopSelectionTimer(app);
    app.selectionAnimation.reset();
    stopShowTimer(app);
    app.showAnimation.snap();
    setWindowTop(app, app.showFinalPos.y);
    stopCompactTimer(app);
    app.compactAnimation.reset();
    if (app.gfx != nullptr) gfx::setVisualState(*app.gfx, 1.0f, 0.0f);
    if (app.gfx != nullptr) gfx::trim(*app.gfx);
    ShowWindow(app.popup, SW_HIDE);
    // No EmptyWorkingSet here. It cannot lower private commit, and it only
    // evicts shareable image pages that the next show pays to fault back in;
    // the popup's real cost is private memory (#61).
    app.focused = false;
    notifyAccessibleEvent(app, EVENT_OBJECT_HIDE, CHILDID_SELF);
    app.visible = false;
}

void toggle(AppState& app) {
    if (app.visible) hide(app);
    else show(app);
}

} // namespace tapir::window