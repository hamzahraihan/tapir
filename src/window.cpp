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
#include "util/monitor_policy.h"
#include "util/placement.h"
#include "util/shell_notify.h"
#include "util/startup.h"

#include <oleacc.h>
#include <ole2.h>
#include <uiautomationcore.h>
#include <uiautomationclient.h>
#include <uiautomationcoreapi.h>
#include <wrl/client.h>
#include <wrl/implements.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shellscalingapi.h>
#include <uxtheme.h>
#include <windowsx.h>
#include <imm.h> // AE5: composition-state probe (ImmGetContext)

#include <algorithm>
#include <array>
#include <bit>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cwctype>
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
using tapir::kStartMenuChangedMessage;

bool motionAllowed(const AppState& app) noexcept;
void snapShow(AppState& app);
// AH16: monitor work-area width in DIP (0 = unbounded/no live window),
// defined with the height twin below; popupWidths clamps the list+pane to it.
int monitorWorkWidthDip(const AppState& app) noexcept;

// Accessibility node kinds and the focus-model switch (uia-search-menu.md §4-§7).
// Declared before the event helpers so they can name nodes; the concrete
// AccessibleNode class is defined further down, after the layout helpers it
// reuses.
enum class Node { Root = 0, Search = 1, Results = 2, Row = 3, Menu = 4, MenuItem = 5, Details = 6, Status = 7 };

// Root child slots: 1 = Search, 2 = Results (list) or Menu.
constexpr long kRootChildSearch = 1;
constexpr long kRootChildSecond = 2;

struct FocusTarget {
    Node kind = Node::Search;
    std::size_t index = 0;
};

// Option A: the Edit owns UIA focus in every state (uia-search-menu.md §7).
// Switching to option B is a one-line change here: return the highlighted
// Row/MenuItem instead of Search.
FocusTarget uiaFocusTarget(const AppState& app) noexcept {
    (void)app;
    return {Node::Search, 0};
}

// Demo-only probe triggers (tools/probe-uia.ps1). They open and close the
// transient More menu by message so UIA verification does not need to
// simulate Ctrl+K through the keyboard hook. Guarded by demoMode in wndProc.
constexpr UINT kProbeMenuOpenMessage = WM_APP + 41;
constexpr UINT kProbeMenuCloseMessage = WM_APP + 42;

AppState* stateFromHwnd(HWND hwnd) {
    return reinterpret_cast<AppState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
}

std::wstring_view appSubtitle(const index::App& app) noexcept {
    return popup::appKindLabel(app.aumid.find(L'!') != std::wstring::npos,
                               !app.aumid.empty(), app.shortLabel);
}

void notifyAccessibleEvent(AppState& app, DWORD event, long childId) noexcept {
    if (!app.visible || app.popup == nullptr) return;
    ::NotifyWinEvent(event, app.popup, OBJID_CLIENT, childId);
}

// Result-set changes. `EVENT_OBJECT_REORDER` has no UIA equivalent, so a
// CREATE and a SHOW ride alongside it: the proxy maps both to StructureChanged
// on the element, and a client holding a stale row element re-queries cleanly
// (uia-search-menu.md §6, §9.4).
void notifyStructureChanged(AppState& app) noexcept {
    if (app.moreMenuOpen) {
        notifyAccessibleEvent(app, EVENT_OBJECT_REORDER, 2);
        notifyAccessibleEvent(app, EVENT_OBJECT_CREATE, 2);
        notifyAccessibleEvent(app, EVENT_OBJECT_SHOW, 2);
        return;
    }
    const long slot = 2;
    notifyAccessibleEvent(app, EVENT_OBJECT_REORDER, slot);
    notifyAccessibleEvent(app, EVENT_OBJECT_CREATE, slot);
    notifyAccessibleEvent(app, EVENT_OBJECT_SHOW, slot);
}

// Option A: the Edit owns UIA focus in every state, so FOCUS events target
// root child 1 (the search node), never a row (uia-search-menu.md §6-§7).
void notifyAccessibleFocus(AppState& app) noexcept {
    notifyAccessibleEvent(app, EVENT_OBJECT_FOCUS, 1);
}

// Selection events reach nested elements (rows / menu items) that are not
// direct children of the client object, so NotifyWinEvent's child id cannot
// name them. Raise UIA's SelectionItem_ElementSelected on the concrete
// provider instead; the proxy dedupes it with the MSAA event. Implemented
// after AccessibleNode is declared below.
void notifySelectionEvent(AppState& app, Node kind, std::size_t index) noexcept;

// Z1: raise UIA property-changed for the status sentence (Search HelpText
// fold + Root description) from setStatus/clearStatus. Implemented after
// AccessibleNode is declared below; declaration here for the early calls.
void notifyStatusChanged(AppState& app) noexcept;

void notifyAccessibleSelection(AppState& app, bool keyboardDriven = false) noexcept {
    if (app.moreMenuOpen) {
        if (app.moreSelected < app.moreCount) {
            notifySelectionEvent(app, Node::MenuItem, app.moreSelected);
        }
        return;
    }
    const std::size_t visible = app::visibleRowCount(app);
    // AC9a: keyboard-driven moves announce even offscreen (the row name
    // carries the "(offscreen)" marker via announcedRowName); wheel-view
    // scrolls and re-ranks stay gated on the row being in the viewport,
    // so view churn never raises selection announcements.
    if (app.selected >= app.resultCount ||
        !popup::selectionAnnouncementAllowed(
            keyboardDriven,
            popup::selectionAnnounceable(app.selected, app.scrollOffset, visible))) {
        return;
    }
    notifySelectionEvent(app, Node::Row, app.selected);
}

void notifyMenuItemSelected(AppState& app) noexcept {
    if (app.moreSelected < app.moreCount) {
        notifySelectionEvent(app, Node::MenuItem, app.moreSelected);
    }
}

// The open/close boundary of the transient menu. The MSAA-UIA proxy forwards
// these to MenuOpened/MenuClosed, which is the only documented way a
// custom-drawn menu announces an "opened" edge (uia-search-menu.md §3).
void notifyMenuOpened(AppState& app) noexcept;
void notifyMenuClosed(AppState& app) noexcept;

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

// AE3: rows that fit the monitor work area (defined below with the
// height helpers; forward-declared for the target predicates here).
std::size_t fittingRowCount(const AppState& app) noexcept;

bool detailsShown(const AppState& app) noexcept {
    return !app.appsMode && app.detailsOpen &&
           popup::capTargetIndex(app.hoveredRow, app.scrollOffset,
                                 app.selected, app.resultCount,
                                 app.moreMenuOpen,
                                 fittingRowCount(app)) >= 0;
}

// AH2 (user decision): CAPS (their labels and clicks) target the HOVERED
// entry while one is bound; KEYS (Enter, Shift+Enter, Delete, Ctrl+P,
// Ctrl+D) always target the KEYBOARD SELECTION. The details pane previews
// the cap target (AC8: the hovered row), while the selection row is the
// one every key acts on. Mouse-leave (hoveredRow -1) returns the caps to
// the selection without ever moving it.
int capActionTargetIndex(const AppState& app) noexcept {
    return popup::capTargetIndex(app.hoveredRow, app.scrollOffset,
                                 app.selected, app.resultCount,
                                 app.moreMenuOpen,
                                 fittingRowCount(app));
}

int keyActionTargetIndex(const AppState& app) noexcept {
    return popup::keyTargetIndex(app.selected, app.resultCount);
}

int detailsDisplayIndex(const AppState& app) noexcept {
    return capActionTargetIndex(app);
}

// AE2: the details pane's FULL entry text (the visual pane scrolls the
// whole 1 MB-capped entry; AT previously got only the 160-char row
// subtitle). Resolved through the displayed entry so hover previews and
// offscreen selections read the same text the pane paints.
std::wstring detailsFullText(const AppState& app) {
    const int index = detailsDisplayIndex(app);
    if (index < 0 || app.clipboard == nullptr ||
        static_cast<std::size_t>(index) >= app.results.size()) {
        return {};
    }
    const clipboard::Entry* entry =
        app.clipboard->EntryAt(app.results[static_cast<std::size_t>(index)].index);
    return entry != nullptr ? entry->text : std::wstring{};
}

// AE2/AE7: Root child slots in tree order — 1 Search, 2 Results/Menu
// (when shown), then the details-pane node (when the pane shows), then
// the status node (only while a status sentence is live). Ids are computed
// from the live state both by the node factory and by the status
// raise funnel, so they never disagree.
struct RootSlots {
    bool second = false;
    bool details = false;
    bool status = false;
    long detailsId = 0;
    long statusId = 0;
    long count = 1;
};

RootSlots rootSlotsFor(const AppState& app) noexcept {
    RootSlots slots;
    const bool listShown =
        popup::listVisible(app.settings.window.compact, app.appsMode,
                           app.text.value());
    const bool barDrawn = app.moreMenuOpen || listShown;
    long next = 2; // 1 is always the Search edit
    if (barDrawn) {
        slots.second = true;
        ++next;
    }
    if (detailsShown(app)) {
        slots.details = true;
        slots.detailsId = next++;
    }
    // AJ12: the status slot exists only while a sentence is live - an
    // unnamed empty Text node is tree noise, and a node that appears
    // exactly when there is something to read is honest. The raise funnel
    // resolves the slot from the same live state, so ids never disagree.
    if (barDrawn && !app.statusText.empty()) {
        slots.status = true;
        slots.statusId = next++;
    }
    slots.count = next - 1;
    return slots;
}

details_layout::Widths popupWidths(const AppState& app) noexcept {
    const bool show = detailsShown(app);
    // AB8/AD10d: the pane width scales with the text factor (clamped
    // 2.0x in details_layout); the configured width stays the LIST width.
    const float factor = render::textScaleFactor();
    const int pane = show ? details_layout::paneWidthDip(factor) : 0;
    int total = app.settings.window.widthDip + pane;
    // AH16: never lay out wider than the monitor work area. placement
    // clamps the WINDOW to the monitor, so an unclamped list+pane painted
    // past its right edge (the pane and its scrollbar were clipped at
    // 150% on a small screen). The partition keeps the 280 DIP list floor.
    const int workWidth = monitorWorkWidthDip(app);
    if (workWidth > 0) total = std::min(total, workWidth);
    return details_layout::partition(total, show, factor);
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

// Y3: leading launched run over the ABSOLUTE results from index 0
// (app.results[i] directly, never the scroll-aware resultAtRow window),
// so the Frequent boundary is invariant under scroll.
std::size_t launchedRowCount(const AppState& app) {
    std::array<std::uint32_t, kMaxResults> launchCounts{};
    const std::size_t rows = std::min(app.resultCount, launchCounts.size());
    for (std::size_t i = 0; i < rows; ++i) {
        launchCounts[i] = app.results[i].launchCount;
    }
    return popup::countLeadingLaunched(
        std::span<const std::uint32_t>(launchCounts.data(), rows));
}

SectionPlan planSections(const AppState& app) {
    SectionPlan plan;
    if (app.moreMenuOpen) return plan;
    if (!popup::listVisible(app.settings.window.compact, app.appsMode, app.text.value())) {
        return plan;
    }
    const std::size_t visible = std::min(app::visibleRowCount(app), kMaxResults);

    if (!app.appsMode && app.text.value().empty()) {
        // AC7: only the empty query is recency-ordered ("Recent").
        const std::wstring_view label = popup::clipboardSectionLabel(true);
        if (!label.empty()) plan.sections[plan.count++] = {label, 0, visible};
        return plan;
    }
    // AF7: a filtered Clipboard list is fuzzy-score ordered like Apps,
    // so it takes the same truthful Best match/Other split below.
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
    // Y3: `launched` is the absolute boundary (from index 0); section
    // rowCounts are the overlap of each absolute range with the drawn
    // window [scrollOffset, scrollOffset+visible), and firstRows stay
    // absolute for the scroll-aware header helpers (height/hit/UIA).
    const std::size_t launched = launchedRowCount(app);
    if (launched > 0) {
        const std::size_t windowEnd = app.scrollOffset + visible;
        const auto overlap = [&](std::size_t begin, std::size_t end) {
            const std::size_t lo = std::max(begin, app.scrollOffset);
            const std::size_t hi = std::min(end, windowEnd);
            return hi > lo ? hi - lo : std::size_t{0};
        };
        plan.sections[plan.count++] = {L"Frequent", 0, overlap(0, launched)};
        if (launched < app.resultCount) {
            plan.sections[plan.count++] = {L"All apps", launched,
                                           overlap(launched, app.resultCount)};
        }
        return plan;
    }
    plan.sections[plan.count++] = {L"All apps", 0, visible};
    return plan;
}

// Absolute first-row indices of a plan's sections (the pure header
// helpers consume this span; plans hold at most two sections).
std::size_t sectionFirstRows(const SectionPlan& plan,
                             std::array<std::size_t, 2>& out) noexcept {
    const std::size_t count = std::min(plan.count, out.size());
    for (std::size_t i = 0; i < count; ++i) out[i] = plan.sections[i].firstRow;
    return count;
}

int sectionHeaderCountForRows(const AppState& app, std::size_t drawnRows) {
    // Scroll-aware reserve (W4+Z8.6): headers of sections intersecting
    // the drawn window count (including the first visible row's section
    // when scrolled mid-section), matching the renderer; the empty
    // state shows none.
    if (app.resultCount == 0 || drawnRows == 0) return 0;
    const SectionPlan plan = planSections(app);
    std::array<std::size_t, 2> firstRows{};
    const std::size_t count = sectionFirstRows(plan, firstRows);
    return static_cast<int>(popup::visibleSectionHeaderCount(
        std::span<const std::size_t>(firstRows.data(), count),
        app.scrollOffset,
        std::min(drawnRows, static_cast<std::size_t>(kMaxResults))));
}

int sectionHeaderCount(const AppState& app, bool reserveMaximum = false) {
    if (reserveMaximum) return 2;
    return sectionHeaderCountForRows(app, app::visibleRowCount(app));
}

// True while the open menu acts on a selected row it can name. The menu is
// reachable with no selection (Ctrl+K in the empty state); then there is no
// item to name and the card carries no naming band.
bool moreMenuNamesItem(const AppState& app) noexcept {
    // Single source for band presence (draw/height/hit/UIA): the popup
    // predicate, fed the same validity test the label assembly uses.
    // AB1/AD7: the help list names no row; its band says "Help" (the
    // rows are explanations, not actions — Enter closes), so the band
    // predicate is true while help shows and the label assembly below
    // supplies the word instead of a row name.
    if (app.moreMenuHelp) return app.moreMenuOpen;
    return popup::menuNamesItem(app.moreMenuOpen,
                                app.selected < app.resultCount);
}

struct CommandBarBuild {
    render::CommandBarView view;
    std::wstring offscreenLabel;
    // Owned label for the clear-all confirm cap (kind 8, W3); the view
    // carries a view into it, like offscreenLabel.
    std::wstring confirmLabel;
    // AL3: owned suffixed labels for the entry-acting caps while they act
    // on the hovered row (" Paste (hovered)" etc.); the view carries a
    // view into each, exactly like confirmLabel/offscreenLabel.
    std::wstring hoveredPrimaryLabel;
    std::wstring hoveredDeleteLabel;
    std::wstring hoveredPinLabel;
    std::wstring hoveredShiftEnterLabel;
    bool wrapped = false;
    // Z2: identity of this exact bar (caps/status/width) for matching a
    // painter-measured wrap verdict back to a later build.
    std::wstring signature;
    // Post-yield shown-set for the spoken bar hints (barHintText), per
    // field in builder order — Del/Pin/Undo/Complete/Confirm/Details,
    // primary/Shift+Enter/more slot. Filled from the same
    // decideBarLayout verdict the wrap decision uses (estimates at
    // assembly time); barHintText prefers the painter's measured drawn
    // set from the previous frame (X5) and uses this only before the
    // first bar draw. True for absent caps (their keys are empty, so
    // the hint builder skips them regardless).
    bool leftShownByField[6] = {true, true, true, true, true, true};
    // AC6: the stabilized line-2 field order (yield-rank order from the
    // same decision), so spoken line-2 caps follow the drawn line-2
    // order instead of builder order.
    std::size_t leftLine2Fields[6]{};
    std::size_t leftLine2Count = 0;
    bool rightShownByField[4] = {true, true, true, true}; // + AF8 Help
    bool decisionValid = false;
};
CommandBarBuild buildCommandBar(const AppState& app, bool showEmptyState);

// AD10: monitor work-area height in DIP (0 = unbounded/no live window),
// and how many menu rows fit above the command bar inside it. The menu
// height clamps to the work area (placement::compute does too, but a
// clamped WINDOW around an unclamped taller menu would clip rows 9-14
// off-window with no way to reach them — the viewport scrolls instead).
int monitorWorkHeightDip(const AppState& app) noexcept {
    if (app.popup == nullptr) return 0;
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    const HMONITOR monitor =
        MonitorFromWindow(app.popup, MONITOR_DEFAULTTONEAREST);
    if (monitor == nullptr || !GetMonitorInfoW(monitor, &info)) return 0;
    const int heightPx = info.rcWork.bottom - info.rcWork.top;
    const float scale = static_cast<float>(app.dpi) / 96.0f;
    return scale > 0.0f ? static_cast<int>(heightPx / scale) : 0;
}

int monitorWorkWidthDip(const AppState& app) noexcept {
    if (app.popup == nullptr) return 0;
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    const HMONITOR monitor =
        MonitorFromWindow(app.popup, MONITOR_DEFAULTTONEAREST);
    if (monitor == nullptr || !GetMonitorInfoW(monitor, &info)) return 0;
    const int widthPx = info.rcWork.right - info.rcWork.left;
    const float scale = static_cast<float>(app.dpi) / 96.0f;
    return scale > 0.0f ? static_cast<int>(widthPx / scale) : 0;
}

// AS1: caption flags for the menu's absolute row order, from the same items
// the painter receives (a help group caption is a HelpHeader action).
struct MenuHeaderFlags {
    std::array<bool, popup::kMaxMoreActions> storage{};
    std::size_t count = 0;
    std::span<const bool> span() const noexcept {
        return {storage.data(), count};
    }
};

MenuHeaderFlags menuHeaderFlags(const AppState& app) noexcept {
    MenuHeaderFlags flags;
    flags.count = std::min<std::size_t>(app.moreCount, flags.storage.size());
    for (std::size_t i = 0; i < flags.count; ++i) {
        flags.storage[i] =
            app.moreItems[i].action == popup::MoreAction::HelpHeader;
    }
    return flags;
}

std::size_t menuVisibleCountFor(const AppState& app,
                                std::size_t totalRows) noexcept {
    const float scale = render::textScaleFactor();
    // AS1: the mixed row heights (help captions are compact) come from the
    // same flags the painter builds from the same items.
    const MenuHeaderFlags headerFlags = menuHeaderFlags(app);
    const std::span<const bool> flags = headerFlags.span();
    // AN1: re-entrancy guard mirroring fittingRowCount below. This count
    // feeds desiredHeightDip/draw/hit-testing, and buildCommandBar (called
    // here for the bar-lines estimate) used to call straight back in for
    // its menu-offscreen cue - with the menu open and a valid highlight
    // there was no base case, so the pair recursed until the stack blew
    // and the catch(...) froze the UI thread instead. The builder no
    // longer calls this function at all (its cue uses the pure
    // menuVisibleCountFromBarLines estimator); the guard stays so any
    // future indirect cycle terminates with the estimated-line count
    // instead of hanging. Only the outermost call pays for the build.
    static thread_local bool computingMenuVisible = false;
    if (computingMenuVisible) {
        return popup::menuVisibleCountFromBarLines(
            static_cast<float>(monitorWorkHeightDip(app)), scale,
            moreMenuNamesItem(app),
            1.0f + (!app.statusText.empty() ? 1.0f : 0.0f), totalRows,
            app.moreMenuHelp, flags, app.moreScrollOffset);
    }
    struct MenuVisibleGuard {
        bool& flag;
        ~MenuVisibleGuard() { flag = false; }
    };
    const MenuVisibleGuard guard{computingMenuVisible};
    computingMenuVisible = true;
    float barLines = 1.0f;
    try {
        const CommandBarBuild build = buildCommandBar(app, false);
        barLines = build.view.barLines > 0
                       ? static_cast<float>(build.view.barLines)
                       : (build.wrapped ? 2.0f : 1.0f) +
                             (!app.statusText.empty() ? 1.0f : 0.0f);
    } catch (...) {
        barLines = 1.0f + (!app.statusText.empty() ? 1.0f : 0.0f);
    }
    return popup::menuVisibleCountFromBarLines(
        static_cast<float>(monitorWorkHeightDip(app)), scale,
        moreMenuNamesItem(app), barLines, totalRows, app.moreMenuHelp, flags,
        app.moreScrollOffset);
}

// AS1: the one menu hit-test the pointer and accessibility paths share, so
// the mixed caption/explanation heights, the naming band and the painted
// viewport bound can never drift between the cursor, hover, click and the
// two AT point queries. Returns the absolute row or -1.
int menuRowAtPoint(const AppState& app, float xDip, float yDip) noexcept {
    const details_layout::Widths widths = popupWidths(app);
    const MenuHeaderFlags flags = menuHeaderFlags(app);
    const float scale = render::textScaleFactor();
    const float caption = popup::sectionHeaderHeightDip(scale);
    return popup::moreMenuRowAtPoint(
        xDip, yDip, static_cast<float>(widths.listDip), app.moreCount,
        popup::searchRowHeightDip(scale),
        popup::menuRowPitchDip(app.moreMenuHelp, scale),
        moreMenuNamesItem(app) ? caption : 0.0f, popup::menuTopGapDip(scale),
        popup::menuRowPaddingDip(scale), app.moreScrollOffset,
        menuVisibleCountFor(app, app.moreCount), flags.span(), caption,
        // AY5: the same scaled card margin the painter draws.
        popup::commandBarMarginDip(scale));
}

// AE3: how many result rows fit the monitor work area once the fixed
// bands (search row, section headers, command bar at its AE6 line
// count) are reserved — the list twin of the menu viewport above, so
// at text scales > 1 the popup shrinks its row count instead of
// leaving the work area. Draw, hit-testing and the AE1 visible bound
// all consume this one count (the painter clips to the surface, but
// rowAtPoint must never name a row the window cannot paint).
std::size_t fittingRowCount(const AppState& app) noexcept {
    const std::size_t wanted = app::visibleRowCount(app);
    if (wanted == 0) return 0;
    // Re-entrancy guard: this count feeds buildCommandBar's bar-lines
    // estimate below, and buildCommandBar resolves its target through
    // capActionTargetIndex/detailsShown/popupWidths -- all of which call
    // back into fittingRowCount for their visible-row bound. Without
    // the guard that cycle recurses until the stack blows (and the
    // catch(...) below converts the overflow into a busy freeze on the
    // first draw with any result). A nested call resolves against the
    // unshrunk wanted count; only the outermost call pays for the
    // bar-lines estimate. The bound only revalidates stale hovers, and
    // outermost callers (draw, hit-testing, activation) still get the
    // full fitting count.
    static thread_local bool computing = false;
    if (computing) return wanted;
    struct FittingGuard {
        bool& flag;
        ~FittingGuard() { flag = false; }
    };
    const FittingGuard guard{computing};
    computing = true;
    const float scale = render::textScaleFactor();
    float barLines = 1.0f;
    try {
        const CommandBarBuild build = buildCommandBar(app, false);
        barLines = build.view.barLines > 0
                       ? static_cast<float>(build.view.barLines)
                       : (build.wrapped ? 2.0f : 1.0f) +
                             (!app.statusText.empty() ? 1.0f : 0.0f);
    } catch (...) {
    }
    const float fixed = popup::searchRowHeightDip(scale) +
                        static_cast<float>(sectionHeaderCount(app)) *
                            popup::sectionHeaderHeightDip(scale) +
                        popup::commandBarHeightDip(scale) * barLines;
    return popup::rowsFittingWorkArea(
        static_cast<float>(monitorWorkHeightDip(app)), fixed,
        popup::resultRowHeightDip(scale), wanted);
}

int desiredHeightDip(const AppState& app) noexcept {
    // Row/bar heights follow the text-scale factor so window sizing grows
    // with the scaled text tiers instead of clipping them.
    const float scale = render::textScaleFactor();
    const float searchHeight = popup::searchRowHeightDip(scale);
    const float resultHeight = popup::resultRowHeightDip(scale);
    const float commandBarHeight = popup::commandBarHeightDip(scale);
    const float headerBand = popup::sectionHeaderHeightDip(scale);
    const auto barLines = [&app](bool emptyState) {
        try {
            const CommandBarBuild build = buildCommandBar(app, emptyState);
            if (build.view.barLines > 0)
                return static_cast<float>(build.view.barLines);
            return (build.wrapped ? 2.0f : 1.0f) +
                   (!app.statusText.empty() ? 1.0f : 0.0f);
        } catch (...) {
            return 1.0f;
        }
    };
    if (app.moreMenuOpen) {
        // AD10: the menu viewport caps at the work area; rows beyond it
        // scroll into view (wheel over the menu, selection keys).
        const std::size_t total = app.moreCount > 0 ? app.moreCount : 1;
        const std::size_t visible = menuVisibleCountFor(app, total);
        // AS1: mixed row heights (help captions are compact) from the one
        // shared source the painter, hit-testing and AT rects use.
        const MenuHeaderFlags flags = menuHeaderFlags(app);
        const int height = static_cast<int>(
            searchHeight + popup::menuTopGapDip(scale) +
            (moreMenuNamesItem(app) ? headerBand : 0.0f) +
            popup::menuRowsHeightDip(flags.span(), app.moreMenuHelp, scale,
                                     app.moreScrollOffset, visible) +
            popup::menuCardPaddingDip(scale) +
            commandBarHeight * barLines(false));
        return popup::clampToWorkAreaDip(height, monitorWorkHeightDip(app));
    }
    const bool listVisible = popup::listVisible(
        app.settings.window.compact, app.appsMode, app.text.value());
    // AS4: the details pane participates in the window height. Its text
    // viewport has a floor (six body lines) over the fixed chrome, so a
    // short result list can no longer squeeze the pane it opened into
    // mostly chrome with two lines of text. The footer band is reserved
    // whenever a pane is shown (an entry is displayed in every case the
    // floor matters); the whole height still clamps to the work area.
    const bool paneShown = popupWidths(app).paneDip > 0 && app.resultCount > 0;
    const float paneFloor =
        paneShown
            ? popup::detailsPaneMinTextHeightDip(scale) +
                  popup::detailsPaneChromeDip(true, scale)
            : 0.0f;
    const auto withPaneFloor = [&](float areaDip) {
        return popup::clampToWorkAreaDip(
            static_cast<int>(searchHeight + std::max(areaDip, paneFloor)),
            monitorWorkHeightDip(app));
    };
    if (!listVisible) {
        // AO1: a live status sentence owns one command-bar line under the
        // search row even in the compact collapsed state (the painter draws
        // it there), so Esc's dismiss step has a visible target.
        return withPaneFloor(app.statusText.empty() ? 0.0f : commandBarHeight);
    }
    // AE3: rows are the work-area-fitting count (draw/hit-test agree);
    // the empty state still occupies one row.
    const int rows = static_cast<int>(fittingRowCount(app));
    const int shown = rows > 0 ? rows : 1;
    // The empty state shows no section header (mirrors the sectionCount
    // suppression in draw()). AP4: the header count comes from the SAME
    // fitted row count the painter draws (view.rowCount = fittingRowCount),
    // not the unshrunk visibleRowCount - a header boundary past the last
    // painted row used to reserve height here and leave a blank strip
    // below the command bar.
    const int headerCount =
        rows > 0 ? sectionHeaderCountForRows(app, static_cast<std::size_t>(rows)) : 0;
    // AS4: the pane floor rides the same clamp as the list area.
    return withPaneFloor(
        static_cast<float>(headerCount) * headerBand +
        static_cast<float>(shown) * resultHeight +
        commandBarHeight *
            barLines(popup::needsEmptyState(listVisible, app.resultCount)));
}

int maxHeightDip(const AppState& app) noexcept {
    const float scale = render::textScaleFactor();
    const float searchHeight = popup::searchRowHeightDip(scale);
    const float resultHeight = popup::resultRowHeightDip(scale);
    const float commandBarHeight = popup::commandBarHeightDip(scale);
    const int rows = std::max(1, app.settings.window.maxVisibleRows);
    const int headerCount = sectionHeaderCount(app, true);
    // AE6: reserve up to three bar lines in the cap (status own line +
    // two caps lines); AE3 clamps the list cap to the work area too.
    const int listHeight = popup::clampToWorkAreaDip(
        static_cast<int>(
            searchHeight +
            static_cast<float>(headerCount) *
                popup::sectionHeaderHeightDip(scale) +
            static_cast<float>(rows) * resultHeight + commandBarHeight * 3.0f),
        monitorWorkHeightDip(app));
    // AD10: the menu cap clamps to the work area too (the viewport
    // scrolls the overflow instead of sizing the window past it).
    const int menuHeight = popup::clampToWorkAreaDip(
        static_cast<int>(
            searchHeight + popup::menuTopGapDip(scale) + popup::sectionHeaderHeightDip(scale) +
            // AQ6: the tallest menu is the wrapped help list - reserve its pitch.
            static_cast<float>(popup::kMaxMoreActions) *
                popup::menuRowPitchDip(true, scale) +
            popup::menuCardPaddingDip(scale) + commandBarHeight * 2.0f),
        monitorWorkHeightDip(app));
    return std::max(listHeight, menuHeight);
}

void reposition(AppState& app, int heightDip) {
    HWND hwnd = app.popup;
    if (hwnd == nullptr) return;
    // AR8: the window is moving/resizing under the pointer, so the stored
    // client position is stale until the next mouse move - drop the hover
    // cues instead of highlighting the wrong control.
    app.pointerXDip = -1.0f;
    app.pointerYDip = -1.0f;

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
    return render::highContrastActive();
}

// AQ5: the row tooltip is a system-drawn window - match the popup's theme or
// it glares as the brightest surface on a dark screen. Win11 honours the
// immersive dark-mode DWM attribute; older Windows falls back to the Explorer
// dark visual style. High contrast keeps the system colors (no forced theme),
// and light mode clears a previously applied one.
void applyTooltipTheme(const AppState& app) {
    if (app.tooltip == nullptr) return;
    const bool dark =
        !highContrastActive() && app.settings.theme.mode == ThemeMode::Dark;
    const BOOL darkMode = dark ? TRUE : FALSE;
    constexpr int kDarkModeAttribute = 20; // DWMWA_USE_IMMERSIVE_DARK_MODE
    DwmSetWindowAttribute(app.tooltip, kDarkModeAttribute, &darkMode,
                          sizeof(darkMode));
    // Win10 has no immersive dark mode for popups: the Explorer dark visual
    // style is the fallback (and the restore path in light mode). High
    // contrast keeps the system colors either way.
    SetWindowTheme(app.tooltip, dark ? L"DarkMode_Explorer" : L"Explorer",
                   nullptr);
}

// The painted empty-state label for the current state (also the Root
// accessibility description while the list is empty).
std::wstring_view currentEmptyLabel(const AppState& app) {
    if (app.appsMode) {
        // AG6: the sentence follows index state, not just the query - a
        // never-ready build past the threshold admits failure instead of
        // loading forever, and a ready-but-empty index says so instead of
        // blaming a query that may not even exist.
        if (app.appIndex == nullptr) {
            return popup::appsEmptyLabel(false, 0, false, -1);
        }
        // AH verifier: one lock for ready/count/build age (three separate
        // calls could disagree by a frame), and the age stays meaningful
        // while a build is in flight over a cached snapshot.
        const index::Index::LoadStatus state = app.appIndex->CurrentLoadStatus();
        const std::int64_t buildAgeMs =
            state.buildAge.has_value()
                ? static_cast<std::int64_t>(
                      std::chrono::duration_cast<std::chrono::milliseconds>(*state.buildAge)
                          .count())
                : -1;
        return popup::appsEmptyLabel(state.ready, state.appCount,
                                     !app.text.value().empty(), buildAgeMs);
    }
    return (app.clipboard != nullptr && app.clipboard->Count() > 0)
               ? std::wstring_view(L"No results \u2014 try fewer letters")
               : std::wstring_view(L"Nothing copied yet \u2014 copy text and it will appear here");
}

// The compact cold-open placeholder, shared by the painter and the Search
// node's HelpText so the spoken text always mirrors the drawn one (X5).
// AI10: while first-run teaching is active it cycles short tips instead of
// the single hint; AI11 keeps the hint truthful about Ctrl+K (Actions).
std::wstring_view coldOpenPlaceholder(const AppState& app) {
    if (app.firstRunHint) return popup::firstRunTip(app.firstRunTip);
    return L"Search apps... \u00B7 Tab: clipboard \u00B7 Ctrl+K: actions";
}

// Whether the CAP target's clipboard entry is pinned (false in Apps mode
// or with no valid target) — drives the dynamic Pin/Unpin cap and menu
// label. AH2: the cap names the hovered entry's state; the Ctrl+P key acts
// on the selection.
bool targetPinned(const AppState& app) {
    const int target = capActionTargetIndex(app);
    if (app.appsMode || app.clipboard == nullptr || target < 0 ||
        static_cast<std::size_t>(target) >= app.results.size()) {
        return false;
    }
    const clipboard::Entry* entry =
        app.clipboard->EntryAt(app.results[static_cast<std::size_t>(target)].index);
    return entry != nullptr && entry->pinned;
}

// Command-bar assembly shared by draw() and desiredHeightDip so both
// read the same caps and the same wrap verdict. The initial verdict is
// still an estimate at assembly time (per-char constants, wrap margin);
// the renderer re-decides with measured widths at draw time. Z2 closes
// the margin band: draw() feeds the painter's measured verdict back
// (keyed by this build's signature) and the builder substitutes it for
// the estimate, so the window height follows the drawn bar — including
// under a custom theme.font, whose metrics the estimate cannot know.
// (Struct + declaration above desiredHeightDip; definition here.)
CommandBarBuild buildCommandBar(const AppState& app, bool showEmptyState) {
    CommandBarBuild build;
    const std::wstring_view ghostSuffix =
        app.moreMenuOpen ? std::wstring_view{}
                         : popup::ghostSuffix(app::ghostTitle(app), app.text.value());
    build.view.filterGlyph = static_cast<wchar_t>(0xE71C);
    // AH2 (user decision): cap labels/clicks act on the CAP target (the
    // hovered row while hovering), never the keyboard selection. Offscreen
    // is judged on that target below: when it has been wheel-scrolled out
    // of the window, the primary cap click scrolls it into view first —
    // the primary cap says so plainly (`Enter Scroll to entry`,
    // popup::primaryCapLabel).
    const int targetIndex = capActionTargetIndex(app);
    // AD1+AD4 reconciliation: offscreen is judged on the CAP TARGET. While
    // hovering, the target is the visible hovered row (never offscreen)
    // — judging on the selection would show a Scroll cue for a click
    // that actually acts on the hovered row.
    const bool selectionOffscreen =
        !app.moreMenuOpen && !showEmptyState && targetIndex >= 0 &&
        popup::selectionOffscreen(static_cast<std::size_t>(targetIndex),
                                  app.scrollOffset,
                                  app::visibleRowCount(app), app.resultCount);
    build.offscreenLabel =
        selectionOffscreen
            ? std::wstring(popup::primaryCapLabel(true, app.appsMode))
            : std::wstring{};
    // AL3 (user decision, superseding AH5): the split is KEPT (caps target
    // the hovered entry, keys the selection) and the drawn entry-acting
    // cap labels carry the `(hovered)` suffix again, so sighted users see
    // the proof the row chrome only implied. The wrap cost is accepted:
    // the suffix is part of the label text from here on, so the estimator
    // and the painter measure it, the Z2 signature covers it through the
    // labels (plus the flag below), and the spoken hints mirror the drawn
    // labels verbatim (X5).
    const bool actingHovered =
        popup::actingOnHoveredRow(app.hoveredRow, app.scrollOffset,
                                  app.selected, app.moreMenuOpen,
                                  fittingRowCount(app)) &&
        targetIndex >= 0 && app.hoveredRow >= 0 &&
        static_cast<std::size_t>(targetIndex) ==
            app.scrollOffset + static_cast<std::size_t>(app.hoveredRow);
    // While the menu is open the command bar stays below the card and the
    // primary hint becomes the way out (Esc closes the menu). In the empty
    // state the primary slot carries the recovery key instead: Esc clears
    // the query, or closes the popup when there is nothing to clear.
    // While the menu is open the primary slot keeps its Enter verb (Enter
    // executes the highlighted action) and Esc Close takes the Actions slot.
    // While the menu is open Enter executes the highlighted action, so the
    // primary label names it (and hides entirely when no action matches).
    // AM12: the recalled-query state (Esc-recalled query selected on
    // show, ladder's next press = Clear query / Dismiss) carries the Esc
    // primary cap even with results on screen - previously only the
    // empty state named it, so the drawn bar promised Enter/Paste for a
    // press sequence whose Esc actually clears the query. The cap click
    // below runs the same ladder (activateCap case 1; the WM_LBUTTONDOWN
    // recall-drop exempts this hit so the branch stays reachable).
    const bool escRecalled = popup::escRecallActive(
        app.escRecallArmed, app.text.value(), app.escRecallQuery);
    const bool escPrimary = showEmptyState || (escRecalled && !app.moreMenuOpen);
    build.view.primaryKey =
        escPrimary ? L"Esc"
                   : ((app.moreMenuOpen && app.moreCount == 0) ? L"" : L"Enter");
    // AI6: the Esc cap names the next action of the shared ladder (Close
    // menu / Dismiss / Clear query / Hide) instead of a generic Close.
    // (escRecalled is computed above: the primary key needs it too.)
    // AC2: in the help state the highlighted entry is an explanation,
    // not an action — activation only closes the menu, so the primary
    // cap says so (`Enter Close`, primary/Enter kind) instead of
    // impersonating the highlighted text as if Enter would perform it.
    // AM14: in the menu the primary cap names the highlighted action -
    // unless it is scrolled offscreen, where the first Enter/click only
    // scrolls (AE10), so the cap says so like the list's scroll cue.
    // AN1: this cue must NOT resolve through menuVisibleCountFor - that
    // function builds this very bar for its line count, so with the menu
    // open the pair recursed without bound and hung the UI thread on
    // F1/Ctrl+K. The pure estimator (counts/heights only, estimated
    // one caps line plus the status line) breaks the cycle; the
    // activation funnel still re-decides with the outer, built-bar count
    // (scroll-first + scrolledToMenuItem, AM14), so a one-line estimate
    // miss at the boundary can only misname the cue for a frame, never
    // execute an undrawn action.
    const MenuHeaderFlags menuFlags = menuHeaderFlags(app);
    const bool menuSelectionOffscreen = popup::menuSelectionOffscreen(
        app.moreMenuOpen, app.moreCount, app.moreSelected, app.moreScrollOffset,
        popup::menuVisibleCountFromBarLines(
            static_cast<float>(monitorWorkHeightDip(app)),
            render::textScaleFactor(), moreMenuNamesItem(app),
            1.0f + (!app.statusText.empty() ? 1.0f : 0.0f), app.moreCount,
            app.moreMenuHelp, menuFlags.span(), app.moreScrollOffset));
    build.view.primaryLabel =
        escPrimary
            ? popup::escCapLabel(app.moreMenuOpen, !app.statusText.empty(),
                                 escRecalled)
            : (app.moreMenuOpen
                   ? (menuSelectionOffscreen
                          ? std::wstring_view(L" Scroll to entry")
                          : (app.moreMenuHelp && app.moreCount > 0
                                 ? std::wstring_view(L" Close")
                                 : (app.moreCount > 0 && app.moreSelected < app.moreCount
                                        ? std::wstring_view(app.moreItems[app.moreSelected].label)
                                        : std::wstring_view{})))
                   : popup::primaryCapLabel(selectionOffscreen, app.appsMode));
    // AL3: entry-acting primary label carries the drawn `(hovered)` suffix
    // while it acts on the hovered row (actingHovered is false in the
    // menu/empty branches above, whose labels are not entry actions).
    // AM12: an Esc primary never carries it either - Esc acts on the
    // query/status, not on the hovered entry.
    if (actingHovered && !escPrimary) {
        build.hoveredPrimaryLabel =
            popup::hoveredCapLabel(build.view.primaryLabel, true);
        build.view.primaryLabel = build.hoveredPrimaryLabel;
    }
    // Z8.7: the Ctrl+K cap shows even in the empty state (the chord opens
    // the — possibly one-row "No actions" — menu there too; hiding the
    // cap while the chord works was a dead end).
    // AD7: in the help state the primary cap already says `Enter Close`
    // (activation only closes), so the Esc Close more-slot would be a
    // second, duplicate Close cap — collapse to the one primary cap
    // (Esc still closes the menu from the keyboard).
    build.view.moreKey = app.moreMenuOpen ? L"Esc" : L"Ctrl+K";
    build.view.moreLabel = app.moreMenuOpen ? popup::escCapLabel(true, false, false)
                                           : L" Actions";
    build.view.showMore = !(app.moreMenuOpen && app.moreMenuHelp);
    // AF8/AI4: visible Help cap next to Actions from the cold-open bar
    // (kind 10). Its keycap is a REAL key now (F1 opens the help list),
    // so it no longer poses as a keycap that types a literal "?".
    // Hidden while the menu is open - the Esc Close slot owns the exit.
    build.view.helpKey = app.moreMenuOpen ? L"" : L"F1";
    build.view.helpLabel = app.moreMenuOpen ? L"" : L" Help";
    build.view.showFilter =
        !app.moreMenuOpen && !app.text.value().empty() && !showEmptyState;
    // AA2/AB2/AC1/AF2: Delete forward-edits text and deletes the entry
    // only from an empty field — the cap relabels to the action it will
    // take ("Delete text" vs "Delete", popup::deleteCapLabel; AA2
    // keyboard semantics unchanged). AF2: at the caret end with a
    // collapsed selection forward-delete would no-op, so the cap stays
    // VISIBLE but dimmed (deleteCapDimmed) instead of vanishing. Also
    // hidden in Apps mode, while the menu is open, and in the empty
    // state. The caret/selection state flows in here, and the label
    // (plus dimmed state) flows into the Z2 signature below and the
    // spoken hints; the cap-3 click branches on this same label/state
    // for parity (dimmed click = Del key's Nothing-after-cursor note).
    const std::wstring_view deleteLabel = popup::deleteCapLabel(
        app.appsMode, app.moreMenuOpen, showEmptyState, app.text.value(),
        app.text.caret(), app.text.hasSelection());
    build.view.deleteKey = deleteLabel.empty() ? L"" : L"Del";
    build.view.deleteLabel = deleteLabel;
    // AL3: only the ENTRY delete acts on the hovered row; " Delete text"
    // edits the query and never carries the suffix.
    if (actingHovered && popup::deleteCapIsEntryLabel(deleteLabel)) {
        build.hoveredDeleteLabel = popup::hoveredCapLabel(deleteLabel, true);
        build.view.deleteLabel = build.hoveredDeleteLabel;
    }
    build.view.deleteDimmed = popup::deleteCapDimmed(
        app.appsMode, app.moreMenuOpen, showEmptyState, app.text.value(),
        app.text.caret(), app.text.hasSelection());
    build.view.pinKey = (app.appsMode || showEmptyState || app.moreMenuOpen) ? L"" : L"Ctrl+P";
    build.view.pinLabel = (app.appsMode || showEmptyState || app.moreMenuOpen)
                                 ? L""
                                 : popup::pinCapLabel(targetPinned(app));
    // AL3: the Pin cap is entry-acting — drawn suffix while hover-bound.
    if (actingHovered && !build.view.pinLabel.empty()) {
        build.hoveredPinLabel =
            popup::hoveredCapLabel(build.view.pinLabel, true);
        build.view.pinLabel = build.hoveredPinLabel;
    }
    // Shift+Enter copies without pasting in Clipboard mode; in Apps it has
    // no action (only the explanatory sentence), so no cap there. The undo
    // cap tracks its snapshot — including the empty state right after a
    // clear-all — with two exceptions below: the More menu-open bar, and
    // bar-layout yield under load (X7/X10).
    // AD4: while the selection is offscreen this cap shows the same
    // scroll cue as the primary (`Shift+Enter Scroll to entry` — first
    // press scrolls, second copies) instead of being suppressed; the
    // short cue label replaces the old named-offscreen length that
    // forced the suppression. Against a status sentence it is decided
    // by measurement below (decideBarLayout).
    // AN5 (user decision, superseding the AI7 distill for caps): the
    // Shift+Enter Copy cap is back beside the primary (kind 6, secondary
    // right - it yields with the other secondaries per decideBarLayout
    // and AL11 keeps speech honest when the painter drops it). The
    // keyboard and Actions-menu paths are unchanged.
    build.view.shiftEnterKey =
        (!app.appsMode && !showEmptyState && !app.moreMenuOpen) ? L"Shift+Enter" : L"";
    build.view.shiftEnterLabel =
        (!app.appsMode && !showEmptyState && !app.moreMenuOpen)
            ? (selectionOffscreen ? std::wstring_view(L" Scroll to entry")
                                  : std::wstring_view(L" Copy"))
            : L"";
    // AS6: Copy acts on the same hovered entry as the primary/Del/Pin caps
    // (its click runs activateSelected(..., capActionTargetIndex)), so it
    // carries the same drawn `(hovered)` proof while it does. Details is
    // deliberately exempt: it toggles the pane globally (the row only
    // gates availability), so it never claims to act on that row - see
    // docs/ui-spec.md.
    if (actingHovered && !build.view.shiftEnterKey.empty()) {
        build.hoveredShiftEnterLabel =
            popup::hoveredCapLabel(build.view.shiftEnterLabel, true);
        build.view.shiftEnterLabel = build.hoveredShiftEnterLabel;
    }
    // The undo cap shows while a snapshot exists, except while the More
    // menu is open (the bar there is Esc Close). Under bar load its
    // rank-3 yield wraps the bar so it flows to line 2 (AA1
    // wrap-on-yield), never vanishing unwrapped. The tail-aware floor
    // + wrap below protect the sentence's remedy tail.
    // Delete/clear sentences also carry "(Ctrl+Z to undo)" textually.
    const bool hasUndoSnapshot = !app.appsMode && !app.moreMenuOpen &&
                                 app.clipboard != nullptr &&
                                 app.clipboard->HasUndoSnapshot();
    // AA3: the cap names the NEXT undo — "Undo text" while a text step
    // in the query would be consumed first (precedence unchanged), else
    // "Undo delete". The label is part of the Z2 bar signature, so a
    // flip invalidates the measured wrap verdict automatically.
    const std::wstring_view undoLabel = popup::undoCapLabel(
        app.moreMenuOpen, app.appsMode, app.text.hasUndo(), hasUndoSnapshot);
    build.view.undoKey = undoLabel.empty() ? L"" : L"Ctrl+Z";
    build.view.undoLabel = undoLabel;
    // Z7/AB7/AN5: the Ctrl+D Details cap in Clipboard mode - " Details"
    // while the pane is closed, " Close details" while open (kind 9,
    // rank-1 left group below; click and chord run the shared toggle).
    // AN5 restores it beside the keyboard/menu Toggle details paths,
    // which are unchanged. Wrap-on-yield (AA1) carries it to line 2
    // under load instead of dropping it.
    const bool showDetailsCap = !app.appsMode && !showEmptyState &&
                                !app.moreMenuOpen && targetIndex >= 0;
    build.view.detailsKey = showDetailsCap ? L"Ctrl+D" : L"";
    build.view.detailsLabel =
        showDetailsCap ? popup::detailsCapLabel(detailsShown(app)) : L"";
    // Ghost completion is Apps-only (ghostTitle): in Clipboard mode the suffix
    // is always empty and this hint never appears there.
    const bool ghostOnScreen =
        popup::ghostVisible(ghostSuffix, app.text.value(), app.text.caret(),
                            app.text.selection().first == app.text.selection().second);
    build.view.completeKey = (ghostOnScreen && !showEmptyState) ? L"\u2192" : L"";
    build.view.completeLabel = (ghostOnScreen && !showEmptyState) ? L" Complete" : L"";
    // Clear-all confirm cap (W3): while armed, the bar carries a clickable
    // cap running the same confirm handler as the chord, so the mouse
    // path does not dead-end on a keyboard-only sentence. Rank 0 below:
    // it never yields while armed. Hidden in the empty state (the bar
    // there shows only Esc/status/Undo) — an empty filtered list cannot
    // be armed anyway (every query edit disarms).
    const bool showConfirm =
        !showEmptyState &&
        popup::clearAllConfirmCapShown(app.clearAllArmed, app.appsMode, app.moreMenuOpen);
    build.view.confirmKey = showConfirm ? L"Ctrl+Shift+Delete" : L"";
    // X3: the cap label carries the armed count ("Delete all (N)"), so
    // the mouse confirm path names the same number as the arm prompt.
    build.confirmLabel = showConfirm
                             ? status::clearAllConfirmLabel(app.clearAllArmedCount)
                             : L"";
    build.view.confirmLabel = build.confirmLabel;
    {
        const float listW = static_cast<float>(popupWidths(app).listDip);
        const float factor = render::textScaleFactor();
        std::array<popup::BarCapText, 6> leftCaps{};
        std::array<std::size_t, 6> leftField{};
        std::size_t leftCount = 0;
        const auto addLeft = [&](std::wstring_view key, std::wstring_view label,
                                 int yieldRank, std::size_t field) {
            if (!key.empty()) {
                leftField[leftCount] = field;
                leftCaps[leftCount++] = {key, label, yieldRank};
            }
        };
        // Yield ranks mirror the renderer's precedence chain (decideBarLayout):
        // AF5: Pin/Details/Complete yield first as a group (contextual,
        // non-destructive), then Del (destructive), then Undo; Confirm
        // (rank 0) never yields while armed. Primary + Actions stay
        // anchored (right segment). Field order: Del, Pin, Undo,
        // Complete, Confirm, Details (the builder/draw order).
        const auto rebuildLeftCaps = [&]() {
            leftCount = 0;
            addLeft(build.view.deleteKey, build.view.deleteLabel, 2, 0);
            addLeft(build.view.pinKey, build.view.pinLabel, 1, 1);
            addLeft(build.view.undoKey, build.view.undoLabel, 3, 2);
            addLeft(build.view.completeKey, build.view.completeLabel, 1, 3);
            addLeft(build.view.confirmKey, build.view.confirmLabel, 0, 4);
            addLeft(build.view.detailsKey, build.view.detailsLabel, 1, 5);
        };
        rebuildLeftCaps();
        std::array<popup::BarCapText, 4> rightCaps{};
        std::array<std::size_t, 4> rightField{};
        std::size_t rightCount = 0;
        const auto rebuildRightCaps = [&]() {
            rightCount = 0;
            const auto addRight = [&](std::wstring_view key, std::wstring_view label,
                                      int yieldRank, std::size_t field) {
                if (!key.empty()) {
                    rightField[rightCount] = field;
                    rightCaps[rightCount++] = {key, label, yieldRank};
                }
            };
            // AW3: right yield ranks - Help first, then Shift+Enter, then
            // Actions; the primary is rank 0 and never yields.
            addRight(build.view.primaryKey, build.view.primaryLabel, 0, 0);
            addRight(build.view.shiftEnterKey, build.view.shiftEnterLabel, 2, 1);
            if (build.view.showMore) {
                addRight(build.view.moreKey, build.view.moreLabel, 3, 2);
            }
            // AF8: field 3 = Help (F1 cap, kind 10), next to Actions.
            addRight(build.view.helpKey, build.view.helpLabel, 1, 3);
        };
        rebuildRightCaps();
        // The funnel word always draws beside the glyph (U8), at any width.
        std::span<const popup::BarCapText> leftSpan(leftCaps.data(), leftCount);
        const bool hasStatus = !app.statusText.empty();
        // AE6: the spoken/estimated decision is caps-only at the full
        // list width — identical with or without a status sentence, so
        // cap homes never migrate when a sentence lands.
        const float effectiveW = listW;
        float leading = popup::commandBarMarginDip(factor);
        if (build.view.showFilter) {
            leading += popup::funnelAdvanceDip(factor) + 22.1f * factor +
                       popup::controlGapDip(factor);
        }
        const auto estimatedWidths = [&](std::span<const popup::BarCapText> caps,
                                         std::array<float, popup::kMaxBarCaps>& out) {
            for (std::size_t i = 0; i < caps.size(); ++i) {
                out[i] = popup::estimatedCapBlockDip(caps[i], factor);
            }
        };
        // AB6: NO estimate-drop for Shift+Enter either (the old drop
        // removed it before the wrap decision under an undo-promising
        // status, contradicting the AA1 wrap principle on the right
        // side). It now participates in the normal flow: anchored on
        // line 1 when wrapped, yielding unwrapped only per the shared
        // decideBarLayout order, and hidden only when even that cannot
        // hold it (the painter's measured Z2 verdict governs).
        // AA1: NO estimate-drop for left caps (the old Z7 Details drop
        // removed the cap before the painter ever saw it, so it vanished
        // unwrapped while Ctrl+D still worked). A left cap that yields
        // now flows through decideBarLayout: the estimator wraps on the
        // yield (wrap-on-yield) and the painter draws it on line 2; when
        // the measured widths actually fit it on line 1, Z2's feedback
        // redraws one-line with the cap shown.
        const std::span<const popup::BarCapText> rightSpan(rightCaps.data(), rightCount);
        // Z2: bar identity for matching a painter-measured wrap verdict.
        {
            const auto appendPart = [&](std::wstring_view part) {
                if (!build.signature.empty()) build.signature.push_back(L'\x1f');
                build.signature.append(part);
            };
            appendPart(build.view.primaryKey);
            appendPart(build.view.primaryLabel);
            appendPart(build.view.moreKey);
            appendPart(build.view.moreLabel);
            appendPart(build.view.deleteKey);
            appendPart(build.view.deleteLabel);
            appendPart(build.view.pinKey);
            appendPart(build.view.pinLabel);
            appendPart(build.view.undoKey);
            appendPart(build.view.undoLabel);
            appendPart(build.view.completeKey);
            appendPart(build.view.completeLabel);
            appendPart(build.view.confirmKey);
            appendPart(build.view.confirmLabel);
            appendPart(build.view.shiftEnterKey);
            appendPart(build.view.shiftEnterLabel);
            appendPart(build.view.detailsKey);
            appendPart(build.view.detailsLabel);
            appendPart(build.view.helpKey);
            appendPart(build.view.helpLabel);
            // AF2/Z2: the dimmed state is bar identity too (same label
            // text, inert drawing + non-actionable spoken hint).
            appendPart(build.view.deleteDimmed ? std::wstring_view(L"dimmed")
                                               : std::wstring_view{});
            // AL3/Z2: the drawn labels carry the `(hovered)` suffix, so it
            // enters the signature through them; the flag stays as direct
            // input too (a hover move that re-binds the caps is a new bar
            // identity even where a label happens to be unchanged).
            appendPart(actingHovered ? std::wstring_view(L"hovered")
                                     : std::wstring_view{});
            appendPart(build.offscreenLabel);
            appendPart(build.view.showFilter ? std::wstring_view(L"filter")
                                             : std::wstring_view{});
            appendPart(app.statusText);
            // Blocker 2 (pass-13 oracle): the painter measures with the
            // configured font, so font identity is part of the measured
            // verdict's identity — a runtime theme.font change must not
            // reuse a stale override. The text factor is included bit-
            // precisely, not rounded. (applySettings also clears the
            // override outright; this keeps the signature honest for any
            // other path that swaps fonts.)
            appendPart(app.settings.theme.font);
            build.signature.push_back(L'\x1f');
            build.signature += std::to_wstring(static_cast<int>(listW));
            build.signature.push_back(L'\x1f');
            {
                const std::uint32_t factorBits =
                    std::bit_cast<std::uint32_t>(factor);
                build.signature += std::to_wstring(factorBits);
            }
        }
        build.wrapped = popup::commandBarWraps(listW, factor, build.view.showFilter, true,
                                               leftSpan, rightSpan, app.statusText);
        // Z2: substitute the painter's measured verdict for this exact
        // bar (draw() records it when estimate and draw disagree).
        if (app.barWrapMeasureOverride >= 0 &&
            app.barWrapMeasureSignature == build.signature) {
            build.wrapped = app.barWrapMeasureOverride != 0;
        }
        build.view.wrapped = build.wrapped;
        // Final shown-set verdict in the bar's own wrap mode, for the
        // spoken hints: yielded caps are not spoken (V4), and in wrapped
        // mode the yielded left caps are spoken after line 1 (line 2).
        {
            std::array<float, popup::kMaxBarCaps> leftW{};
            std::array<float, popup::kMaxBarCaps> rightW{};
            estimatedWidths(leftSpan, leftW);
            estimatedWidths(rightSpan, rightW);
            const popup::BarLayoutDecision decision = popup::decideBarLayout(
                effectiveW, build.wrapped, leading, leftSpan,
                std::span<const float>(leftW.data(), leftCount), rightSpan,
                std::span<const float>(rightW.data(), rightCount),
                hasStatus ? popup::estimatedStatusWidthDip(app.statusText, factor) : 0.0f,
                hasStatus ? popup::estimatedStatusFloorDip(app.statusText, factor) : 0.0f,
                hasStatus, popup::commandBarMarginDip(factor),
                popup::commandCapGapDip(factor));
            for (std::size_t i = 0; i < decision.leftCount; ++i) {
                build.leftShownByField[leftField[i]] = decision.leftShown[i];
            }
            // AC6: carry the decision's stabilized line-2 order (span
            // indices -> builder fields) for the spoken hints.
            build.leftLine2Count = 0;
            for (std::size_t i = 0; i < decision.line2Count && build.leftLine2Count < 6;
                 ++i) {
                build.leftLine2Fields[build.leftLine2Count++] =
                    leftField[decision.line2Order[i]];
            }
            for (std::size_t i = 0; i < decision.rightCount; ++i) {
                build.rightShownByField[rightField[i]] = decision.rightShown[i];
            }
            // AE6: builder-sized total lines (caps + status own line)
            // for the painter height and desiredHeightDip. The Z2
            // signature already carries the status text + every cap
            // label, so a status flip is a new measured verdict.
            build.view.barLines = decision.barLines;
            build.decisionValid = true;
        }
    }
    return build;
}

// Command-bar hints folded into the Search node's HelpText (U2): the same
// assembled caps sighted users see, spoken as "Key Verb." units. Empty
// when no bar is drawn (compact-collapsed list), so AT hears only what is
// on screen. The status sentence is not repeated here: since AE7 it
// rides its own Status AT node (name = the sentence only; the Root
// description still carries it for pull clients), raised by
// notifyStatusChanged — helpText() no longer folds it in.
// Spoken set and order mirror the drawn bar (V4/X5): the painter records
// which cap kinds its most recent draw actually showed (and on which
// line), and this fold consumes that measured set — previous frame, so
// at most one frame of lag after a state change. Only before the first
// bar draw (no valid drawn set) does it fall back to the assembly-time
// estimated decision below. Yielded unwrapped caps are not drawn and
// stay silent; wrapped line-2 caps are drawn and spoken after line 1.
std::wstring barHintText(const AppState& app) {
    const bool listVisibleNow = popup::listVisible(
        app.settings.window.compact, app.appsMode, app.text.value());
    if (!app.moreMenuOpen && !listVisibleNow) return {};
    const bool showEmpty = popup::needsEmptyState(listVisibleNow, app.resultCount);
    const CommandBarBuild build = buildCommandBar(app, showEmpty);
    const render::CommandBarView& bar = build.view;
    std::wstring out;
    // AL3/X5: the drawn entry-acting labels carry the `(hovered)` suffix
    // themselves, so the spoken fold mirrors them verbatim — no separate
    // spoken-only append (AH5's split is superseded by user decision).
    const auto add = [&](std::wstring_view key, std::wstring_view label) {
        if (key.empty()) return;
        if (!out.empty()) out += L" ";
        out += key;
        std::wstring_view verb = label;
        if (!verb.empty() && verb.front() == L' ') verb.remove_prefix(1);
        if (!verb.empty()) {
            out += L" ";
            out += verb;
        }
        out += L".";
    };
    // Field order 0..5 = Del, Pin, Undo, Complete, Confirm, Details
    // (builder/draw order), cap kinds 3, 4, 5, 7, 8, 9; 0..3 right =
    // primary (1), Shift+Enter (6), more slot (2), Help (10, AF8).
    const auto drawnLine = [&](int kind) {
        if (app.gfx == nullptr || !app.gfx->painter.has_value()) return -1;
        return app.gfx->painter->drawnCapLine(kind);
    };
    const auto leftLine = [&](std::size_t field) {
        constexpr int kKinds[6] = {3, 4, 5, 7, 8, 9};
        const int drawn = drawnLine(kKinds[field]);
        if (drawn >= 0) return drawn;
        if (!build.decisionValid || build.leftShownByField[field]) return 1;
        return build.wrapped ? 2 : 0;
    };
    const auto rightShown = [&](std::size_t field) {
        constexpr int kKinds[4] = {1, 6, 2, 10};
        // AL11: the painter's latest measured draw dropped every
        // secondary right cap (AJ12 primary preservation) — never speak
        // one from the estimate or a previous frame, at any width.
        if (field != 0 && app.gfx != nullptr && app.gfx->painter.has_value() &&
            app.gfx->painter->secondaryRightDropped()) {
            return false;
        }
        const int drawn = drawnLine(kKinds[field]);
        if (drawn >= 0) return drawn > 0;
        return !build.decisionValid || build.rightShownByField[field];
    };
    const auto addField = [&](std::size_t field) {
        switch (field) {
        case 0:
            if (bar.deleteDimmed) {
                // AF2: spoken truthfully — the dimmed cap is named as
                // the no-op it is, never as an actionable Delete.
                if (!out.empty()) out += L" ";
                out += L"Del Delete text (nothing after cursor).";
            } else {
                add(bar.deleteKey, bar.deleteLabel);
            }
            break;
        case 1: add(bar.pinKey, bar.pinLabel); break;
        case 2: add(bar.undoKey, bar.undoLabel); break;
        case 3: add(bar.completeKey, bar.completeLabel); break;
        case 4: add(bar.confirmKey, bar.confirmLabel); break;
        default: add(bar.detailsKey, bar.detailsLabel); break;
        }
    };
    const auto addLeftLine = [&](int line) {
        for (std::size_t field = 0; field < 6; ++field) {
            if (leftLine(field) == line) addField(field);
        }
    };
    addLeftLine(1);
    if (rightShown(0)) add(bar.primaryKey, bar.primaryLabel);
    if (rightShown(1)) add(bar.shiftEnterKey, bar.shiftEnterLabel);
    if (bar.showMore && rightShown(2)) add(bar.moreKey, bar.moreLabel);
    if (rightShown(3)) add(bar.helpKey, bar.helpLabel);
    // AC6: line-2 caps speak in the drawn (yield-rank) order; any field
    // the painter put on line 2 that the estimated order did not foresee
    // (one-frame transient) follows in builder order, never dropped.
    {
        bool added[6]{};
        const auto tryAdd = [&](std::size_t field) {
            if (!added[field] && leftLine(field) == 2) {
                addField(field);
                added[field] = true;
            }
        };
        if (build.decisionValid) {
            for (std::size_t i = 0; i < build.leftLine2Count; ++i) {
                tryAdd(build.leftLine2Fields[i]);
            }
        }
        for (std::size_t field = 0; field < 6; ++field) tryAdd(field);
    }
    return out;
}

// AE2/AE7: the pane summary no longer folds into the Search HelpText —
// the pane's full text rides the Details node and the status sentence
// rides the Status node, so this summary helper is gone with the fold.

void stopCompactTimer(AppState& app);

// AG8b: keep the minute-aligned timestamp redraw timer in sync with what
// is actually drawn. Armed only while the popup is visible AND a drawn
// relative stamp is minute-granular; disarmed otherwise, so the popup
// still never renders at idle (one wake per minute, only when a stamp can
// tick). The one-shot timer re-arms from the next draw.
void syncTimestampTimer(AppState& app, std::uint64_t nextStampMs);
void syncCaretTimer(AppState& app); // AU9

void draw(AppState& app) {
    if (app.gfx == nullptr) return;
    // Buffers were shrunk to 1x1 on hide; restore real size before painting
    // a visible frame. Draws while hidden (startup, settings apply) keep the
    // shrunken buffers instead of re-expanding them.
    if (app.visible || (app.popup != nullptr && IsWindowVisible(app.popup)))
        gfx::restoreBuffers(*app.gfx);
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
    // AG8b: soonest ms until a drawn relative stamp changes (0 = none).
    std::uint64_t nextStampMs = 0;

    // Compact cold-open (U7): the collapsed search row is all a first-run
    // user sees, so its placeholder teaches the one verb beyond typing.
    const bool collapsedColdOpen = !app.moreMenuOpen && app.appsMode &&
        app.text.value().empty() &&
        !popup::listVisible(app.settings.window.compact, app.appsMode, app.text.value());
    const std::wstring_view placeholder = app.moreMenuOpen
        ? (app.moreMenuHelp ? L"Filter help..." : L"Filter actions...")
        : collapsedColdOpen
              ? coldOpenPlaceholder(app)
              : app.appsMode ? L"Search apps..." : L"Search clipboard...";
    // Leading glyph: mode glyph normally; the Fluent hamburger while the
    // menu is open (the Actions pill already names the context).
    const wchar_t glyph = app.moreMenuOpen ? static_cast<wchar_t>(0xE700)
                                           : (app.appsMode ? static_cast<wchar_t>(0xE721)
                                                           : static_cast<wchar_t>(0xE77F));
    render::PaletteView view;
    view.search.text = app.moreMenuOpen ? app.moreFilter.value() : app.text.value();
    view.search.placeholder = placeholder;
    // AI9: a live IME composition draws inline at the caret.
    view.search.composition = app.imeComposition;
    view.search.compositionCaret = app.imeCompositionCaret;
    view.search.caret = app.moreMenuOpen ? app.moreFilter.caret() : app.text.caret();
    // Y7.1: paint the menu filter's real selection (Shift+arrows/Ctrl+A
    // in the filter) instead of forcing a collapsed caret.
    view.search.selection = app.moreMenuOpen
        ? app.moreFilter.selection() : app.text.selection();
    // AF11(v): mirror the active-filter state in the search row glyph.
    // AJ12: the empty state hides the command-bar funnel (no results are
    // being filtered), so the search-row tint must agree instead of being
    // the third, contradicting cue.
    const bool emptyState =
        !app.moreMenuOpen &&
        popup::needsEmptyState(
            popup::listVisible(app.settings.window.compact, app.appsMode,
                               app.text.value()),
            app.resultCount);
    view.search.filtered =
        app.moreMenuOpen ? !app.moreFilter.value().empty()
                         : (!app.text.value().empty() && !emptyState);
    view.search.focused = app.focused;
    // AU9: the blink's on phase (solid whenever the blink is not running).
    view.search.caretVisible = app.caretVisible;
    view.search.glyph = glyph;
    view.search.ghost = app.moreMenuOpen ? L""
        : popup::ghostSuffix(app::ghostTitle(app), app.text.value());
    if (app.moreMenuOpen) {
        // Typed text filters the actions here, not the list: the row must
        // not present mode pills/Tab cap implying list search (Tab would
        // also close the menu, switch mode, and clear the query). A single
        // Actions pill names the context instead; the text area above
        // already shows the filter being edited.
        view.search.activeModeLabel = app.moreMenuHelp ? L"Help" : L"Actions";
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
    // AU12: the clear affordance belongs to the More menu's filter field -
    // the query field has none (owner decision: the Esc ladder is its clear
    // path). It exists exactly while the menu has filter text to clear (a
    // filter matching nothing otherwise leaves only manual deletion or Esc,
    // which closes the menu and discards it).
    view.search.showFilterClear =
        app.moreMenuOpen && !app.moreFilter.value().empty();
    const details_layout::Widths widths = popupWidths(app);
    // AR6: the search row is the popup's top band and spans list + pane.
    view.search.widthDip = static_cast<float>(widths.listDip + widths.paneDip);
    view.search.heightDip = popup::searchRowHeightDip(render::textScaleFactor());
    // AR4/AR8: pointer hover (DIP, -1 when outside) and held-thumb state
    // for the painter's hover cues; never layout.
    view.pointerXDip = app.pointerXDip;
    view.pointerYDip = app.pointerYDip;
    view.listThumbDragged = app.scrollDragActive;
    view.detailsThumbDragged = app.detailsScrollDragActive;
    view.firstVisibleRow = app.scrollOffset;
    view.totalRowCount = app.resultCount;
    view.selectedRow = app.selected;
    view.highContrast = highContrastActive() || app.demoHighContrast;
    view.dpi = app.dpi;

    view.details.show = widths.paneDip > 0;
    if (view.details.show) {
        // Absolute-index resolution via detailsDisplayIndex: the pane shows
        // the display entry (hovered row while hovering, else the
        // selected entry) even out of the
        // viewport — never "(empty)" for a valid selection.
        const int detailsIndex = detailsDisplayIndex(app);
        const clipboard::Entry* entry = nullptr;
        if (!app.appsMode && app.clipboard != nullptr && detailsIndex >= 0 &&
            static_cast<std::size_t>(detailsIndex) < app.results.size()) {
            entry = app.clipboard->EntryAt(app.results[detailsIndex].index);
        }
        const std::uint64_t clipboardRevision =
            app.clipboard != nullptr ? app.clipboard->revision() : 0;
        if (entry != app.detailsEntry || clipboardRevision != app.detailsEntryRevision) {
            // AJ12: the revision guard keeps the pointer cache honest (storage
            // can recycle an address), but a revision change alone must not
            // reset the pane scroll: key the scroll to the text identity and
            // keep it when the same entry is displayed through a new revision.
            const std::uint64_t entryHash =
                entry != nullptr ? util::textHash(entry->text) : 0;
            if (entryHash != app.detailsScrollEntryHash) {
                app.detailsScrollDip = 0;
                app.detailsScrollEntryHash = entryHash;
            }
            app.detailsEntry = entry;
            app.detailsEntryRevision = clipboardRevision;
            // AG8c/verifier: count code points once per displayed entry
            // (entries are immutable while displayed), not on every draw.
            app.detailsCodePointCount =
                entry != nullptr ? input::codePointCount(entry->text) : 0;
        }
        view.details.text = entry != nullptr ? entry->text : std::wstring_view{};
        view.details.label = L"Details";
        view.details.emptyLabel = L"(empty)";
        view.details.scrollDip = app.detailsScrollDip;
        view.details.widthDip = static_cast<float>(widths.paneDip);
        // AR6: the pane's wanted height BELOW the search band; the popup is
        // search + max(list content, pane), so this keeps today's height.
        view.details.heightDip =
            static_cast<float>(desiredHeightDip(app)) -
            popup::searchRowHeightDip(render::textScaleFactor());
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
            // Y7.5: whitespace-only text shows "(empty)" in the pane, so
            // its count reads 0 chars — label and count agree.
            // AG8c: count code points, not UTF-16 units - an astral
            // character is one visible char, not two.
            // AT6: a one-character entry reads "1 char", not "1 chars".
            const std::size_t charCount =
                popup::isWhitespaceOnlyText(entry->text)
                    ? std::size_t{0}
                    : app.detailsCodePointCount;
            footerCharCount = popup::charCountLabel(charCount);
            view.details.footerCharCount = footerCharCount;
            // Absolute time, unlike the row's relative timestamp beside it:
            // the pane footer answers "when was this copied" at a glance.
            footerCopied = clipboard::AbsoluteTime(entry->filetime, nowTicks);
            view.details.footerCopied = footerCopied;
        }
    }

    view.listVisible = !app.moreMenuOpen && popup::listVisible(
        app.settings.window.compact, app.appsMode, app.text.value());

    std::array<render::MenuRowView, popup::kMaxMoreActions> menuRows{};
    std::wstring menuItemLabel;
    if (app.moreMenuOpen) {
        for (std::size_t i = 0; i < app.moreCount && i < menuRows.size(); ++i) {
            menuRows[i] = render::MenuRowView{
                app.moreItems[i].label,
                i == app.moreSelected,
                app.moreItems[i].action == popup::MoreAction::HelpHeader};
        }
        view.menu.rows = menuRows.data();
        view.menu.rowCount = app.moreCount;
        // AD10: the renderer draws the visible viewport slice.
        view.menu.firstVisibleRow = app.moreScrollOffset;
        view.menu.visibleRowCount =
            menuVisibleCountFor(app, app.moreCount);
        view.menu.help = app.moreMenuHelp;
        if (app.moreMenuHelp) {
            // AD7/AF8: the band names the surface, not a row, and says
            // how help entries behave — they only close (Enter/Esc).
            menuItemLabel = L"Help \u2014 Enter/Esc closes";
            view.menu.itemLabel = menuItemLabel;
        } else if (moreMenuNamesItem(app)) {
            // The same title/preview the selected row shows, through the
            // trim-then-fallback helper: whenever the band predicate holds
            // the drawn label is non-empty, so the renderer's
            // itemLabel.empty() draw gate and every predicate-keyed
            // height/hit offset agree by construction.
            std::wstring_view name;
            if (app.appsMode) {
                if (const index::App* target = app::appAtResult(app, app.selected)) {
                    name = target->name;
                }
            } else if (app.clipboard != nullptr && app.selected < app.results.size()) {
                name = app.clipboard->PreviewAt(app.results[app.selected].index);
            }
            menuItemLabel = popup::forSelectedItemLabel(name);
            view.menu.itemLabel = menuItemLabel;
        }
    }

    std::array<render::ResultRowView, kMaxResults> rows{};
    // AE3: paint only the work-area-fitting rows (desiredHeightDip and
    // rowAtPoint share this count at text scales > 1).
    const std::size_t visible =
        std::min(fittingRowCount(app), rows.size());
    for (std::size_t i = 0; i < visible; ++i) {
        const fuzzy::Result* result = app::resultAtRow(app, i);
        if (result == nullptr) continue;
        const bool isSelected = i == app.selected - app.scrollOffset;
        if (app.appsMode) {
            const index::App* found = app::appAtRow(app, i);
            if (found == nullptr) continue;
            rows[i].title = found->name;
            rows[i].subtitle = appSubtitle(*found);
            rows[i].letterTile = true;
            if (view.listVisible && app.gfx != nullptr && app.gfx->iconLoader) {
                rows[i].icon = app.gfx->iconLoader
                                   ->Get(found->iconKey,
                                         popup::iconPixelSize(
                                             render::textScaleFactor(), app.dpi))
                                   .Get();
            }
        } else {
            const clipboard::Entry* entry = app::clipboardEntryAtRow(app, i);
            if (entry == nullptr || app.clipboard == nullptr) continue;
            rows[i].title = app.clipboard->PreviewAt(result->index);
            rows[i].kind = entry->kind;
            rows[i].pinned = entry->pinned;
            // AA7.4: the kind word rides beside the timestamp ("Text ·
            // just now") so sighted users need not decode the tile
            // glyph alone; the renderer reserves the whole stamp width
            // from the title (W2), kind prefix included.
            timestamps[i] = std::wstring(clipboard::KindLabel(entry->kind)) + L" \u00b7 " +
                            clipboard::RelativeTime(entry->filetime, nowTicks);
            // AG8b: the soonest minute tick among the drawn stamps arms the
            // one-shot redraw timer; 0 means no minute-granular stamp.
            {
                const std::uint64_t ms =
                    clipboard::RelativeTimeMsToNextChange(entry->filetime, nowTicks);
                if (ms != 0 && (nextStampMs == 0 || ms < nextStampMs)) nextStampMs = ms;
            }
            rows[i].timestampLabel = timestamps[i];
            rows[i].tailEllipsis = entry->kind == clipboard::ClipboardKind::Link ||
                                   entry->kind == clipboard::ClipboardKind::Path;
            // X2: Text/Code titles take a simple tail ellipsis too (the
            // timestamp reserve above already keeps it off the stamp);
            // Link/Path keep the tail-aware form. AT paths are unchanged.
            rows[i].simpleTailEllipsis =
                clipboard::UsesSimpleTailEllipsis(entry->kind);
        }
        rows[i].matched = result->matched;
        rows[i].matchedCount = result->matchedCount;
        rows[i].selected = isSelected;
        rows[i].hovered = static_cast<int>(i) == app.hoveredRow;
        if (isSelected && app.selectionAnimation.active()) {
            const float span = static_cast<float>(app.selectionFromRow) -
                               static_cast<float>(app.selectionToRow);
            rows[i].pillOffsetDip =
                span * popup::resultRowHeightDip(render::textScaleFactor()) * (1.0f - app.selectionAnimation.progress(nowMs));
        }
    }
    view.rows = rows.data();
    view.rowCount = visible;

    const SectionPlan sections = planSections(app);
    view.sections = sections.sections.data();
    view.sectionCount = sections.count;
    view.emptyLabel = currentEmptyLabel(app);
    view.showEmptyState = popup::needsEmptyState(view.listVisible, app.resultCount);
    // With no rows there is nothing to head or act on: no section header
    // above the empty label, and no selection-action hints in the command
    // bar. The status sentence still shows (e.g. after a clear-all). The
    // renderer derives the empty list height from sectionCount, and
    // desiredHeightDip mirrors this.
    if (view.showEmptyState) view.sectionCount = 0;
    auto barBuild = buildCommandBar(app, view.showEmptyState);
    view.commands = barBuild.view;
    view.status = app.statusText;
    // Only animation frames wait for the compositor. An input frame is drawn in
    // response to a keystroke and must reach the screen now, not one vblank
    // later, or posted keys queue behind the present (#58).
    const bool paced = app.showAnimation.active() || app.compactAnimation.active() ||
                       app.selectionAnimation.active();
    gfx::render(*app.gfx, view, paced);
    // Y5: clamp the STORED details offset to the measured maximum from
    // this draw (the renderer clamps display only), so a later wheel-up
    // responds immediately instead of traversing stored overshoot.
    if (app.gfx->painter) {
        app.detailsMaxScrollDip =
            view.details.show ? app.gfx->painter->detailsMaxScrollDip() : 0.0f;
        app.detailsScrollDip = popup::clampedDetailsScrollDip(
            app.detailsScrollDip, app.detailsMaxScrollDip);
    }
    // Z2: the painter just re-decided the bar layout with MEASURED widths.
    // When that verdict disagrees with the estimated verdict that sized
    // this window (false wrap = blank line 2 in a grown window; false
    // fit = caps vanishing unwrapped), record it keyed by this bar's
    // signature and redraw/reposition ONCE — the builder substitutes the
    // measured verdict for the estimate from now on for this signature,
    // so the second draw agrees and the signature guard stops any loop.
    // A custom theme.font is covered by construction (measured, not
    // estimated). Bounded: at most one extra draw per bar signature.
    if (app.gfx->painter && app.visible) {
        const int drawnWrapped = app.gfx->painter->drawnBarWrapped();
        if (drawnWrapped >= 0 &&
            popup::wrapVerdictMismatch(barBuild.wrapped, drawnWrapped != 0) &&
            app.barWrapMeasureSignature != barBuild.signature) {
            app.barWrapMeasureSignature = barBuild.signature;
            app.barWrapMeasureOverride = drawnWrapped;
            const int corrected = desiredHeightDip(app);
            if (app.compactAnimation.active() || app.compactTimerActive) {
                // Stop and snap any in-flight compact animation out at
                // the corrected height (its captured target is stale);
                // the explicit reposition below then owns the height.
                stopCompactTimer(app);
                app.compactAnimation.snap();
                app.compactToHeightDip = corrected;
            }
            reposition(app, corrected);
            draw(app);
        }
    }
    syncTimestampTimer(app, nextStampMs);
    syncCaretTimer(app);
}

// The visible half of a status sentence (#77): failures, did-nothing
// notices, confirmations and the clear-all arm prompt all share this
// line. `tapir.log` keeps the machine-readable line (`paste::failureText`,
// or the Win32 error behind a refused launch) for failures; this is the
// sentence the command bar shows. One line at a time: a new sentence
// replaces the old one instead of stacking.
// Disarms the clear-all arm-and-confirm prompt. Every status-clearing
// event funnels through clearStatus, so disarming there (and when a
// different sentence replaces the arm prompt) covers typed characters,
// mode switches, Esc-clear, hide and query-changing edits alike.
void disarmClearAll(AppState& app) noexcept {
    app.clearAllArmed = false;
    app.clearAllArmedCount = 0;
}

void setStatus(AppState& app, std::wstring_view text) {
    if (text.empty()) return;
    // AD8: any newer sentence supersedes a stashed hidden-invalidation
    // notice (show() copies it out and resets before calling, so the
    // application itself is not clobbered).
    app.pendingStatusOnShow.reset();
    // A sentence other than the live arm prompt ends the arm: the prompt
    // the user would confirm is no longer on screen.
    if (app.clearAllArmed &&
        text != status::clearAllArmSentence(app.clearAllArmedCount)) {
        disarmClearAll(app);
    }
    // A repeated identical sentence is not a no-op: it stays on screen
    // until a typed character, mode switch or hide clears it, so dropping
    // the repeat would leave that keypress with no fresh repaint and no
    // accessibility re-announcement. Only the store is skipped when the
    // text is unchanged; the notify + draw below still run.
    if (app.statusText != text) app.statusText.assign(text);
    ++app.statusRevision; // AD3: handler-set sentences survive dispatch
    if (app.popup == nullptr || !app.visible) return;
    // MSAA clients read the sentence as the client object's description; the
    // event is what tells an assistive client to read it again.
    notifyAccessibleEvent(app, EVENT_OBJECT_DESCRIPTIONCHANGE, CHILDID_SELF);
    draw(app);
    // Z1: UIA property-changed push (after the draw, so the spoken bar
    // hints in the new HelpText value reflect this frame's caps).
    notifyStatusChanged(app);
}

void clearStatus(AppState& app) {
    disarmClearAll(app);
    // AF4(a): a clear resets the raise dedupe, so the cleared value
    // (and a later identical set) always raise exactly once.
    app.statusRaiseLastValid = false;
    app.statusRaiseLastText.clear();
    app.statusRaiseRootValid = false;
    app.statusRaiseRootText.clear();
    if (app.statusText.empty()) return;
    app.statusText.clear();
    ++app.statusRevision; // AD3: see setStatus
    if (app.popup != nullptr && app.visible) {
        // Cleared sentences must be announced too (W12): mirror setStatus's
        // DESCRIPTIONCHANGE so AT clients drop the stale sentence.
        notifyAccessibleEvent(app, EVENT_OBJECT_DESCRIPTIONCHANGE, CHILDID_SELF);
        draw(app);
        notifyStatusChanged(app); // Z1: cleared value pushed too
    }
}

// AF4: classification at the clear-on-edit funnel. A query-changing
// edit clears only ClearOnEdit sentences (plain confirmations/prompts);
// failure-class (✕), undo-promising and pending-on-show sentences
// persist until the next action attempt sets its own sentence, Esc/
// dismiss clears, or a capture replaces a dead undo promise (X1).
bool statusClearsOnEdit(const AppState& app) noexcept {
    return popup::statusPersistence(app.statusText) ==
           popup::StatusPersistence::ClearOnEdit;
}

// AD3: after a Ctrl+Z TEXT-undo step (precedence unchanged, Z4), a live
// delete sentence must not be erased by the query-change status clear:
// re-set it with the tail naming the NEXT undo step now (rebuilt via
// popup::rebuildUndoStatusTail against the post-undo hasUndo truth).
// Only a sentence that PROMISED undo before the step and whose snapshot
// is still live is restored — a capture/restore in between wins (X1).
void restoreDeleteSentenceAfterTextUndo(AppState& app,
                                        std::wstring_view statusBefore) {
    if (app.moreMenuOpen || app.appsMode || app.clipboard == nullptr) return;
    if (!app.clipboard->HasUndoSnapshot()) return;
    if (!popup::statusPromisesUndo(statusBefore)) return;
    setStatus(app, popup::rebuildUndoStatusTail(statusBefore, app.text.hasUndo()));
}

// X1/Z4: a capture invalidates the undo snapshot (clipboard.cpp Push), so
// a status sentence promising "(Ctrl+Z to undo)" would lie until the next
// status-clearing event, and an armed clear-all prompt would name a
// stale count. Refresh both from the post-capture state (pure decision:
// popup::captureStatusAction). Runs on every captured update, visible
// or hidden; a re-arm updates the armed count before setStatus so the
// fresh prompt is recognized as the live arm sentence, not a replacement.
// Z4/AD8: when the capture kills a live undo promise, the replacing
// sentence says so ("the deletion can no longer be undone") instead of
// clearing silently. While hidden it is stashed (pendingStatusOnShow)
// and surfaces once on the next show — only the transition is judged
// there (see WM_CLIPBOARDUPDATE), never the stale sentence itself.
void refreshStatusAfterCapture(AppState& app) {
    if (app.clipboard == nullptr) return;
    std::size_t unpinned = 0;
    for (const clipboard::Entry& entry : app.clipboard->Entries()) {
        if (!entry.pinned) ++unpinned;
    }
    switch (popup::captureStatusAction(app.clearAllArmed, app.clearAllArmedCount,
                                       unpinned, app.statusText,
                                       app.clipboard->HasUndoSnapshot())) {
    case popup::CaptureStatusAction::ClearStatus:
        // The live "(Ctrl+Z to undo)" promise just died with the snapshot:
        // replace it with the truthful notice (Z4), never silent clearing.
        if (app.visible) {
            setStatus(app, status::undoInvalidatedByCapture());
        } else {
            // AD8: hidden invalidation is not dropped silently — stash
            // the sentence so the first show surfaces it once. The stale
            // sentence itself still clears now (never resurrect it).
            clearStatus(app);
            app.pendingStatusOnShow = status::undoInvalidatedByCapture();
        }
        break;
    case popup::CaptureStatusAction::DisarmClearAll:
        clearStatus(app);
        break;
    case popup::CaptureStatusAction::RearmClearAll:
        app.clearAllArmed = true;
        app.clearAllArmedCount = unpinned;
        setStatus(app, status::clearAllArmSentence(unpinned));
        break;
    case popup::CaptureStatusAction::Keep:
        break;
    }
}

constexpr UINT_PTR kCompactTimerId = 2;
constexpr UINT_PTR kSelectionTimerId = 6;
constexpr UINT_PTR kReloadTimerId = 3;
constexpr UINT_PTR kHistorySaveTimerId = 4;
constexpr UINT_PTR kIndexRebuildTimerId = 7;
// AG8b: one-shot minute alignment so open relative timestamps ("just now",
// "5 minutes ago") tick without a render loop - armed only while visible
// and only when a drawn stamp is minute-granular.
constexpr UINT_PTR kTimestampTimerId = 8;
// AU9: one-shot caret blink step (same shape as the timestamp timer): armed
// only while the caret can be seen, killed when it fires, re-armed by the
// redraw it causes. Never a frame loop, never while hidden/unfocused/demo.
constexpr UINT_PTR kCaretTimerId = 5;
constexpr UINT kCaretBlinkMs = 530;
constexpr UINT kFrameIntervalMs = 16;

// Triggering-source tags stamped onto each rebuild (see indexwatch::formatRebuildLine).
constexpr std::string_view kRebuildSourceAppsFolder = "appsfolder";
constexpr std::string_view kRebuildSourceStartMenu = "startmenu";
constexpr std::string_view kRebuildSourceStaleOnShow = "stale-on-show";
constexpr std::string_view kRebuildSourceTray = "tray";
constexpr std::string_view kRebuildSourceUnknown = "unknown";
constexpr UINT kReloadDebounceMs = 300;
constexpr UINT kHistorySaveDebounceMs = 500;

void syncTimestampTimer(AppState& app, std::uint64_t nextStampMs) {
    if (app.popup == nullptr) return;
    const bool wanted = app.visible && nextStampMs != 0;
    if (!wanted) {
        if (app.timestampTimerActive) {
            KillTimer(app.popup, kTimestampTimerId);
            app.timestampTimerActive = false;
        }
        return;
    }
    // Age-aligned by the caller (clipboard::RelativeTimeMsToNextChange), so
    // the wake lands exactly when a visible stamp flips - not at a wall-clock
    // boundary that may be up to a minute early or late.
    const auto delay = static_cast<UINT>(
        std::clamp<std::uint64_t>(nextStampMs, 250ull, 60'000ull));
    if (SetTimer(app.popup, kTimestampTimerId, delay, nullptr) != 0) {
        app.timestampTimerActive = true;
    }
}

// AU9: arm the one-shot caret blink only while the caret can actually be
// seen - popup visible, window focused, not a demo capture (demo stays
// deterministic with a solid caret). Anything else kills it and leaves the
// caret solid, so no timer runs while idle/hidden/unfocused.
// AY6 (AX7 follow-through): a ranged selection hides the caret (the wash is
// its stand-in) except during an IME composition, so the blink chain stops
// there too instead of ticking for a caret that never draws. The active
// field is the query, or the menu filter while the menu is open.
void syncCaretTimer(AppState& app) {
    if (app.popup == nullptr) return;
    const input::TextBuffer& field = app.moreMenuOpen ? app.moreFilter : app.text;
    const bool caretWouldDraw =
        app.composing || field.selection().first == field.selection().second;
    const bool wanted = app.visible && app.focused && !app.demoMode && caretWouldDraw;
    if (!wanted) {
        if (app.caretTimerActive) {
            KillTimer(app.popup, kCaretTimerId);
            app.caretTimerActive = false;
        }
        app.caretVisible = true;
        return;
    }
    if (app.caretTimerActive) return;
    if (SetTimer(app.popup, kCaretTimerId, kCaretBlinkMs, nullptr) != 0) {
        app.caretTimerActive = true;
    }
}

// AU9: input restarts the blink on its visible phase, so the caret is never
// dark right after a keystroke or a click that moved it.
void resetCaretBlink(AppState& app) {
    if (app.caretTimerActive && app.popup != nullptr) {
        KillTimer(app.popup, kCaretTimerId);
        app.caretTimerActive = false;
    }
    app.caretVisible = true;
}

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
    // AO13: only an adjacent-row move animates. The pill is clipped to the
    // selected row's band, so a multi-row jump (paging) spent most of its
    // travel clipped away and read as a late wipe; snap those instead.
    if (!popup::selectionSlideAdjacent(fromRow, toRow) || app.popup == nullptr ||
        !motionAllowed(app)) {
        return;
    }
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
    const int before = popup::slideVisibleRow(app.selected, app.scrollOffset);
    const std::size_t beforeSelected = app.selected;
    const std::size_t beforeScroll = app.scrollOffset;
    app::moveSelection(app, delta);
    const int after = popup::slideVisibleRow(app.selected, app.scrollOffset);
    if (app.scrollOffset != beforeScroll) notifyStructureChanged(app);
    // AC9a: keyboard-driven — announce even if the row ends offscreen.
    if (app.selected != beforeSelected) notifyAccessibleSelection(app, true);
    // Sliding needs both endpoints on screen; an offscreen endpoint (after
    // a wheel scroll) would underflow the row math — skip the slide.
    if (before >= 0 && after >= 0) {
        beginSelectionSlide(app, static_cast<std::size_t>(before),
                            static_cast<std::size_t>(after));
    }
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

// Runs one rebuild on the index worker, tagged with what triggered it.
void triggerIndexRebuild(AppState& app, std::string_view source, bool feedback = false) {
    if (app.demoMode || app.appIndex == nullptr) return;
    if (source.empty()) source = kRebuildSourceUnknown;
    app.appIndex->Refresh(app.settings, app.popup, kIndexReadyMessage, feedback, source);
}

// Everything that wants a re-enumerated app index funnels through this timer, so
// a burst of triggers collapses into one build. The Start-menu watcher and the
// shell:AppsFolder notification path use different delays; whichever fires
// first arms the timer, and a later trigger may only push it back while the
// burst cap allows (see indexwatch::appsFolderDebounceDelayMs).
void scheduleIndexRebuild(AppState& app, UINT delayMs, std::string_view source) {
    if (app.popup == nullptr) return;
    // Source tag for the rebuild this trigger schedules; the last trigger wins
    // when several sources share one pending rebuild.
    app.rebuildSource.assign(source.empty() ? kRebuildSourceUnknown : source);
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
        triggerIndexRebuild(app, source);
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
                         tapir::indexwatch::appsFolderDebounceDelayMs(elapsed),
                         kRebuildSourceAppsFolder);
}

void refreshMoreMenu(AppState& app) {
    if (!app.moreMenuOpen) return;
    // AD10: keep the viewport clamped and the selected row inside it
    // (any selection move — keys, hover, Select — scrolls it into view).
    const auto ensureMenuVisible = [&]() {
        if (app.moreCount > 0) {
            const std::size_t visible =
                menuVisibleCountFor(app, app.moreCount);
            app.moreScrollOffset =
                popup::wheelScrollOffset(app.moreCount, visible,
                                         app.moreScrollOffset, 0);
            app.moreScrollOffset = popup::ensureSelectionVisible(
                app.moreSelected, app.moreScrollOffset, visible,
                app.moreCount);
        } else {
            app.moreScrollOffset = 0;
        }
    };
    if (app.moreMenuHelp) {
        // AB1: the help list (chord explanations), filtered like actions.
        app.moreCount = popup::filterHelpItems(app.moreFilter.value(), app.moreItems);
        if (app.moreSelected >= app.moreCount) {
            app.moreSelected = app.moreCount > 0 ? app.moreCount - 1 : 0;
        }
        // AG8e: captions are never the highlight - step onto an entry.
        if (app.moreCount > 0) {
            app.moreSelected = static_cast<std::size_t>(popup::menuStepIndex(
                std::span<const popup::MoreItem>(app.moreItems.data(), app.moreCount),
                static_cast<int>(app.moreSelected), 0));
        }
        ensureMenuVisible();
        return;
    }
    app.moreCount = popup::filterMoreActions(app.appsMode, moreTargetIsPackaged(app),
                                             app.selected < app.resultCount,
                                             app.moreFilter.value(), app.moreItems);
    // Display labels name the action that will happen; filtering above
    // already matched against the static "Pin / Unpin" label, so both
    // spellings keep finding the item.
    for (std::size_t i = 0; i < app.moreCount; ++i) {
        if (app.moreItems[i].action == popup::MoreAction::TogglePin) {
            app.moreItems[i].label = popup::pinMenuLabel(targetPinned(app));
        }
    }
    // Clear-all exists only while something unpinned would be removed;
    // its label carries the live count. Filtering already matched the
    // static "Delete all unpinned" label above.
    if (!app.appsMode && app.clipboard != nullptr) {
        std::size_t unpinned = 0;
        for (const clipboard::Entry& entry : app.clipboard->Entries()) {
            if (!entry.pinned) ++unpinned;
        }
        for (std::size_t i = 0; i < app.moreCount; ++i) {
            if (app.moreItems[i].action != popup::MoreAction::ClearAllUnpinned) continue;
            if (unpinned == 0) {
                for (std::size_t j = i + 1; j < app.moreCount; ++j) {
                    app.moreItems[j - 1] = app.moreItems[j];
                }
                --app.moreCount;
            } else {
                app.moreClearLabel =
                    L"Delete all unpinned (" + std::to_wstring(unpinned) + L")";
                app.moreItems[i].label = app.moreClearLabel;
            }
            break;
        }
    }
    if (app.moreSelected >= app.moreCount) {
        app.moreSelected = app.moreCount > 0 ? app.moreCount - 1 : 0;
    }
    ensureMenuVisible();
}

void onContentChanged(AppState& app);

// AB1: `help` opens the chord-explanation list in the same menu surface.
void openMoreMenu(AppState& app, bool help = false) {
    app.moreMenuOpen = true;
    app.moreMenuHelp = help;
    // AA7.6: programmatic reset — assign (no undo push), so a later
    // Ctrl+Z cannot resurrect a filter the user never typed this
    // session. (User edits like Esc-clear-search keep clear().)
    app.moreFilter.assign(L"");
    app.moreSelected = 0;
    app.moreScrollOffset = 0;
    app.hoveredRow = -1;
    refreshMoreMenu(app);
    // AU1: the height sync lives HERE so every caller gets it - the menu card
    // plus its command bar is taller than the list, and the call-site syncs
    // (cap click, help cap, demo probe) missed the right-click path entirely,
    // clipping the bar below the window. onContentChanged draws and resizes.
    onContentChanged(app);
    // A painted popup has no HMENU to raise the system menu events. Raise
    // the UIA events on the Menu element itself, then the structure change
    // and the first item's selection (uia-search-menu.md §6):
    //
    //   REORDER(CREATE/SHOW) -> MenuOpened -> Selection(item 1)
    notifyStructureChanged(app);
    notifyMenuOpened(app);
    notifyMenuItemSelected(app);
}

void onContentChangedRaw(AppState& app);

void onContentChanged(AppState& app) {
    const std::uint64_t beforeRevision = app.resultsRevision;
    onContentChangedRaw(app);
    // Events are raised only after the query/result mutation has been rendered.
    if (app.resultsRevision != beforeRevision) {
        notifyStructureChanged(app);
        notifyAccessibleSelection(app);
    }
}

void onContentChangedRaw(AppState& app) {
    refreshMoreMenu(app);
    snapShow(app);
    app::refreshResults(app);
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
    // absolute result indices, so keep only the headers inside the drawn
    // window, rebased on scrollOffset (W4 — the same pure planning the
    // height reserve and the renderer use).
    const std::size_t rowCount = std::min(fittingRowCount(app), kMaxResults);
    std::array<std::size_t, 2> firstRows{};
    const std::size_t sectionCount = sectionFirstRows(plan, firstRows);
    std::array<std::size_t, 2> headerRows{};
    const std::size_t headerCount = popup::visibleSectionHeaderRows(
        std::span<const std::size_t>(firstRows.data(), sectionCount),
        app.scrollOffset, rowCount, headerRows);
    return popup::resultRowAtY(
        yDip, rowCount,
        std::span<const std::size_t>(headerRows.data(), headerCount),
        popup::searchRowHeightDip(render::textScaleFactor()), popup::sectionHeaderHeightDip(render::textScaleFactor()),
        popup::resultRowHeightDip(render::textScaleFactor()));
}

// AR4/AR8: the hover-sensitive targets under a point (mode pill slot, cap
// kind, menu filter clear button, list/details thumb). WM_MOUSEMOVE repaints
// only when this set changes, so pointer motion alone never redraws the popup.
struct PointerHoverKey {
    int pill = -1;
    int cap = -1;
    bool clear = false;
    bool listThumb = false;
    bool detailsThumb = false;
    bool operator==(const PointerHoverKey&) const = default;
};

PointerHoverKey pointerHoverAt(const AppState& app, float xDip, float yDip) {
    PointerHoverKey key;
    if (app.gfx == nullptr || !app.gfx->painter || xDip < 0.0f || yDip < 0.0f) {
        return key;
    }
    const render::Painter& painter = *app.gfx->painter;
    // AX6: the pill entry keys the repaint on the DRAWN pill (the hover cue's
    // extent); the 32 DIP band stays the click/hand target in modePillAt.
    key.pill = painter.modePillCueAt(xDip, yDip);
    key.clear = painter.filterClearButtonAt(xDip, yDip);
    key.cap = painter.capAt(xDip, yDip);
    const auto overThumb = [&](const render::ScrollThumbInfo& thumb) {
        // Same forgiving band the press hit-test uses (6 DIP each side).
        return thumb.shown && xDip >= thumb.leftDip - 6.0f &&
               xDip <= thumb.leftDip + thumb.widthDip + 6.0f &&
               yDip >= thumb.topDip && yDip <= thumb.topDip + thumb.heightDip;
    };
    key.listThumb = overThumb(painter.scrollThumb());
    key.detailsThumb = overThumb(painter.detailsThumb());
    return key;
}

// Y4: shared AT point-mapping bands (popup::atPointTarget) fed with the
// live geometry, consumed by both the MSAA accHitTest and the UIA
// ElementProviderFromPoint so the two APIs map points identically:
// pane -> selected row even offscreen, right-bounded to the window,
// empty-state label points -> Root, menu-closed pane mapping only.
popup::AtPointBands atPointBandsFor(const AppState& app, float xDip,
                                    float yDip) {
    const details_layout::Widths widths = popupWidths(app);
    const bool listShown = !app.moreMenuOpen &&
        popup::listVisible(app.settings.window.compact, app.appsMode,
                           app.text.value());
    popup::AtPointBands bands;
    bands.xDip = xDip;
    bands.yDip = yDip;
    bands.listWidthDip = static_cast<float>(widths.listDip);
    bands.paneWidthDip = static_cast<float>(widths.paneDip);
    bands.searchHeightDip =
        popup::searchRowHeightDip(render::textScaleFactor());
    bands.detailsShown = detailsShown(app);
    // AD9: the pane carries a displayed entry (hovered while hovering,
    // else the selection) — pane points target THAT row.
    bands.hasSelection = detailsDisplayIndex(app) >= 0;
    bands.emptyState = popup::needsEmptyState(listShown, app.resultCount);
    bands.menuOpen = app.moreMenuOpen;
    // Z8.4/K4: live window bottom so below-window points map to Root in
    // both APIs (the shared bands gate); falls back to the desired
    // height before the popup has a client rect.
    RECT client{};
    if (app.popup != nullptr && GetClientRect(app.popup, &client)) {
        const float scale = static_cast<float>(app.dpi) / 96.0f;
        bands.windowHeightDip =
            scale > 0.0f ? static_cast<float>(client.bottom - client.top) / scale : 0.0f;
    } else {
        bands.windowHeightDip = static_cast<float>(desiredHeightDip(app));
    }
    return bands;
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
    // AG8a: a snapped show is a finished show - the fade must not leave
    // the composition visual stuck at a partial opacity.
    if (app.gfx != nullptr) gfx::setVisualState(*app.gfx, 1.0f, 0.0f);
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
    // AG8a: the spec's show motion is fade-in PLUS a slight rise. The
    // rise moves the window (above); the fade rides the DirectComposition
    // visual's opacity - a compositor property change with no redraw, so
    // render-on-demand is untouched (the hide path still trims).
    gfx::setVisualState(*app.gfx, progress, 0.0f);
    if (!app.showAnimation.update(now)) {
        stopShowTimer(app);
        setWindowTop(app, app.showFinalPos.y);
        gfx::setVisualState(*app.gfx, 1.0f, 0.0f);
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
    // Blocker 2 (pass-13 oracle): any settings apply (font, theme, text
    // metrics inputs) invalidates the painter-measured bar verdict, so
    // the next draw re-measures instead of reusing a stale override.
    // Once-per-signature bound intact: draw() re-records at most one
    // correction for the new signature.
    app.barWrapMeasureOverride = -1;
    app.barWrapMeasureSignature.clear();
    if (app.demoMode) {
        if (app.gfx != nullptr) gfx::applySettings(*app.gfx, app.popup, app.settings);
        applyTooltipTheme(app);
        snapActive(app);
        app::refreshResults(app);
        notifyStructureChanged(app);
        reposition(app, desiredHeightDip(app));
        refreshSize(app);
        return;
    }
    hotkey::unregisterHotkey(app.popup, app.hotkeyId);
    const auto combo = hotkey::parse(app.settings.general.hotkey);
    bool registered = combo && hotkey::registerHotkey(app.popup, app.hotkeyId, *combo);
    if (registered) {
        app.activeHotkey = app.settings.general.hotkey;
    } else {
        // AH3: a rejected new hotkey must not leave the launcher with none.
        // Restore the previous registration and say what actually happened.
        bool restored = false;
        if (!app.activeHotkey.empty()) {
            if (const auto previous = hotkey::parse(app.activeHotkey)) {
                restored = hotkey::registerHotkey(app.popup, app.hotkeyId, *previous);
            }
        }
        std::wstring message = std::wstring(kAppName) + L": the hotkey " +
                               app.settings.general.hotkey;
        if (!combo.has_value()) {
            message += L" is not a valid hotkey. ";
        } else {
            message += L" is already in use by another application. ";
        }
        if (restored) {
            message += L"The previous hotkey " + app.activeHotkey + L" stays active. ";
        } else {
            // D1: nothing is registered now - clear the stale text so the
            // next apply does not try to "restore" a registration that is gone.
            app.activeHotkey.clear();
            message += L"No hotkey is registered now. ";
        }
        message += L"Pick another one in Settings (tray icon) or config.toml.";
        MessageBoxW(nullptr, message.c_str(), kAppName.data(), MB_OK | MB_ICONWARNING);
    }
    tapir::util::startup::applyFromSettings(app.settings.general.startWithWindows);
    // Config wins on reload: the runtime details toggle (menu action)
    // re-seeds from the config value here.
    app.detailsOpen = app.settings.window.detailsPane;
    if (app.clipboard != nullptr) {
        app.clipboard->ApplyLimits(app.settings.history);
        scheduleHistorySave(app);
    }
    if (app.appIndex != nullptr) {
        app.appIndex->Restart(app.settings, app.popup, kIndexReadyMessage);
    }
    if (app.gfx != nullptr)     gfx::applySettings(*app.gfx, app.popup, app.settings);
    applyTooltipTheme(app);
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

// AJ5: returns an empty string on success, else the user-facing reason the
// Settings edits could not be applied (the dialog stays open and shows it).
std::wstring commitConfig(AppState& app, std::span<const config_writer::Value> values) {
    if (app.demoMode) return {};
    const std::wstring path = util::config::configPath();
    const std::string original = readConfigText(path);
    const std::string patched = config_writer::patch(original, values);
    const auto loaded = config::parse(patched);
    if (!loaded.valid) {
        diagnostics::append(util::config::logPath(), "refusing invalid config write");
        return L"Could not save: the edited settings would produce an invalid config.";
    }
    app.selfWritePending = true;
    app.configWatcher.acknowledge();
    if (!writeConfigText(path, patched)) {
        app.selfWritePending = false;
        diagnostics::append(util::config::logPath(), "config write failed");
        return L"Could not write config.toml - check the folder's permissions.";
    }
    if (loaded.settings.privacy.encryptHistory != app.settings.privacy.encryptHistory) {
        const bool backedUp = CopyFileW(util::config::historyPath().c_str(),
                                        util::config::historyBackupPath().c_str(), FALSE) != FALSE;
        const bool converted = backedUp &&
            history_store::Save(loaded.settings.privacy.encryptHistory, history_store::Load());
        if (!converted) {
            // AL14/B-R5: the revert write's result is honored — never
            // assert "reverted" for a write that may have failed.
            if (writeConfigText(path, original)) {
                app.configWatcher.acknowledge();
                app.selfWritePending = true;
                diagnostics::append(util::config::logPath(),
                                    "history encryption conversion failed; config reverted");
                return L"Could not convert history encryption; the config was reverted.";
            }
            // The revert itself failed: the file still holds the patched
            // setting. Say so plainly (and leave selfWritePending false so
            // the watcher reloads what is actually on disk).
            app.selfWritePending = false;
            diagnostics::append(
                util::config::logPath(),
                "history encryption conversion failed; config revert ALSO failed\n");
            return L"Could not convert history encryption, and the config "
                   L"could not be reverted either - check config.toml.";
        }
    }
    app.settings = loaded.settings;
    applySettings(app);
    tray::setAnimationsChecked(app.settings.general.animations);
    return {};
}

std::wstring onSettingsDone(const settings::Result& result) {
    AppState* app = g_settingsOwner;
    if (app == nullptr) return {};
    if (!result.ok) return {};
    return commitConfig(*app, result.values);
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
        if (dest == nullptr) {
            GlobalFree(memory);
            CloseClipboard();
            return false;
        }
        memcpy(dest, text.c_str(), bytes);
        GlobalUnlock(memory);
        // AE12: a refused SetClipboardData is a failure the callers
        // already report (copyFailure) — never claim success, and free
        // the block the clipboard did not take ownership of.
        if (SetClipboardData(CF_UNICODETEXT, memory) == nullptr) {
            GlobalFree(memory);
            CloseClipboard();
            return false;
        }
        CloseClipboard();
        return true;
    }
    return false;
}

// AE12/AF11(iii): distinguishes "clipboard unavailable" (locked after
// retries, no CF_UNICODETEXT format, or unreadable data — std::nullopt,
// the edit is a NO-OP with a failure sentence) from genuinely empty
// text (a present format holding ""). AF11(iii): with a live selection
// the empty replace is ALSO a no-op (+ plain "Clipboard is empty"
// notice) — it would silently destroy the selected query/filter text;
// with a collapsed caret replace("") is already a no-op.
std::optional<std::wstring> pasteFromClipboard(HWND hwnd) {
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (!OpenClipboard(hwnd)) {
            Sleep(30);
            continue;
        }
        HANDLE data = GetClipboardData(CF_UNICODETEXT);
        std::optional<std::wstring> result;
        if (data != nullptr) {
            const wchar_t* src = static_cast<const wchar_t*>(GlobalLock(data));
            if (src != nullptr) {
                result = std::wstring(src);
                GlobalUnlock(data);
            }
        }
        CloseClipboard();
        return result;
    }
    return std::nullopt;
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

// AH9: claiming the foreground is a request Windows can refuse (the
// caller must already own the foreground). Verify it with the same
// bounded message-waiting polls the paste path uses, and fall back to the
// documented AttachThreadInput workaround when the direct call lost. The
// caller records the verified result instead of assuming focus.
bool claimForeground(HWND popup) {
    if (popup == nullptr) return false;
    const auto focusedNow = [&]() {
        return GetForegroundWindow() == popup && targetHasFocus(popup);
    };
    const auto waitForFocus = [&]() {
        for (int attempt = 0; attempt < 4 && !focusedNow(); ++attempt) {
            MsgWaitForMultipleObjects(0, nullptr, FALSE, kFocusPollSliceMs, QS_ALLINPUT);
            drainMessages();
        }
        return focusedNow();
    };
    if (!focusedNow()) SetForegroundWindow(popup);
    if (waitForFocus()) return true;
    const HWND foreground = GetForegroundWindow();
    const DWORD popupThread = GetWindowThreadProcessId(popup, nullptr);
    const DWORD foregroundThread =
        foreground != nullptr ? GetWindowThreadProcessId(foreground, nullptr) : 0;
    if (foregroundThread == 0 || foregroundThread == popupThread) return focusedNow();
    ThreadAttach attach;
    attach.attach(popupThread, foregroundThread);
    SetForegroundWindow(popup);
    const bool claimed = waitForFocus();
    attach.detach();
    return claimed;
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
    std::wstring copiedPreview;
    if (app.clipboard != nullptr && app.selected < app.resultCount) {
        entry = app.clipboard->EntryAt(app.results[app.selected].index);
        // Copy before the flow runs: the CopyOnly success sentence names the
        // entry by this preview, as the row shows it.
        if (entry != nullptr) {
            copiedPreview = app.clipboard->PreviewAt(app.results[app.selected].index);
        }
    }
    if (entry == nullptr) {
        OutputDebugStringA("tapir: paste failed - no selected clipboard item\n");
        diagnostics::append(util::config::logPath(),
                            "tapir: paste failed - no selected clipboard item\n");
        setStatus(app, status::pasteNothingSelected());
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
            // failed paste would be silent on screen. A refused clipboard
            // write on the CopyOnly path is a failed copy, not a paste.
            setStatus(app, mode == paste::Mode::CopyOnly &&
                                   flow.failure() == paste::Failure::WriteFailed
                               ? std::wstring_view(status::copyFailure())
                               : status::pasteFailure(flow.failure()));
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
        // AN9: return in place, without replaying the slide/fade - the
        // popup was hidden only moments ago by this same flow's first
        // step, and re-animating it reads as a second, separate opening
        // (hide -> flash -> animate-in whiplash). The hide itself cannot
        // be smoothed away: the target must hold the foreground for the
        // paste attempt, and show()'s verified claim (never keyless)
        // runs unchanged on this path too.
        show(app, /*animate=*/false);
        app.previous = savedTarget;
    } else if (mode == paste::Mode::CopyOnly) {
        // CopyOnly never hid the popup, so the confirmation shows in place
        // (a successful Paste stays hidden: the paste already happened).
        setStatus(app, status::copiedEntry(copiedPreview));
    }
}

void openSelected(AppState& app) {
    if (app.demoMode) return;
    std::wstring reason;
    DWORD errorCode = 0;
    if (app::launchSelected(app, reason, &errorCode)) {
        hide(app);
        return;
    }
    const bool noTarget = reason.empty();
    if (noTarget) reason = L"the target went away";
    const std::wstring line = L"tapir: launch failed - " + reason + L"\n";
    OutputDebugStringW(line.c_str());
    diagnostics::append(util::config::logPath(), util::wideToUtf8(line));
    // Per-cause sentence (the detailed reason stays in the log above):
    // file-not-found family means gone, everything else was refused.
    if (noTarget) {
        setStatus(app, status::launchFailure());
    } else if (errorCode == ERROR_FILE_NOT_FOUND || errorCode == ERROR_PATH_NOT_FOUND ||
               errorCode == 0x80070002u || errorCode == 0x80070003u) {
        setStatus(app, status::launchFailureGone());
    } else {
        setStatus(app, status::launchFailureRefused());
    }
}

void activateSelected(AppState& app, bool copyOnly, int target) {
    if (app.pasteActive) return;
    if (app.demoMode) return;
    // AH2: the caller passes its target (caps: hovered row; keys: the
    // keyboard selection). The flows read app.selected, so point it at the
    // target for the duration and restore afterwards (hover alone never
    // moves the selection; a click selects first and passes that row).
    const std::size_t savedSelected = app.selected;
    if (target >= 0) app.selected = static_cast<std::size_t>(target);
    if (!app.appsMode) {
        runPasteFlow(app, copyOnly ? paste::Mode::CopyOnly : paste::Mode::Paste);
    } else {
        openSelected(app);
    }
    app.selected = savedSelected < app.resultCount ? savedSelected
                                                   : (app.resultCount > 0
                                                          ? app.resultCount - 1
                                                          : 0);
}

// AA4/AC3: keyboard Enter (and the primary bar cap, which runs the same
// handler) on a wheel-scrolled-offscreen selection scrolls it into
// view WITHOUT activating; the next Enter (now visible) activates.
// Returns true when it scrolled. Mouse row clicks stay direct (the row
// clicked is visible by construction); UIA Invoke and MSAA DoDefault go
// through this same funnel (AC3) — first Invoke scrolls + confirms,
// second activates. `copyOnly` names the copy verb in the confirmation
// sentence for the Shift+Enter/Copy paths (AC11 B(e)).
bool scrollSelectionIntoViewIfOffscreen(AppState& app, bool copyOnly, int target) {
    if (app.moreMenuOpen || app.resultCount == 0 || target < 0) return false;
    // AH2: judge the target the caller acts on (a key: the keyboard
    // selection, even while a row is hovered; a cap click: the hovered
    // row, visible by construction, so it activates directly).
    const std::size_t index = static_cast<std::size_t>(target);
    const std::size_t visible = app::visibleRowCount(app);
    if (!popup::enterShouldScrollSelectionIntoView(index, app.scrollOffset,
                                                   visible, app.resultCount)) {
        return false;
    }
    app.selected = index;
    app.scrollOffset = popup::ensureSelectionVisible(
        index, app.scrollOffset, visible, app.resultCount);
    app.hoveredRow = -1;
    // AB5: say what just happened (the first Enter only scrolled) — one
    // confirmation sentence through the shared setStatus/Z1 funnel,
    // naming the entry like the offscreen cap label does.
    const std::wstring_view name = [&]() -> std::wstring_view {
        if (index >= app.resultCount) return {};
        if (app.appsMode) {
            const index::App* found = app::appAtResult(app, index);
            return found != nullptr ? std::wstring_view(found->name) : std::wstring_view{};
        }
        if (app.clipboard != nullptr && index < app.results.size()) {
            return app.clipboard->PreviewAt(app.results[index].index);
        }
        return {};
    }();
    setStatus(app, status::scrolledToEntry(name, app.appsMode, copyOnly));
    return true;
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
    return app.clipboard->PreviewAt(app.results[resultIndex].index);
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
    // Kind (and pin) are shown by glyphs visually; carry them in the
    // accessibility subtitle too. Apps rows above are unaffected.
    std::wstring subtitle = std::wstring(clipboard::KindLabel(entry->kind));
    if (entry->pinned) subtitle += L" \u00b7 Pinned";
    // Z8.2: keyed to the pane's display index (hover entry while the
    // selection is offscreen), matching what the pane actually shows.
    if (detailsShown(app) &&
        static_cast<int>(resultIndex) == detailsDisplayIndex(app)) {
        subtitle += L" \u00b7 Details shown";
    }
    subtitle += L" \u00b7 ";
    subtitle += clipboard::RelativeTime(entry->filetime, nowTicks);
    // The row Name is the single-line preview; when the full entry text
    // differs from it (multi-line or collapsed whitespace), append it so
    // the pasted content is reachable without the details pane.
    if (app.clipboard != nullptr) {
        const std::wstring_view preview =
            app.clipboard->PreviewAt(app.results[resultIndex].index);
        if (entry->text != preview) {
            subtitle += L" \u00b7 ";
            // AJ6: a distilled excerpt (160 chars + ellipsis) - the details
            // document node carries the full entry for AT, so the row
            // announcement stays short.
            subtitle += popup::cappedFullText(entry->text);
        }
    }
    return subtitle;
}

bool rowVisibleInViewport(const AppState& app, std::size_t resultIndex) {
    return popup::resultRowInViewport(resultIndex, app.scrollOffset,
                                      app::visibleRowCount(app));
}

std::size_t sectionHeadersAbove(const AppState& app, std::size_t resultIndex) {
    if (resultIndex < app.scrollOffset) return 0;
    const SectionPlan plan = planSections(app);
    std::array<std::size_t, 2> firstRows{};
    const std::size_t count = sectionFirstRows(plan, firstRows);
    return popup::sectionHeadersAboveRow(
        std::span<const std::size_t>(firstRows.data(), count), app.scrollOffset,
        resultIndex - app.scrollOffset);
}

bool rowScreenRect(const AppState& app, std::size_t resultIndex, RECT* out) {
    if (out == nullptr || !rowVisibleInViewport(app, resultIndex)) return false;
    const float scale = static_cast<float>(app.dpi) / 96.0f;
    const float topDip =
        popup::searchRowHeightDip(render::textScaleFactor()) +
        static_cast<float>(sectionHeadersAbove(app, resultIndex)) *
            popup::sectionHeaderHeightDip(render::textScaleFactor()) +
        static_cast<float>(resultIndex - app.scrollOffset) * popup::resultRowHeightDip(render::textScaleFactor());
    const float rightDip = static_cast<float>(popupWidths(app).listDip);
    POINT origin{0, 0};
    if (app.popup == nullptr || !ClientToScreen(app.popup, &origin)) return false;
    out->left = origin.x;
    out->top = origin.y + static_cast<LONG>(std::lround(topDip * scale));
    out->right = origin.x + static_cast<LONG>(std::lround(rightDip * scale));
    out->bottom =
        origin.y + static_cast<LONG>(std::lround((topDip + popup::resultRowHeightDip(render::textScaleFactor())) * scale));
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

// AC3: UIA Invoke / MSAA DoDefault on a row share keyboard Enter's
// scroll-first rule. The AT target becomes the selection WITHOUT the
// scroll selectResult would silently do; the funnel then scrolls it
// into view + confirms on the first Invoke (no activation), and the
// second Invoke (now visible) activates — exactly like Enter. A visible
// target activates directly, like a mouse click on it.
void invokeRowFromAt(AppState& app, std::size_t resultIndex) {
    // AD11 B(c): a stale row Invoke while the menu is open must not act
    // on the list behind the menu.
    if (app.moreMenuOpen) return;
    if (resultIndex >= app.resultCount) return;
    app.selected = resultIndex;
    app.hoveredRow = -1;
    if (scrollSelectionIntoViewIfOffscreen(app, /*copyOnly=*/false,
                                           keyActionTargetIndex(app))) {
        draw(app);
        notifyAccessibleSelection(app);
        return;
    }
    draw(app);
    notifyAccessibleSelection(app);
    activateSelected(app, false, keyActionTargetIndex(app));
}

void updateRowTooltip(AppState& app, int row) {
    if (app.tooltip == nullptr) return;
    // AH16: an app row's tooltip names its launch target - the path was
    // otherwise only reachable through the actions menu's Copy path.
    // Clipboard rows stay bare (the details pane and AT names carry their
    // full text; a tooltip would duplicate a 1 MB string).
    std::wstring text;
    if (row >= 0 && app.appsMode && !app.moreMenuOpen) {
        const index::App* found =
            app::appAtResult(app, app.scrollOffset + static_cast<std::size_t>(row));
        // AQ5: a packaged app's target is its AUMID
        // ("Microsoft.WindowsCalculator_8wekyb3d8bbwe!App") - opaque jargon.
        // The row already names the app, so the tooltip only says what kind
        // of launch target it is; filesystem targets show their path.
        if (found != nullptr) {
            text = found->aumid.empty() ? found->target
                                       : std::wstring(L"Store app");
        }
    }
    TTTOOLINFOW tool{};
    tool.cbSize = sizeof(tool);
    tool.uFlags = TTF_IDISHWND;
    tool.hwnd = app.popup;
    tool.uId = reinterpret_cast<UINT_PTR>(app.popup);
    tool.lpszText = const_cast<LPWSTR>(text.empty() ? L"" : text.c_str());
    SendMessageW(app.tooltip, TTM_UPDATETIPTEXTW, 0,
                 reinterpret_cast<LPARAM>(&tool));
}

HRESULT setBstr(BSTR* out, std::wstring_view text) {
    if (out == nullptr) return E_INVALIDARG;
    *out = SysAllocStringLen(text.data(), static_cast<UINT>(text.size()));
    return *out != nullptr ? S_OK : E_OUTOFMEMORY;
}

// BSTR variant property value.
HRESULT setBstrV(VARIANT* out, std::wstring_view text) {
    if (out == nullptr) return E_INVALIDARG;
    BSTR bstr = SysAllocStringLen(text.data(), static_cast<UINT>(text.size()));
    if (bstr == nullptr) return E_OUTOFMEMORY;
    out->vt = VT_BSTR;
    out->bstrVal = bstr;
    return S_OK;
}

// Forward: menu-item default actions actually execute the command.
void executeMoreAction(HWND hwnd, AppState& app, popup::MoreAction action);

bool isSelfChild(const VARIANT& var) noexcept {
    return var.vt == VT_I4 && var.lVal == CHILDID_SELF;
}

bool childIdFromVariant(const VARIANT& var, long* id) noexcept {
    if (id == nullptr || var.vt != VT_I4 || var.lVal <= 0) return false;
    *id = var.lVal;
    return true;
}

// Accessibility provider for the custom-drawn popup. The popup has no child
// HWNDs, so the whole UI is one custom tree rooted at the client object
// (ADR-0003 §1, docs/research/uia-search-menu.md):
//
//   Pane "tapir"                  ROLE_SYSTEM_PANE
//   ├─ Edit "Search apps"         ROLE_SYSTEM_TEXT, Value pattern, child 1
//   ├─ List "Search results"      ROLE_SYSTEM_LIST (child 2 while the list shows)
//   │  └─ ListItem "Visual Studio Code"   ROLE_SYSTEM_LISTITEM, simple children
//   ├─ Menu "More actions"        ROLE_SYSTEM_MENUPOPUP (child 2 while the menu is open)
//   │  └─ MenuItem "Open"         ROLE_SYSTEM_MENUITEM, Invoke only
//   ├─ Document "Details"         ROLE_SYSTEM_DOCUMENT (AE2: full pane text)
//   └─ StaticText <status>        ROLE_SYSTEM_STATICTEXT (AE7: status sentence only)
//
// Every node is the same AccessibleNode class, parameterised by `kind_`. Real
// objects (Root, Search, Results/Menu) are handed out from `get_accChild`;
// rows and menu items stay MSAA simple children and are reached through
// `IAccessibleEx::GetObjectForChild`. `IAccessibleEx` is exposed through
// `IServiceProvider::QueryService` (clients cannot rely on QueryInterface for
// it). `IRawElementProviderSimple`, `IRawElementProviderFragment(+Root)`, and
// conditional `IValueProvider`, `IInvokeProvider`, `ISelectionItemProvider`,
// `ISelectionProvider` carry UIA properties, patterns and navigation.
//
// The MSAA-UIA proxy builds the element tree from the IAccessible hierarchy,
// so the baseline tree must stay consistent: every child is reachable from
// its parent and `get_accParent` points back to it.
// Node, FocusTarget, kRootChildSearch/kRootChildSecond and uiaFocusTarget are
// declared at the top of the anonymous namespace (before the event helpers).

class AccessibleNode final
    : public IAccessible,
      public IServiceProvider,
      public IAccessibleEx,
      public IRawElementProviderSimple,
      // Raw element providers expose children through Fragment navigation;
      // IAccessibleEx alone only upgrades an MSAA-bridge tree. Every node in
      // the painted popup is one in-process fragment under one window root.
      public IRawElementProviderFragment,
      public IRawElementProviderFragmentRoot,
      public IValueProvider,
      public IInvokeProvider,
      public ISelectionItemProvider,
      public ISelectionProvider,
      // AH7: TextPattern on the Details document node.
      public ITextProvider,
      // Free-threaded marshaler: LresultFromObject marshals this object to an
      // out-of-process client; FtmBase supplies IMarshal + IAgileObject. WRL
      // RuntimeClass<ClassicCom> would add the same base; this class is
      // hand-rolled COM, so inherit it directly.
      public Microsoft::WRL::FtmBase {
public:
    AccessibleNode(AppState& app, Node kind, std::size_t index) noexcept
        : app_(app), kind_(kind), index_(index) {}

    AccessibleNode(const AccessibleNode&) = delete;
    AccessibleNode& operator=(const AccessibleNode&) = delete;

    // IUnknown (one implementation serves every inherited vtable slot)
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (ppvObject == nullptr) return E_POINTER;
        *ppvObject = nullptr;
        if (IsEqualIID(riid, IID_IUnknown)) {
            *ppvObject = static_cast<IUnknown*>(static_cast<IAccessible*>(this));
        } else if (IsEqualIID(riid, IID_IDispatch)) {
            *ppvObject = static_cast<IDispatch*>(this);
        } else if (IsEqualIID(riid, IID_IAccessible)) {
            *ppvObject = static_cast<IAccessible*>(this);
        } else if (IsEqualIID(riid, IID_IServiceProvider)) {
            *ppvObject = static_cast<IServiceProvider*>(this);
        } else if (IsEqualIID(riid, IID_IAccessibleEx)) {
            *ppvObject = static_cast<IAccessibleEx*>(this);
        } else if (IsEqualIID(riid, IID_IRawElementProviderSimple)) {
            *ppvObject = static_cast<IRawElementProviderSimple*>(this);
        } else if (IsEqualIID(riid, IID_IRawElementProviderFragment)) {
            *ppvObject = static_cast<IRawElementProviderFragment*>(this);
        } else if (IsEqualIID(riid, IID_IRawElementProviderFragmentRoot)) {
            *ppvObject = static_cast<IRawElementProviderFragmentRoot*>(this);
        } else if (IsEqualIID(riid, IID_IValueProvider) && kind_ == Node::Search) {
            *ppvObject = static_cast<IValueProvider*>(this);
        } else if (IsEqualIID(riid, IID_IInvokeProvider) &&
                   (kind_ == Node::Row || menuItemActionable())) {
            *ppvObject = static_cast<IInvokeProvider*>(this);
        } else if (IsEqualIID(riid, IID_ISelectionItemProvider) && kind_ == Node::Row) {
            *ppvObject = static_cast<ISelectionItemProvider*>(this);
        } else if (IsEqualIID(riid, IID_ISelectionProvider) && kind_ == Node::Results) {
            *ppvObject = static_cast<ISelectionProvider*>(this);
        } else if (IsEqualIID(riid, IID_ITextProvider) && kind_ == Node::Details) {
            *ppvObject = static_cast<ITextProvider*>(this);
        } else if (IsEqualIID(riid, IID_IMarshal) || IsEqualIID(riid, IID_IAgileObject)) {
            // FtmBase implements IMarshal (free-threaded marshaler) +
            // IAgileObject; it does not implement QueryInterface itself.
            void* pv = nullptr;
            if (FtmBase::CanCastTo(riid, &pv)) {
                *ppvObject = pv;
                AddRef();
                return S_OK;
            }
            return E_NOINTERFACE;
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

    // IMarshal: provided by Microsoft::WRL::FtmBase.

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

    // IAccessible -----------------------------------------------------------
    // acc* calls are relative to this node; child ids are the node's own
    // simple-child ids (one-based rows / menu items), never the parent's.
    HRESULT STDMETHODCALLTYPE get_accParent(IDispatch** ppdispParent) override {
        if (ppdispParent == nullptr) return E_INVALIDARG;
        if (parent_ == nullptr) {
            *ppdispParent = nullptr;
            return S_FALSE;
        }
        *ppdispParent = static_cast<IDispatch*>(static_cast<IAccessible*>(parent_));
        (*ppdispParent)->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_accChildCount(long* pcountChildren) override {
        if (pcountChildren == nullptr) return E_INVALIDARG;
        *pcountChildren = childCount();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_accChild(VARIANT varChild, IDispatch** ppdispChild) override {
        if (ppdispChild == nullptr) return E_INVALIDARG;
        *ppdispChild = nullptr;
        if (kind_ != Node::Root) return S_FALSE; // rows/items are simple children
        long id = 0;
        if (!childIdFromVariant(varChild, &id) || !validRootChild(id)) return S_FALSE;
        AccessibleNode* child = childObject(id);
        if (child == nullptr) return S_FALSE;
        *ppdispChild = static_cast<IDispatch*>(static_cast<IAccessible*>(child));
        (*ppdispChild)->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_accName(VARIANT varChild, BSTR* pszName) override {
        if (pszName == nullptr) return E_INVALIDARG;
        *pszName = nullptr;
        AccessibleNode* target = nodeFromVariant(varChild);
        if (target == nullptr) return E_INVALIDARG;
        return setBstr(pszName, target->nameText());
    }

    HRESULT STDMETHODCALLTYPE get_accValue(VARIANT varChild, BSTR* pszValue) override {
        if (pszValue == nullptr) return E_INVALIDARG;
        *pszValue = nullptr;
        AccessibleNode* target = nodeFromVariant(varChild);
        if (target == nullptr) return E_INVALIDARG;
        // AE2: the Details document node exposes the pane's full text
        // as its value (the row subtitle keeps its 160-char distilled excerpt).
        if (target->kind_ == Node::Details) {
            return setBstr(pszValue, detailsFullText(app_));
        }
        if (target->kind_ != Node::Search) return setBstr(pszValue, std::wstring_view{});
        return setBstr(pszValue, target->valueText());
    }

    // accDescription has no UIA mapping (uia-search-menu.md §1); legacy MSAA
    // reads HelpText / accHelp. Keep a faithful duplicate for old clients.
    HRESULT STDMETHODCALLTYPE get_accDescription(VARIANT varChild,
                                                  BSTR* pszDescription) override {
        if (pszDescription == nullptr) return E_INVALIDARG;
        *pszDescription = nullptr;
        AccessibleNode* target = nodeFromVariant(varChild);
        if (target == nullptr) return E_INVALIDARG;
        return setBstr(pszDescription, target->descriptionText());
    }

    HRESULT STDMETHODCALLTYPE get_accRole(VARIANT varChild, VARIANT* pvarRole) override {
        if (pvarRole == nullptr) return E_INVALIDARG;
        VariantInit(pvarRole);
        pvarRole->vt = VT_I4;
        AccessibleNode* target = nodeFromVariant(varChild);
        if (target == nullptr) return E_INVALIDARG;
        pvarRole->lVal = target->msaaRole();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_accState(VARIANT varChild, VARIANT* pvarState) override {
        if (pvarState == nullptr) return E_INVALIDARG;
        VariantInit(pvarState);
        pvarState->vt = VT_I4;
        AccessibleNode* target = nodeFromVariant(varChild);
        if (target == nullptr) return E_INVALIDARG;
        pvarState->lVal = target->nodeState();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_accHelp(VARIANT varChild, BSTR* pszHelp) override {
        if (pszHelp == nullptr) return E_INVALIDARG;
        *pszHelp = nullptr;
        AccessibleNode* target = nodeFromVariant(varChild);
        if (target == nullptr) return E_INVALIDARG;
        return setBstr(pszHelp, target->helpText());
    }

    HRESULT STDMETHODCALLTYPE get_accHelpTopic(BSTR* pszHelpFile, VARIANT,
                                                long* pidTopic) override {
        if (pszHelpFile != nullptr) *pszHelpFile = nullptr;
        if (pidTopic != nullptr) *pidTopic = 0;
        return S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE get_accKeyboardShortcut(VARIANT,
                                                       BSTR* pszKeyboardShortcut) override {
        if (pszKeyboardShortcut == nullptr) return E_INVALIDARG;
        *pszKeyboardShortcut = nullptr;
        if (kind_ == Node::Menu) return setBstr(pszKeyboardShortcut, L"Ctrl+K");
        return setBstr(pszKeyboardShortcut, std::wstring_view{});
    }

    HRESULT STDMETHODCALLTYPE get_accFocus(VARIANT* pvarChild) override {
        if (pvarChild == nullptr) return E_INVALIDARG;
        VariantInit(pvarChild);
        if (!app_.focused) return S_FALSE;
        const FocusTarget target = uiaFocusTarget(app_);
        if (focusTargetIsNode(target)) {
            pvarChild->vt = VT_I4;
            pvarChild->lVal = CHILDID_SELF;
            return S_OK;
        }
        if (kind_ == Node::Root && target.kind == Node::Search) {
            pvarChild->vt = VT_I4;
            pvarChild->lVal = kRootChildSearch;
            return S_OK;
        }
        return S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE get_accSelection(VARIANT* pvarChildren) override {
        if (pvarChildren == nullptr) return E_INVALIDARG;
        VariantInit(pvarChildren);
        if (childCount() == 0) return S_FALSE;
        const long child = selectionChildId();
        if (child == 0) return S_FALSE;
        pvarChildren->vt = VT_I4;
        pvarChildren->lVal = child;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_accDefaultAction(VARIANT varChild,
                                                    BSTR* pszDefaultAction) override {
        if (pszDefaultAction == nullptr) return E_INVALIDARG;
        *pszDefaultAction = nullptr;
        AccessibleNode* target = nodeFromVariant(varChild);
        if (target == nullptr) return E_INVALIDARG;
        const wchar_t* action = target->defaultActionText();
        if (action == nullptr || action[0] == L'\0') return S_FALSE;
        return setBstr(pszDefaultAction, action);
    }

    HRESULT STDMETHODCALLTYPE accSelect(long flagsSelect, VARIANT varChild) override {
        const bool self = isSelfChild(varChild);
        if ((flagsSelect & SELFLAG_TAKEFOCUS) != 0 && app_.popup != nullptr) {
            ::SetFocus(app_.popup);
        }
        if ((flagsSelect & (SELFLAG_TAKESELECTION | SELFLAG_TAKEFOCUS)) == 0) return S_FALSE;
        if (self) {
            selectSelf();
            return S_FALSE;
        }
        long id = 0;
        if (!childIdFromVariant(varChild, &id)) return E_INVALIDARG;
        if (kind_ == Node::Results && id - 1 < rowCount()) {
            selectResult(app_, static_cast<std::size_t>(id - 1));
            return S_OK;
        }
        if (kind_ == Node::Menu && id - 1 < app_.moreCount) {
            app_.moreSelected = static_cast<std::size_t>(id - 1);
            app_.hoveredRow = -1;
            draw(app_);
            notifySelectionEvent(app_, Node::MenuItem, app_.moreSelected);
            return S_OK;
        }
        return S_FALSE;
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
        AccessibleNode* target = nodeFromVariant(varChild);
        if (target == nullptr) return E_INVALIDARG;
        if (!target->nodeScreenRect(pxLeft, pyTop, pcxWidth, pcyHeight)) return S_FALSE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE accNavigate(long navDir, VARIANT varStart,
                                           VARIANT* pvarEndUpAt) override {
        if (pvarEndUpAt == nullptr) return E_INVALIDARG;
        VariantInit(pvarEndUpAt);
        long startId = CHILDID_SELF;
        if (!isSelfChild(varStart)) {
            if (!childIdFromVariant(varStart, &startId)) return E_INVALIDARG;
        }
        if (startId == CHILDID_SELF) {
            if (childCount() == 0) return S_FALSE;
            if (navDir == NAVDIR_FIRSTCHILD || navDir == NAVDIR_LASTCHILD) {
                pvarEndUpAt->vt = VT_I4;
                pvarEndUpAt->lVal = navDir == NAVDIR_FIRSTCHILD ? 1 : childCount();
                return S_OK;
            }
            return S_FALSE;
        }
        if (startId < 1 || static_cast<std::size_t>(startId) > childCount()) return S_FALSE;
        switch (navDir) {
        case NAVDIR_NEXT:
        case NAVDIR_DOWN:
            if (startId < childCount()) {
                pvarEndUpAt->vt = VT_I4;
                pvarEndUpAt->lVal = startId + 1;
                return S_OK;
            }
            return S_FALSE;
        case NAVDIR_PREVIOUS:
        case NAVDIR_UP:
            if (startId > 1) {
                pvarEndUpAt->vt = VT_I4;
                pvarEndUpAt->lVal = startId - 1;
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
        pvarChild->vt = VT_I4;
        pvarChild->lVal = CHILDID_SELF;
        if (app_.popup == nullptr) return S_FALSE;
        POINT point{xLeft, yTop};
        if (!ScreenToClient(app_.popup, &point)) return S_FALSE;
        const float scale = static_cast<float>(app_.dpi) / 96.0f;
        const float xDip = static_cast<float>(point.x) / scale;
        const float yDip = static_cast<float>(point.y) / scale;
        if (kind_ == Node::Root) {
            // Y4: one shared gated mapping (popup::atPointTarget), strict
            // `<` band edges matching the UIA point query. Pane -> Results
            // child with NO visibility gate (the pane shows an offscreen
            // selection by design); outside-window and empty-state label
            // points stay Root (SELF) instead of claiming the second slot.
            const popup::AtPointTarget target =
                popup::atPointTarget(atPointBandsFor(app_, xDip, yDip));
            if (target == popup::AtPointTarget::Search) {
                pvarChild->lVal = kRootChildSearch;
            } else if (target == popup::AtPointTarget::PaneDisplayedRow) {
                // MSAA from Root can only return a direct child, so return
                // Results (child 2); its own accHitTest maps the pane
                // point to the selected row, matching UIA.
                pvarChild->lVal = kRootChildSecond;
            } else if (target == popup::AtPointTarget::Other &&
                       secondSlotVisible()) {
                // Claim the second slot only inside its actual screen
                // rect (W6): the command bar below the list/menu is the
                // Root's own area, not the Results/Menu child's.
                if (AccessibleNode* second = secondSlotObject()) {
                    long left = 0, top = 0, width = 0, height = 0;
                    if (second->nodeScreenRect(&left, &top, &width, &height) &&
                        xLeft >= left && xLeft < left + width &&
                        yTop >= top && yTop < top + height) {
                        pvarChild->lVal = kRootChildSecond;
                    }
                }
            }
            return S_OK;
        }
        if (kind_ == Node::Results) {
            const popup::AtPointTarget target =
                popup::atPointTarget(atPointBandsFor(app_, xDip, yDip));
            // Y4b/d: outside-window and empty-state label points are the
            // Root's, not this child's (direct-call gate, mirroring UIA).
            if (target == popup::AtPointTarget::Root) return S_FALSE;
            const int row = rowAtPoint(app_, point.x, point.y);
            if (row >= 0) {
                pvarChild->lVal = static_cast<long>(app_.scrollOffset +
                                                    static_cast<std::size_t>(row) + 1);
            } else if (target == popup::AtPointTarget::PaneDisplayedRow) {
                // Pane region (right-bounded by the shared bands): the
                // pane shows the DISPLAYED entry (AD9: hovered while
                // hovering, else selected — even offscreen), so point
                // at its row, as the UIA point query does.
                pvarChild->lVal =
                    static_cast<long>(detailsDisplayIndex(app_) + 1);
            } else {
                pvarChild->lVal = CHILDID_SELF;
            }
            return S_OK;
        }
        if (kind_ == Node::Menu) {
            const int item = menuRowAtPoint(app_, xDip, yDip);
            if (item >= 0) {
                pvarChild->lVal = item + 1;
                return S_OK;
            }
            // Y4c: gate SELF to the menu card rect like the UIA point
            // query — a direct call with a point outside the card (the
            // command bar, outside the window) is the Root's, not ours.
            long cLeft = 0, cTop = 0, cWidth = 0, cHeight = 0;
            if (nodeScreenRect(&cLeft, &cTop, &cWidth, &cHeight) &&
                xLeft >= cLeft && xLeft < cLeft + cWidth &&
                yTop >= cTop && yTop < cTop + cHeight) {
                pvarChild->lVal = CHILDID_SELF;
                return S_OK;
            }
            return S_FALSE;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE accDoDefaultAction(VARIANT varChild) override {
        AccessibleNode* target = nodeFromVariant(varChild);
        if (target == nullptr) return E_INVALIDARG;
        return target->doDefaultAction();
    }

    HRESULT STDMETHODCALLTYPE put_accName(VARIANT, BSTR) override {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE put_accValue(VARIANT, BSTR) override {
        return E_NOTIMPL;
    }

    // IServiceProvider ------------------------------------------------------
    // Clients find IAccessibleEx through QueryService, never QueryInterface
    // (uia-search-menu.md §4).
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
    // Simple children (rows, menu items) come out of GetObjectForChild; the
    // real child objects (Search, Results, Menu) come out of get_accChild.
    HRESULT STDMETHODCALLTYPE GetObjectForChild(long idChild, IAccessibleEx** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = nullptr;
        if ((kind_ != Node::Results && kind_ != Node::Menu) || idChild < 1) return S_FALSE;
        if (static_cast<std::size_t>(idChild - 1) >= childCount()) return S_FALSE;
        AccessibleNode* child = childObject(idChild);
        if (child == nullptr) return S_FALSE;
        *pRetVal = static_cast<IAccessibleEx*>(child);
        (*pRetVal)->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetIAccessiblePair(IAccessible** ppAcc, long* pidChild) override {
        if (ppAcc == nullptr || pidChild == nullptr) return E_INVALIDARG;
        *ppAcc = nullptr;
        *pidChild = 0;
        if (parent_ == nullptr) return S_FALSE;
        *pidChild = parentChildId_;
        *ppAcc = static_cast<IAccessible*>(parent_);
        (*ppAcc)->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetRuntimeId(SAFEARRAY** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        // { UiaAppendRuntimeId, kind * 1000 + index }. The Search id (1000) is
        // constant for the process lifetime; slot 2 is a Results node (2000)
        // or a Menu node (4000), so identity never collides across Ctrl+K.
        const int kind = static_cast<int>(kind_);
        LONG values[2] = {UiaAppendRuntimeId,
                          static_cast<long>(kind * 1000 + index_)};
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

    // IRawElementProviderSimple ---------------------------------------------
    HRESULT STDMETHODCALLTYPE get_ProviderOptions(ProviderOptions* pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = ProviderOptions_ServerSideProvider;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID patternId,
                                                  IUnknown** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = nullptr;
        switch (patternId) {
        case UIA_ValuePatternId:
            if (kind_ == Node::Search) {
                return QueryInterface(IID_IValueProvider,
                                      reinterpret_cast<void**>(pRetVal));
            }
            break;
        case UIA_InvokePatternId:
            if (kind_ == Node::Row || menuItemActionable()) {
                return QueryInterface(IID_IInvokeProvider,
                                      reinterpret_cast<void**>(pRetVal));
            }
            break;
        case UIA_SelectionItemPatternId:
            if (kind_ == Node::Row) {
                return QueryInterface(IID_ISelectionItemProvider,
                                      reinterpret_cast<void**>(pRetVal));
            }
            break;
        case UIA_SelectionPatternId:
            if (kind_ == Node::Results) {
                return QueryInterface(IID_ISelectionProvider,
                                      reinterpret_cast<void**>(pRetVal));
            }
            break;
        case UIA_TextPatternId:
            // AH7: the details document exposes readable/selectable text.
            if (kind_ == Node::Details) {
                return QueryInterface(IID_ITextProvider,
                                      reinterpret_cast<void**>(pRetVal));
            }
            break;
        default:
            break;
        }
        // No ExpandCollapse: the menu has no submenus and Ctrl+K is a keyboard
        // command, not an expandable control (uia-search-menu.md §3).
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID propertyId, VARIANT* pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        VariantInit(pRetVal);
        switch (propertyId) {
        case UIA_NamePropertyId:
            return setBstrV(pRetVal, nameText());
        case UIA_ControlTypePropertyId:
            pRetVal->vt = VT_I4;
            pRetVal->lVal = controlType();
            return S_OK;
        case UIA_HelpTextPropertyId:
            // Z1: the Root's raised property carries its description
            // (accDescription has no UIA mapping, so HelpText is the
            // raised/supplied property for the Root description text).
            if (kind_ == Node::Root) return setBstrV(pRetVal, descriptionText());
            if (kind_ == Node::Search) {
                // Route through the same helpText() fold the MSAA path
                // uses (placeholder/cue + bar hints + pane summary), so
                // raw-UIA clients hear the bar hints too (W5).
                return setBstrV(pRetVal, helpText());
            }
            if (kind_ == Node::Row) return setBstrV(pRetVal, resultSubtitle(app_, index_));
            if (kind_ == Node::Details) return setBstrV(pRetVal, detailsFullText(app_));
            return S_OK;
        case UIA_ClassNamePropertyId:
            if (kind_ == Node::Root) return setBstrV(pRetVal, kAppName);
            return S_OK;
        case UIA_FrameworkIdPropertyId:
            return setBstrV(pRetVal, L"Win32");
        case UIA_IsEnabledPropertyId:
        case UIA_IsControlElementPropertyId:
        case UIA_IsContentElementPropertyId:
            pRetVal->vt = VT_BOOL;
            pRetVal->boolVal = VARIANT_TRUE;
            return S_OK;
        case UIA_IsKeyboardFocusablePropertyId:
            pRetVal->vt = VT_BOOL;
            pRetVal->boolVal = kind_ == Node::Search ? VARIANT_TRUE : VARIANT_FALSE;
            return S_OK;
        case UIA_HasKeyboardFocusPropertyId: {
            const FocusTarget target = uiaFocusTarget(app_);
            pRetVal->vt = VT_BOOL;
            pRetVal->boolVal =
                app_.focused && target.kind == kind_ &&
                    (kind_ != Node::Row && kind_ != Node::MenuItem || target.index == index_)
                    ? VARIANT_TRUE
                    : VARIANT_FALSE;
            return S_OK;
        }
        case UIA_IsPasswordPropertyId:
            pRetVal->vt = VT_BOOL;
            pRetVal->boolVal = kind_ == Node::Search && !app_.visible ? VARIANT_TRUE : VARIANT_FALSE;
            return S_OK;
        case UIA_IsOffscreenPropertyId:
            pRetVal->vt = VT_BOOL;
            // Search mirrors the old combined case; Rows report their
            // viewport state (mirrors MSAA INVISIBLE|OFFSCREEN in nodeState).
            pRetVal->boolVal =
                (kind_ == Node::Search && !app_.visible) ||
                        (kind_ == Node::Row && !rowVisibleInViewport(app_, index_))
                    ? VARIANT_TRUE
                    : VARIANT_FALSE;
            return S_OK;
        case UIA_IsValuePatternAvailablePropertyId:
            pRetVal->vt = VT_BOOL;
            pRetVal->boolVal = kind_ == Node::Search ? VARIANT_TRUE : VARIANT_FALSE;
            return S_OK;
        case UIA_IsInvokePatternAvailablePropertyId:
            pRetVal->vt = VT_BOOL;
            pRetVal->boolVal =
                (kind_ == Node::Row || kind_ == Node::MenuItem)
                    ? VARIANT_TRUE
                    : VARIANT_FALSE;
            return S_OK;
        case UIA_IsSelectionItemPatternAvailablePropertyId:
            pRetVal->vt = VT_BOOL;
            pRetVal->boolVal = kind_ == Node::Row ? VARIANT_TRUE : VARIANT_FALSE;
            return S_OK;
        case UIA_IsSelectionPatternAvailablePropertyId:
            pRetVal->vt = VT_BOOL;
            pRetVal->boolVal = kind_ == Node::Results ? VARIANT_TRUE : VARIANT_FALSE;
            return S_OK;
        case UIA_IsExpandCollapsePatternAvailablePropertyId:
        case UIA_IsTextPatternAvailablePropertyId:
            pRetVal->vt = VT_BOOL;
            pRetVal->boolVal = VARIANT_FALSE;
            return S_OK;
        case UIA_AcceleratorKeyPropertyId:
            if (kind_ == Node::Menu) return setBstrV(pRetVal, L"Ctrl+K");
            return S_OK; // VT_EMPTY: not supplied by this provider
        case UIA_ValueValuePropertyId:
            if (kind_ == Node::Search) return setBstrV(pRetVal, valueText());
            // AE2: pull clients read the pane's full text here (no
            // Value/Text pattern is advertised — structure only).
            if (kind_ == Node::Details) return setBstrV(pRetVal, detailsFullText(app_));
            return S_OK; // VT_EMPTY: not supplied by this provider
        default:
            // Not supplied by this provider: VT_EMPTY + S_OK lets UIA ask
            // the host provider or map from the baseline IAccessible tree.
            return S_OK;
        }
    }

    HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(
        IRawElementProviderSimple** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = nullptr;
        if (kind_ != Node::Root) return S_OK;
        return UiaHostProviderFromHwnd(app_.popup, pRetVal);
    }

    // IRawElementProviderFragment -------------------------------------------
    HRESULT STDMETHODCALLTYPE Navigate(NavigateDirection direction,
                                        IRawElementProviderFragment** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = nullptr;
        AccessibleNode* result = nullptr;
        switch (direction) {
        case NavigateDirection_Parent:
            result = parent_;
            break;
        case NavigateDirection_FirstChild:
            if (childCount() > 0) result = childObject(1);
            break;
        case NavigateDirection_LastChild:
            if (childCount() > 0) result = childObject(childCount());
            break;
        case NavigateDirection_NextSibling:
            if (parent_ != nullptr && parentChildId_ + 1 <= parent_->childCount()) {
                result = parent_->childObject(parentChildId_ + 1);
            }
            break;
        case NavigateDirection_PreviousSibling:
            if (parent_ != nullptr && parentChildId_ > 1) {
                result = parent_->childObject(parentChildId_ - 1);
            }
            break;
        }
        if (result == nullptr) return S_OK;
        *pRetVal = static_cast<IRawElementProviderFragment*>(result);
        (*pRetVal)->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_BoundingRectangle(UiaRect* pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        pRetVal->left = 0;
        pRetVal->top = 0;
        pRetVal->width = 0;
        pRetVal->height = 0;
        long left = 0, top = 0, width = 0, height = 0;
        if (!nodeScreenRect(&left, &top, &width, &height)) return S_OK;
        pRetVal->left = left;
        pRetVal->top = top;
        pRetVal->width = width;
        pRetVal->height = height;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetEmbeddedFragmentRoots(SAFEARRAY** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = nullptr;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetFocus() override {
        if (app_.popup != nullptr) (void)::SetFocus(app_.popup);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_FragmentRoot(IRawElementProviderFragmentRoot** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = nullptr;
        AccessibleNode* root = this;
        while (root->parent_ != nullptr) root = root->parent_;
        *pRetVal = static_cast<IRawElementProviderFragmentRoot*>(root);
        (*pRetVal)->AddRef();
        return S_OK;
    }

    // IRawElementProviderFragmentRoot --------------------------------------
    // Point -> element (W6): screen point to client DIP, then the same
    // geometry hit-testing uses — search band, result rows (absolute
    // child ids), menu items, the details pane (the selected row it
    // shows), then the second-slot container by its screen rect. Points
    // in the command bar or outside every child resolve to the Root.
    HRESULT STDMETHODCALLTYPE ElementProviderFromPoint(
        double xPoint, double yPoint,
        IRawElementProviderFragment** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = nullptr;
        AccessibleNode* root = this;
        while (root->parent_ != nullptr) root = root->parent_;
        AccessibleNode* result = root;
        if (app_.popup != nullptr) {
            POINT point{static_cast<LONG>(std::lround(xPoint)),
                        static_cast<LONG>(std::lround(yPoint))};
            const LONG screenX = point.x;
            const LONG screenY = point.y;
            if (ScreenToClient(app_.popup, &point)) {
                const float scale = static_cast<float>(app_.dpi) / 96.0f;
                const float xDip = static_cast<float>(point.x) / scale;
                const float yDip = static_cast<float>(point.y) / scale;
                // Y4: shared gated bands, identical to the MSAA query.
                // Root targets (outside the window, empty-state label)
                // resolve to the Root without entering the second slot.
                const popup::AtPointTarget target =
                    popup::atPointTarget(atPointBandsFor(app_, xDip, yDip));
                if (target == popup::AtPointTarget::Search) {
                    if (AccessibleNode* search = root->ensureSearch()) {
                        result = search;
                    }
                } else if (target != popup::AtPointTarget::Root) {
                    if (AccessibleNode* second = root->secondSlotObject()) {
                    if (app_.moreMenuOpen) {
                        const int item = menuRowAtPoint(app_, xDip, yDip);
                        // X9: the Menu container fallback is gated to
                        // the menu card rect. Points below/outside the
                        // card (command bar, window edges) stay on the
                        // Root instead of claiming the container for
                        // every point under the search band.
                        long cLeft = 0, cTop = 0, cWidth = 0, cHeight = 0;
                        const bool inCard =
                            second->nodeScreenRect(&cLeft, &cTop, &cWidth,
                                                   &cHeight) &&
                            screenX >= cLeft && screenX < cLeft + cWidth &&
                            screenY >= cTop && screenY < cTop + cHeight;
                        if (item >= 0) {
                            if (AccessibleNode* obj =
                                    second->childObject(item + 1)) {
                                result = obj;
                            } else if (inCard) {
                                result = second;
                            }
                        } else if (inCard) {
                            result = second;
                        }
                    } else {
                        const int row = rowAtPoint(app_, point.x, point.y);
                        if (row >= 0) {
                            result = second->childObject(
                                static_cast<long>(app_.scrollOffset +
                                                  static_cast<std::size_t>(row) + 1));
                        } else if (target == popup::AtPointTarget::PaneDisplayedRow) {
                            // Y4a/b/AD9: pane point (right-bounded,
                            // menu-closed) maps to the DISPLAYED row
                            // (hovered while hovering, else selected)
                            // even when that row is scrolled offscreen.
                            result = second->childObject(
                                static_cast<long>(detailsDisplayIndex(app_) + 1));
                        } else {
                            long left = 0, top = 0, width = 0, height = 0;
                            if (second->nodeScreenRect(&left, &top, &width,
                                                       &height) &&
                                screenX >= left && screenX < left + width &&
                                screenY >= top && screenY < top + height) {
                                result = second;
                            }
                        }
                    }
                    }
                }
            }
        }
        *pRetVal = static_cast<IRawElementProviderFragment*>(result);
        (*pRetVal)->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetFocus(IRawElementProviderFragment** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = nullptr;
        if (kind_ != Node::Root) return S_OK;
        if (AccessibleNode* search = ensureSearch()) {
            *pRetVal = static_cast<IRawElementProviderFragment*>(search);
            (*pRetVal)->AddRef();
        }
        return S_OK;
    }

    // IValueProvider ---------------------------------------------------------
    HRESULT STDMETHODCALLTYPE SetValue(LPCWSTR val) override {
        if (kind_ != Node::Search) return UIA_E_NOTSUPPORTED;
        if (val == nullptr) return E_INVALIDARG;
        // Mutate, then draw (onContentChanged refreshes and repaints), then
        // notify — a SetValue from Inspect must not be a lie. A value that
        // changes the query text is a query-changing edit like typing:
        // the previous status sentence and any clear-all arm end (W8).
        const std::wstring value = val;
        // AH8: a programmatic whole-value replacement is a first intent too.
        app_.escRecallArmed = false;
        const std::wstring before(app_.moreMenuOpen ? app_.moreFilter.value()
                                                    : app_.text.value());
        // AA7.10: ValuePattern SetValue replaces the WHOLE value in
        // both fields. selectAll+replace is the whole-value form of
        // TextBuffer::replace (one undo step, like typing); the old
        // menu assign cleared undo while the query replace pushed —
        // unified on replace for both.
        input::TextBuffer& buffer = app_.moreMenuOpen ? app_.moreFilter : app_.text;
        buffer.selectAll();
        buffer.replace(value);
        const std::wstring after(app_.moreMenuOpen ? app_.moreFilter.value()
                                                   : app_.text.value());
        // AF4(b): a persistent-class sentence survives this edit too
        // and re-announces once below (subject to the AF4(a) dedupe) —
        // mirroring the WM_CHAR/dispatchEditing path exactly.
        bool persistedStatus = false;
        if (popup::queryChangedByEdit(before, after)) {
            if (statusClearsOnEdit(app_)) {
                clearStatus(app_);
            } else {
                persistedStatus = true;
            }
        }
        onContentChanged(app_);
        // AD11 B(k): an identical SetValue still mutated the buffer
        // above (caret/undo), but it raises no VALUECHANGE — nothing
        // changed for clients to re-read.
        if (popup::queryChangedByEdit(before, after)) {
            notifyAccessibleEvent(app_, EVENT_OBJECT_VALUECHANGE, kRootChildSearch);
        }
        if (persistedStatus) notifyStatusChanged(app_);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_Value(BSTR* pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        if (kind_ != Node::Search) {
            *pRetVal = nullptr;
            return UIA_E_NOTSUPPORTED;
        }
        return setBstr(pRetVal, valueText());
    }

    HRESULT STDMETHODCALLTYPE get_IsReadOnly(BOOL* pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        if (kind_ != Node::Search) {
            *pRetVal = FALSE;
            return UIA_E_NOTSUPPORTED;
        }
        *pRetVal = FALSE;
        return S_OK;
    }

    // IInvokeProvider --------------------------------------------------------
    HRESULT STDMETHODCALLTYPE Invoke() override {
        switch (kind_) {
        case Node::Row:
            invokeRowFromAt(app_, index_);
            return S_OK;
        case Node::MenuItem:
            // AJ12: help group captions are structure, not actions - no
            // Invoke pattern, no default action (they never execute).
            if (!menuItemActionable()) return UIA_E_NOTSUPPORTED;
            invokeMenuItem();
            return S_OK;
        default:
            return UIA_E_NOTSUPPORTED;
        }
    }

    // ISelectionItemProvider ---------------------------------------------------
    HRESULT STDMETHODCALLTYPE Select() override {
        switch (kind_) {
        case Node::Row:
            selectResult(app_, index_);
            return S_OK;
        case Node::MenuItem:
            app_.moreSelected = index_;
            app_.hoveredRow = -1;
            draw(app_);
            notifySelectionEvent(app_, Node::MenuItem, index_);
            return S_OK;
        default:
            return UIA_E_NOTSUPPORTED;
        }
    }

    HRESULT STDMETHODCALLTYPE AddToSelection() override {
        // AC11 A-minor: single selection — adding IS selecting (the
        // previous no-op returned S_OK without selecting anything, a lie
        // to the caller). Route through the same selectSelf as Select.
        selectSelf();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE RemoveFromSelection() override {
        return E_FAIL; // a single selection is required; nothing to remove
    }

    HRESULT STDMETHODCALLTYPE get_IsSelected(BOOL* pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = rowSelectedAbsolute() ? TRUE : FALSE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_SelectionContainer(
        IRawElementProviderSimple** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = nullptr;
        if (parent_ == nullptr) return S_OK;
        *pRetVal = static_cast<IRawElementProviderSimple*>(parent_);
        (*pRetVal)->AddRef();
        return S_OK;
    }

    // ISelectionProvider --------------------------------------------------------
    // AH7: ITextProvider::GetSelection has the exact same signature, so one
    // override serves both vtable slots. A node is only ever queried for
    // one of them (Details exposes Text, Results exposes Selection), so the
    // node kind decides the array contents.
    HRESULT STDMETHODCALLTYPE GetSelection(SAFEARRAY** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = nullptr;
        if (kind_ == Node::Details) {
            const std::wstring text = detailsFullText(app_);
            std::size_t first = std::min(textSelStart_, text.size());
            std::size_t last = std::min(textSelEnd_, text.size());
            if (first > last) std::swap(first, last);
            ITextRangeProvider* range = new (std::nothrow) TextRange(this, first, last);
            if (range == nullptr) return E_OUTOFMEMORY;
            *pRetVal = RangeArray(std::span<ITextRangeProvider* const>(&range, 1));
            // RangeArray consumed the creation reference either way.
            return *pRetVal != nullptr ? S_OK : E_OUTOFMEMORY;
        }
        const long child = selectionChildId();
        if (child == 0) return S_OK; // nothing selected: empty (null) array
        AccessibleNode* item = childObject(child);
        if (item == nullptr) return S_OK;
        SAFEARRAY* arr = SafeArrayCreateVector(VT_UNKNOWN, 0, 1);
        if (arr == nullptr) return E_OUTOFMEMORY;
        IUnknown* provider = static_cast<IRawElementProviderSimple*>(item);
        provider->AddRef();
        LONG element = 0;
        if (SafeArrayPutElement(arr, &element, provider) != S_OK) {
            provider->Release();
            SafeArrayDestroy(arr);
            return E_FAIL;
        }
        *pRetVal = arr;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_CanSelectMultiple(BOOL* pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = FALSE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_IsSelectionRequired(BOOL* pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = TRUE;
        return S_OK;
    }

    // Child factory (used by get_accChild, GetObjectForChild, GetSelection and
    // the free helpers that raise UIA events on nested elements). It lazy
    // creates and caches children, so it is const and the cache is mutable.
    AccessibleNode* childObject(long childId) const {
        if (kind_ == Node::Root) {
            // AE2/AE7: slots resolved live (rootSlotsFor); the cached
            // node's parentChildId_ is refreshed on every access so a
            // slot shift (list/pane appearing) never strands a stale id.
            const RootSlots slots = rootSlotsFor(app_);
            AccessibleNode* node = nullptr;
            if (childId == kRootChildSearch) {
                node = ensureSearch();
            } else if (slots.second && childId == kRootChildSecond) {
                node = secondSlotObject();
            } else if (slots.details && childId == slots.detailsId) {
                node = ensureDetails();
            } else if (slots.status && childId == slots.statusId) {
                node = ensureStatus();
            }
            if (node != nullptr) node->parentChildId_ = childId;
            return node;
        }
        if (kind_ == Node::Results && childId - 1 < rowCount()) {
            if (rows_.size() < static_cast<std::size_t>(childId)) {
                rows_.resize(static_cast<std::size_t>(childId));
            }
            if (rows_[childId - 1] == nullptr) {
                AccessibleNode* node = new (std::nothrow)
                    AccessibleNode(app_, Node::Row, static_cast<std::size_t>(childId - 1));
                if (node != nullptr) {
                    node->parent_ = const_cast<AccessibleNode*>(this);
                    node->parentChildId_ = childId;
                    rows_[childId - 1].Attach(node);
                    // ComPtr::Attach takes ownership of the initial reference.
                }
            }
            return rows_[childId - 1].Get();
        }
        if (kind_ == Node::Menu && childId - 1 < app_.moreCount) {
            if (menuItems_.size() < static_cast<std::size_t>(childId)) {
                menuItems_.resize(static_cast<std::size_t>(childId));
            }
            if (menuItems_[childId - 1] == nullptr) {
                AccessibleNode* node = new (std::nothrow)
                    AccessibleNode(app_, Node::MenuItem,
                                   static_cast<std::size_t>(childId - 1));
                if (node != nullptr) {
                    node->parent_ = const_cast<AccessibleNode*>(this);
                    node->parentChildId_ = childId;
                    menuItems_[childId - 1].Attach(node);
                    // ComPtr::Attach takes ownership of the initial reference.
                }
            }
            return menuItems_[childId - 1].Get();
        }
        return nullptr;
    }

private:
    AccessibleNode* ensureSearch() const {
        if (search_ == nullptr) {
            AccessibleNode* node =
                new (std::nothrow) AccessibleNode(app_, Node::Search, 0);
            if (node != nullptr) {
                node->parent_ = const_cast<AccessibleNode*>(this);
                node->parentChildId_ = kRootChildSearch;
                search_.Attach(node);
                // ComPtr::Attach takes ownership of the initial reference.
            }
        }
        return search_.Get();
    }

    // AE2: the read-only details-pane document node (full entry text).
    AccessibleNode* ensureDetails() const {
        if (details_ == nullptr) {
            AccessibleNode* node =
                new (std::nothrow) AccessibleNode(app_, Node::Details, 0);
            if (node != nullptr) {
                node->parent_ = const_cast<AccessibleNode*>(this);
                details_.Attach(node);
            }
        }
        return details_.Get();
    }

    // AE7: the dedicated status node (only the current sentence).
    AccessibleNode* ensureStatus() const {
        if (status_ == nullptr) {
            AccessibleNode* node =
                new (std::nothrow) AccessibleNode(app_, Node::Status, 0);
            if (node != nullptr) {
                node->parent_ = const_cast<AccessibleNode*>(this);
                status_.Attach(node);
            }
        }
        return status_.Get();
    }

    AccessibleNode* secondSlotObject() const {
        if (app_.moreMenuOpen) {
            if (menu_ == nullptr) {
                AccessibleNode* node = new (std::nothrow) AccessibleNode(app_, Node::Menu, 0);
                if (node != nullptr) {
                    node->parent_ = const_cast<AccessibleNode*>(this);
                    node->parentChildId_ = kRootChildSecond;
                    menu_.Attach(node);
                    // ComPtr::Attach takes ownership of the initial reference.
                }
            }
            return menu_.Get();
        }
        if (listSlotVisible()) {
            if (results_ == nullptr) {
                AccessibleNode* node =
                    new (std::nothrow) AccessibleNode(app_, Node::Results, 0);
                if (node != nullptr) {
                    node->parent_ = const_cast<AccessibleNode*>(this);
                    node->parentChildId_ = kRootChildSecond;
                    results_.Attach(node);
                    // ComPtr::Attach takes ownership of the initial reference.
                }
            }
            return results_.Get();
        }
        return nullptr;
    }

    // Root slots: 1 = Search, 2 = Results (list) or Menu.
    bool secondSlotVisible() const noexcept {
        return app_.moreMenuOpen || listSlotVisible();
    }

    bool listSlotVisible() const noexcept {
        return !app_.moreMenuOpen &&
               popup::listVisible(app_.settings.window.compact, app_.appsMode,
                                  app_.text.value());
    }

    bool validRootChild(long id) const noexcept {
        if (id == kRootChildSearch) return true;
        return id >= 1 && id <= rootSlotsFor(app_).count;
    }

    long childCount() const noexcept {
        switch (kind_) {
        case Node::Root:
            return rootSlotsFor(app_).count;
        case Node::Results:
            return static_cast<long>(rowCount());
        case Node::Menu:
            return static_cast<long>(app_.moreCount);
        default:
            return 0;
        }
    }

    std::size_t rowCount() const noexcept {
        return popup::accessibleRowCount(
            popup::listVisible(app_.settings.window.compact, app_.appsMode,
                               app_.text.value()),
            app_.moreMenuOpen, app_.resultCount);
    }

    long selectionChildId() const noexcept {
        switch (kind_) {
        case Node::Results: {
            if (app_.selected >= rowCount()) return 0;
            return static_cast<long>(app_.selected + 1);
        }
        case Node::Menu:
            if (app_.moreSelected >= app_.moreCount) return 0;
            return static_cast<long>(app_.moreSelected + 1);
        default:
            return 0;
        }
    }

    // A Row's index is the absolute result index; the MSAA child id is +1.
    bool rowSelectedAbsolute() const noexcept {
        if (kind_ != Node::Row) return false;
        if (index_ >= app_.resultCount) return false;
        return app_.selected == index_;
    }

    LONG nodeState() const noexcept {
        switch (kind_) {
        case Node::Search:
            // Option A: exactly one element claims STATE_SYSTEM_FOCUSED (§6).
            return STATE_SYSTEM_FOCUSABLE |
                   (app_.focused ? STATE_SYSTEM_FOCUSED : 0);
        case Node::Row: {
            LONG state = STATE_SYSTEM_SELECTABLE;
            if (rowSelectedAbsolute()) state |= STATE_SYSTEM_SELECTED;
            if (!rowVisibleInViewport(app_, index_)) {
                state |= STATE_SYSTEM_INVISIBLE | STATE_SYSTEM_OFFSCREEN;
            }
            return state;
        }
        case Node::MenuItem: {
            LONG state = STATE_SYSTEM_SELECTABLE;
            if (app_.moreSelected == index_) state |= STATE_SYSTEM_SELECTED;
            return state;
        }
        default:
            return 0;
        }
    }

    std::wstring_view valueText() const noexcept {
        if (kind_ != Node::Search) return {};
        // While the menu is open the same row filters the actions.
        return app_.moreMenuOpen ? app_.moreFilter.value() : app_.text.value();
    }

    std::wstring_view placeholderText() const noexcept {
        // Mirrors the drawn placeholder, including the compact cold-open
        // teaching hint (U7).
        const bool collapsedColdOpen = !app_.moreMenuOpen && app_.appsMode &&
            app_.text.value().empty() &&
            !popup::listVisible(app_.settings.window.compact, app_.appsMode,
                                app_.text.value());
        return app_.moreMenuOpen
                   ? (app_.moreMenuHelp ? std::wstring_view(L"Filter help...")
                                        : std::wstring_view(L"Filter actions..."))
            : collapsedColdOpen ? coldOpenPlaceholder(app_)
            : app_.appsMode ? std::wstring_view(L"Search apps...")
                            : std::wstring_view(L"Search clipboard...");
    }

    std::wstring_view rowName() const noexcept {
        const std::wstring_view title = resultTitle(app_, index_);
        return title.empty() ? std::wstring_view(L"(empty)") : title;
    }

    std::wstring_view menuItemName() const noexcept {
        if (index_ >= app_.moreCount) return {};
        return app_.moreItems[index_].label;
    }

    AccessibleNode* nodeFromVariant(const VARIANT& varChild) const {
        if (isSelfChild(varChild)) return const_cast<AccessibleNode*>(this);
        long id = 0;
        if (!childIdFromVariant(varChild, &id)) return nullptr;
        if (id > childCount()) return nullptr;
        return childObject(id);
    }

    std::wstring nameText() const {
        switch (kind_) {
        case Node::Root:
            return std::wstring(kAppName);
        case Node::Search:
            // The Edit name must never carry the query text (Edit spec),
            // and it follows the current surface (AC9b): the filter names
            // while the More menu is open (help variant in the help list).
            return std::wstring(popup::searchNodeName(app_.moreMenuOpen,
                                                      app_.moreMenuHelp, app_.appsMode));
        case Node::Results:
            return app_.appsMode ? L"Search results" : L"Clipboard history";
        case Node::Row: {
            // AC9a: the selected row, when wheel-scrolled offscreen,
            // announces with the "(offscreen)" marker the primary cap
            // label carries — one marker in every surface.
            const bool selectedOffscreen =
                index_ == app_.selected &&
                popup::selectionOffscreen(app_.selected, app_.scrollOffset,
                                          app::visibleRowCount(app_),
                                          app_.resultCount);
            return popup::announcedRowName(rowName(), selectedOffscreen);
        }
        case Node::Menu: {
            std::wstring_view itemName;
            // AD7: help has no row to name (its band just says "Help").
            if (!app_.moreMenuHelp && moreMenuNamesItem(app_)) {
                if (app_.appsMode) {
                    const index::App* found = app::appAtResult(app_, app_.selected);
                    if (found != nullptr) itemName = found->name;
                } else if (app_.clipboard != nullptr &&
                           app_.selected < app_.results.size()) {
                    itemName =
                        app_.clipboard->PreviewAt(app_.results[app_.selected].index);
                }
            }
            return popup::menuTargetAnnouncement(itemName, app_.moreCount);
        }
        case Node::MenuItem:
            return std::wstring(menuItemName());
        case Node::Details:
            return L"Details";
        case Node::Status:
            // AE7: the status node carries ONLY the current sentence.
            return app_.statusText;
        }
        return {};
    }

    long msaaRole() const noexcept {
        switch (kind_) {
        case Node::Root: return ROLE_SYSTEM_PANE;
        case Node::Search: return ROLE_SYSTEM_TEXT;
        case Node::Results: return ROLE_SYSTEM_LIST;
        case Node::Row: return ROLE_SYSTEM_LISTITEM;
        case Node::Menu: return ROLE_SYSTEM_MENUPOPUP;
        case Node::MenuItem: return ROLE_SYSTEM_MENUITEM;
        case Node::Details: return ROLE_SYSTEM_DOCUMENT;
        case Node::Status: return ROLE_SYSTEM_STATICTEXT;
        }
        return ROLE_SYSTEM_CLIENT;
    }

public:
    // Z1: public so setStatus/clearStatus's property-changed raise can
    // read the live fold values without going through a client call.
    std::wstring helpText() const {
        switch (kind_) {
        case Node::Search: {
            // Edit spec: while the field is empty the cue banner is the
            // HelpText. U2 folds the drawn command-bar hints in after
            // it, so AT users get the same affordances sighted users
            // see in the bar. AE7: the fold stops there — the status
            // sentence lives on its own Status node (no more fold
            // flood duplicating it into every Search read), and the
            // pane's full text lives on the Details node (AE2).
            std::wstring out =
                valueText().empty() ? std::wstring(placeholderText()) : std::wstring{};
            const std::wstring hints = barHintText(app_);
            if (!hints.empty()) {
                if (!out.empty()) out += L" ";
                out += hints;
            }
            return out;
        }
        case Node::Details:
            // AE2: full pane text (accHelp + UIA HelpText route here).
            return detailsFullText(app_);
        case Node::Row:
            return resultSubtitle(app_, index_);
        default:
            return {};
        }
    }

    std::wstring descriptionText() const {
        switch (kind_) {
        case Node::Root:
            return popup::accessibleRootDescription(
                app_.statusText, currentEmptyLabel(app_),
                popup::needsEmptyState(
                    !app_.moreMenuOpen &&
                        popup::listVisible(app_.settings.window.compact, app_.appsMode,
                                           app_.text.value()),
                    app_.resultCount));
        case Node::Row: return resultSubtitle(app_, index_);
        default: return {};
        }
    }

private:
    const wchar_t* defaultActionText() const noexcept {
        switch (kind_) {
        case Node::Row: return app_.appsMode ? L"Open" : L"Paste";
        case Node::MenuItem: return menuItemActionable() ? L"Invoke" : L"";
        default: return L"";
        }
    }

    HRESULT doDefaultAction() {
        switch (kind_) {
        case Node::Row:
            invokeRowFromAt(app_, index_);
            return S_OK;
        case Node::MenuItem:
            if (!menuItemActionable()) return S_FALSE;
            invokeMenuItem();
            return S_OK;
        default:
            return S_FALSE;
        }
    }

    // AJ12: a menu row can be invoked only when it is a real action row -
    // help group captions are skipped by every selection path and must not
    // advertise Invoke either.
    bool menuItemActionable() const noexcept {
        return kind_ == Node::MenuItem && index_ < app_.moreCount &&
               popup::menuRowSelectable(app_.moreItems[index_]);
    }

    long controlType() const noexcept {
        switch (kind_) {
        case Node::Root: return UIA_PaneControlTypeId;
        case Node::Search: return UIA_EditControlTypeId;
        case Node::Results: return UIA_ListControlTypeId;
        case Node::Row: return UIA_ListItemControlTypeId;
        case Node::Menu: return UIA_MenuControlTypeId;
        case Node::MenuItem: return UIA_MenuItemControlTypeId;
        case Node::Details: return UIA_DocumentControlTypeId;
        case Node::Status: return UIA_TextControlTypeId;
        }
        return UIA_CustomControlTypeId;
    }

    bool focusTargetIsNode(FocusTarget target) const noexcept {
        if (target.kind != kind_) return false;
        if (kind_ == Node::Row || kind_ == Node::MenuItem) {
            return target.index == index_;
        }
        return true;
    }

    void selectSelf() {
        switch (kind_) {
        case Node::Row:
            selectResult(app_, index_);
            break;
        case Node::MenuItem:
            app_.moreSelected = index_;
            app_.hoveredRow = -1;
            draw(app_);
            notifySelectionEvent(app_, Node::MenuItem, index_);
            break;
        default:
            break;
        }
    }

    void invokeMenuItem() {
        if (index_ >= app_.moreCount) return;
        executeMoreAction(app_.popup, app_, app_.moreItems[index_].action);
    }

    bool nodeScreenRect(long* pxLeft, long* pyTop, long* pcxWidth,
                        long* pcyHeight) const {
        if (app_.popup == nullptr) return false;
        const float scale = static_cast<float>(app_.dpi) / 96.0f;
        POINT origin{0, 0};
        if (!ClientToScreen(app_.popup, &origin)) return false;
        const details_layout::Widths widths = popupWidths(app_);
        const float listW = static_cast<float>(widths.listDip);
        switch (kind_) {
        case Node::Root: {
            RECT rect{};
            if (!GetClientRect(app_.popup, &rect)) return false;
            *pxLeft = origin.x;
            *pyTop = origin.y;
            *pcxWidth = rect.right - rect.left;
            *pcyHeight = rect.bottom - rect.top;
            return true;
        }
        case Node::Search:
            // AR6: the search row is the popup's top band - it spans the
            // details pane column too when the pane is open.
            *pxLeft = origin.x;
            *pyTop = origin.y;
            *pcxWidth = static_cast<long>(std::lround(
                (listW + static_cast<float>(widths.paneDip)) * scale));
            *pcyHeight = static_cast<long>(std::lround(popup::searchRowHeightDip(render::textScaleFactor()) * scale));
            return true;
        case Node::Results: {
            // Scroll-aware (W4): the container starts below any header
            // drawn above the first visible row and spans the rows plus
            // any mid-window headers — the same set height/draw reserve.
            const int shown = std::max(1, static_cast<int>(app::visibleRowCount(app_)));
            const int headersAll = sectionHeaderCount(app_);
            int headersTop = 0;
            if (app_.resultCount > 0) {
                const SectionPlan plan = planSections(app_);
                std::array<std::size_t, 2> firstRows{};
                const std::size_t count = sectionFirstRows(plan, firstRows);
                headersTop = static_cast<int>(popup::sectionHeadersAboveRow(
                    std::span<const std::size_t>(firstRows.data(), count),
                    app_.scrollOffset, 0));
            }
            const float band = popup::sectionHeaderHeightDip(render::textScaleFactor());
            const float topDip = popup::searchRowHeightDip(render::textScaleFactor()) +
                                 static_cast<float>(headersTop) * band;
            const float heightDip =
                static_cast<float>(shown) * popup::resultRowHeightDip(render::textScaleFactor()) +
                static_cast<float>(std::max(0, headersAll - headersTop)) * band;
            *pxLeft = origin.x;
            *pyTop = origin.y + static_cast<long>(std::lround(topDip * scale));
            *pcxWidth = static_cast<long>(std::lround(listW * scale));
            *pcyHeight = static_cast<long>(std::lround(heightDip * scale));
            return true;
        }
        case Node::Row: {
            RECT rect{};
            if (!rowScreenRect(app_, index_, &rect)) return false;
            *pxLeft = rect.left;
            *pyTop = rect.top;
            *pcxWidth = rect.right - rect.left;
            *pcyHeight = rect.bottom - rect.top;
            return true;
        }
        case Node::Menu: {
            // AD10: the card spans the visible viewport rows only.
            const float textScale = render::textScaleFactor();
            const int rows =
                app_.moreCount > 0
                    ? static_cast<int>(menuVisibleCountFor(app_, app_.moreCount))
                    : 1;
            const MenuHeaderFlags flags = menuHeaderFlags(app_);
            const float topDip = popup::searchRowHeightDip(textScale) +
                                 popup::menuTopGapDip(textScale);
            // AY5: the card's side margin is the scaled command-bar margin
            // (the painter and moreMenuRowAtPoint use the same value).
            const float cardMargin = popup::commandBarMarginDip(textScale);
            *pxLeft = origin.x + static_cast<long>(std::lround(cardMargin * scale));
            *pyTop = origin.y + static_cast<long>(std::lround(topDip * scale));
            *pcxWidth = static_cast<long>(
                std::lround((listW - 2.0f * cardMargin) * scale));
            // AS1: the card is as tall as its mixed-height rows really are.
            *pcyHeight = static_cast<long>(std::lround(
                ((moreMenuNamesItem(app_) ? popup::sectionHeaderHeightDip(textScale) : 0.0f) +
                 popup::menuRowsHeightDip(flags.span(), app_.moreMenuHelp, textScale,
                                          app_.moreScrollOffset,
                                          static_cast<std::size_t>(rows)) +
                 popup::menuCardPaddingDip(textScale)) *
                scale));
            return true;
        }
        case Node::MenuItem: {
            if (index_ >= app_.moreCount) return false;
            // AD10: only viewport rows have a screen rect (like result
            // rows offscreen); the offset keeps hit-test/painter in step.
            if (index_ < app_.moreScrollOffset) return false;
            if (index_ - app_.moreScrollOffset >=
                menuVisibleCountFor(app_, app_.moreCount)) {
                return false;
            }
            const float textScale = render::textScaleFactor();
            const MenuHeaderFlags flags = menuHeaderFlags(app_);
            const float topDip = popup::searchRowHeightDip(textScale) +
                                 popup::menuTopGapDip(textScale) +
                                 (moreMenuNamesItem(app_) ? popup::sectionHeaderHeightDip(textScale)
                                                          : 0.0f) +
                                 popup::menuRowPaddingDip(textScale) +
                                 // AS1: mixed heights above this row.
                                 popup::menuRowsHeightDip(flags.span(), app_.moreMenuHelp,
                                                          textScale, app_.moreScrollOffset,
                                                          index_ - app_.moreScrollOffset);
            // Same rect hit-testing uses (popup::moreMenuRowAtPoint): card
            // left inset by the 4-DIP row inset, width minus both insets.
            // AY5: the card margin follows the text factor like the bar's.
            const float cardMargin = popup::commandBarMarginDip(textScale);
            *pxLeft = origin.x +
                      static_cast<long>(std::lround((cardMargin + 4.0f) * scale));
            *pyTop = origin.y + static_cast<long>(std::lround(topDip * scale));
            *pcxWidth = static_cast<long>(
                std::lround((listW - 2.0f * cardMargin - 8.0f) * scale));
            *pcyHeight = static_cast<long>(std::lround(
                popup::menuRowBandDip(
                    app_.moreMenuHelp,
                    app_.moreItems[index_].action == popup::MoreAction::HelpHeader,
                    textScale) *
                scale));
            return true;
        }
        case Node::Details: {
            // AE2: the pane band right of the list, below the search row.
            RECT rect{};
            if (!GetClientRect(app_.popup, &rect)) return false;
            const float paneDip = static_cast<float>(widths.paneDip);
            if (paneDip <= 0.0f) return false;
            const float topDip = popup::searchRowHeightDip(render::textScaleFactor());
            *pxLeft = origin.x + static_cast<long>(std::lround(listW * scale));
            *pyTop = origin.y + static_cast<long>(std::lround(topDip * scale));
            *pcxWidth = static_cast<long>(std::lround(paneDip * scale));
            *pcyHeight = std::max(0L, (rect.bottom - rect.top) -
                                         static_cast<long>(std::lround(topDip * scale)));
            return true;
        }
        case Node::Status: {
            // AE7/AE6: the status sentence's own line — the bar's last
            // line at the window bottom, spanning the list width.
            // AF11(ii): with no sentence live the node is empty — a
            // zero-height rect at the window bottom, never a phantom
            // bar-height rect pointing at the last caps line.
            RECT rect{};
            if (!GetClientRect(app_.popup, &rect)) return false;
            const float barH =
                popup::commandBarHeightDip(render::textScaleFactor());
            *pxLeft = origin.x;
            *pcxWidth = static_cast<long>(std::lround(listW * scale));
            if (app_.statusText.empty()) {
                *pyTop = origin.y + (rect.bottom - rect.top);
                *pcyHeight = 0;
                return true;
            }
            *pyTop = origin.y + (rect.bottom - rect.top) -
                     static_cast<long>(std::lround(barH * scale));
            *pcyHeight = static_cast<long>(std::lround(barH * scale));
            return true;
        }
        }
        return false;
    }

    // AH7: the details pane is a document, not one blob. The Details node
    // exposes UIA TextPattern (ITextProvider) over the full entry text and
    // accepts a selection, so AT can navigate by character/word/line and
    // copy fragments. A range is a [start, end) offset pair into the live
    // text, clamped on every call; the selection persists on this node.
    class TextRange final : public ITextRangeProvider,
                            public Microsoft::WRL::FtmBase {
    public:
        TextRange(AccessibleNode* owner, std::size_t start, std::size_t end)
            : owner_(owner), start_(start), end_(end) {
            owner_->AddRef();
        }
        TextRange(const TextRange&) = delete;
        TextRange& operator=(const TextRange&) = delete;
        // The range reads its enclosing node and hands it out from
        // GetEnclosingElement, so it holds one reference - released here.
        // Without this, every AT call leaked a range and a node reference.
        ~TextRange() {
            if (owner_ != nullptr) owner_->Release();
        }

        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
            if (ppvObject == nullptr) return E_POINTER;
            *ppvObject = nullptr;
            if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITextRangeProvider)) {
                *ppvObject = static_cast<ITextRangeProvider*>(this);
                AddRef();
                return S_OK;
            }
            if (IsEqualIID(riid, IID_IMarshal) || IsEqualIID(riid, IID_IAgileObject)) {
                void* pv = nullptr;
                if (FtmBase::CanCastTo(riid, &pv)) {
                    *ppvObject = pv;
                    AddRef();
                    return S_OK;
                }
            }
            return E_NOINTERFACE;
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

        // ITextRangeProvider ------------------------------------------------
        HRESULT STDMETHODCALLTYPE Clone(ITextRangeProvider** pRetVal) override {
            if (pRetVal == nullptr) return E_INVALIDARG;
            *pRetVal = new (std::nothrow) TextRange(owner_, start_, end_);
            return *pRetVal != nullptr ? S_OK : E_OUTOFMEMORY;
        }

        HRESULT STDMETHODCALLTYPE Compare(ITextRangeProvider* range,
                                         BOOL* pRetVal) override {
            if (range == nullptr || pRetVal == nullptr) return E_INVALIDARG;
            TextRange* other = dynamic_cast<TextRange*>(range);
            if (other == nullptr) return E_INVALIDARG;
            *pRetVal = (start_ == other->start_ && end_ == other->end_) ? TRUE : FALSE;
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE CompareEndpoints(
            TextPatternRangeEndpoint endpoint, ITextRangeProvider* targetRange,
            TextPatternRangeEndpoint targetEndpoint, int* pRetVal) override {
            if (targetRange == nullptr || pRetVal == nullptr) return E_INVALIDARG;
            TextRange* other = dynamic_cast<TextRange*>(targetRange);
            if (other == nullptr) return E_INVALIDARG;
            const std::size_t mine = Endpoint(endpoint);
            const std::size_t theirs = other->Endpoint(targetEndpoint);
            *pRetVal = mine < theirs ? -1 : (mine > theirs ? 1 : 0);
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE ExpandToEnclosingUnit(TextUnit unit) override {
            const std::wstring text = ReadText();
            ClampTo(text.size());
            switch (unit) {
            case TextUnit_Character:
                if (start_ == end_) {
                    start_ = PrevChar(text, start_);
                    end_ = NextChar(text, start_);
                }
                break;
            case TextUnit_Word: {
                std::size_t first = start_;
                std::size_t last = end_;
                if (first == last) {
                    last = NextChar(text, first);
                }
                while (first > 0 && IsWordChar(text[first - 1])) --first;
                while (last < text.size() && IsWordChar(text[last])) ++last;
                start_ = first;
                end_ = last;
                break;
            }
            case TextUnit_Line: {
                std::size_t first = start_ == 0 ? 0
                                               : text.rfind(L'\n', start_ - 1);
                first = first == std::wstring::npos ? 0 : first + 1;
                std::size_t last = text.find(L'\n', end_);
                if (last == std::wstring::npos) last = text.size();
                start_ = first;
                end_ = last;
                break;
            }
            case TextUnit_Paragraph: {
                // AJ12/D5: a paragraph is a run of lines up to a blank line
                // (two consecutive line breaks), not one line. The old code
                // aliased Paragraph to Line. AL14: the pure helpers in
                // input.h treat CRLF blank lines like LF ones.
                start_ = input::paragraphBoundaryStart(text, start_);
                end_ = input::paragraphBoundaryEnd(text, end_);
                break;
            }
            case TextUnit_Document:
                start_ = 0;
                end_ = text.size();
                break;
            default:
                break;
            }
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE FindAttribute(TEXTATTRIBUTEID,
                                               VARIANT, BOOL,
                                               ITextRangeProvider** pRetVal) override {
            // No attributes are exposed (GetAttributeValue is always
            // VT_EMPTY), so nothing can match: a null range, per the
            // contract for "not found".
            if (pRetVal == nullptr) return E_INVALIDARG;
            *pRetVal = nullptr;
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE FindText(BSTR text, BOOL backward, BOOL ignoreCase,
                                          ITextRangeProvider** pRetVal) override {
            if (text == nullptr || pRetVal == nullptr) return E_INVALIDARG;
            *pRetVal = nullptr;
            std::wstring needle(text, SysStringLen(text));
            if (needle.empty()) return E_INVALIDARG;
            const std::wstring haystack = ReadText();
            ClampTo(haystack.size());
            const std::wstring_view window(haystack.data() + start_, end_ - start_);
            const auto fold = [ignoreCase](std::wstring_view in) {
                std::wstring out(in);
                if (ignoreCase) {
                    for (wchar_t& c : out) {
                        c = static_cast<wchar_t>(std::towlower(static_cast<wint_t>(c)));
                    }
                }
                return out;
            };
            const std::wstring foldedWindow = fold(window);
            const std::wstring foldedNeedle = fold(needle);
            const std::size_t found = backward ? foldedWindow.rfind(foldedNeedle)
                                              : foldedWindow.find(foldedNeedle);
            if (found == std::wstring::npos) return S_OK;
            *pRetVal = new (std::nothrow)
                TextRange(owner_, start_ + found, start_ + found + needle.size());
            return *pRetVal != nullptr ? S_OK : E_OUTOFMEMORY;
        }

        HRESULT STDMETHODCALLTYPE GetAttributeValue(TEXTATTRIBUTEID,
                                                    VARIANT* pRetVal) override {
            if (pRetVal == nullptr) return E_INVALIDARG;
            // Unsupported attribute: an empty variant, per the contract.
            VariantInit(pRetVal);
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE GetBoundingRectangles(SAFEARRAY** pRetVal) override {
            if (pRetVal == nullptr) return E_INVALIDARG;
            // The painted layout is not exposed for hit-testing here; an
            // empty array is the documented answer for "no rectangles".
            *pRetVal = SafeArrayCreateVector(VT_R8, 0, 0);
            return *pRetVal != nullptr ? S_OK : E_OUTOFMEMORY;
        }

        HRESULT STDMETHODCALLTYPE GetEnclosingElement(
            IRawElementProviderSimple** pRetVal) override {
            if (pRetVal == nullptr) return E_INVALIDARG;
            *pRetVal = static_cast<IRawElementProviderSimple*>(owner_);
            owner_->AddRef();
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE GetChildren(SAFEARRAY** pRetVal) override {
            if (pRetVal == nullptr) return E_INVALIDARG;
            // D5: the document text has no child elements - an EMPTY array,
            // not a null pointer (clients iterate the returned array).
            *pRetVal = SafeArrayCreateVector(VT_UNKNOWN, 0, 0);
            return *pRetVal != nullptr ? S_OK : E_OUTOFMEMORY;
        }

        HRESULT STDMETHODCALLTYPE GetText(int maxLength, BSTR* pRetVal) override {
            if (pRetVal == nullptr) return E_INVALIDARG;
            const std::wstring text = ReadText();
            ClampTo(text.size());
            const std::size_t window = end_ - start_;
            const std::size_t length =
                maxLength < 0 ? window
                              : std::min(window, static_cast<std::size_t>(maxLength));
            return setBstr(pRetVal, std::wstring_view(text).substr(start_, length));
        }

        HRESULT STDMETHODCALLTYPE Move(TextUnit unit, int count, int* pRetVal) override {
            if (count == 0) {
                // Nothing to move: a zero count leaves the range untouched
                // (collapsing to start_ here was wrong).
                if (pRetVal != nullptr) *pRetVal = 0;
                return S_OK;
            }
            const std::wstring text = ReadText();
            ClampTo(text.size());
            std::size_t position = start_;
            int moved = 0;
            if (count > 0) {
                for (; moved < count; ++moved) {
                    const std::size_t next = StepForward(text, position, unit);
                    if (next == position) break;
                    position = next;
                }
            } else {
                for (; moved > count; --moved) {
                    const std::size_t previous = StepBackward(text, position, unit);
                    if (previous == position) break;
                    position = previous;
                }
            }
            start_ = end_ = position;
            if (pRetVal != nullptr) *pRetVal = moved;
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE MoveEndpointByRange(
            TextPatternRangeEndpoint endpoint, ITextRangeProvider* targetRange,
            TextPatternRangeEndpoint targetEndpoint) override {
            if (targetRange == nullptr) return E_INVALIDARG;
            TextRange* other = dynamic_cast<TextRange*>(targetRange);
            if (other == nullptr) return E_INVALIDARG;
            SetEndpoint(endpoint, other->Endpoint(targetEndpoint));
            CollapseCrossed();
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE MoveEndpointByUnit(
            TextPatternRangeEndpoint endpoint, TextUnit unit, int count,
            int* pRetVal) override {
            const std::wstring text = ReadText();
            ClampTo(text.size());
            std::size_t position = Endpoint(endpoint);
            int moved = 0;
            if (count > 0) {
                for (; moved < count; ++moved) {
                    const std::size_t next = StepForward(text, position, unit);
                    if (next == position) break;
                    position = next;
                }
            } else {
                for (; moved > count; --moved) {
                    const std::size_t previous = StepBackward(text, position, unit);
                    if (previous == position) break;
                    position = previous;
                }
            }
            SetEndpoint(endpoint, position);
            CollapseCrossed();
            if (pRetVal != nullptr) *pRetVal = moved;
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE Select() override {
            owner_->textSelStart_ = start_;
            owner_->textSelEnd_ = end_;
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE AddToSelection() override {
            // Single selection: adding is selecting.
            return Select();
        }

        HRESULT STDMETHODCALLTYPE RemoveFromSelection() override {
            if (owner_->textSelStart_ == start_ && owner_->textSelEnd_ == end_) {
                owner_->textSelStart_ = start_;
                owner_->textSelEnd_ = start_;
            }
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE ScrollIntoView(BOOL) override {
            // The pane owns its scroll offset; nothing to move from AT.
            return S_OK;
        }

    private:
        std::wstring ReadText() const { return detailsFullText(owner_->app_); }

        void ClampTo(std::size_t length) noexcept {
            if (start_ > length) start_ = length;
            if (end_ > length) end_ = length;
            if (start_ > end_) std::swap(start_, end_);
        }

        void CollapseCrossed() noexcept {
            if (start_ > end_) {
                if (startEndpointLast_) end_ = start_;
                else start_ = end_;
            }
            startEndpointLast_ = false;
        }

        std::size_t Endpoint(TextPatternRangeEndpoint endpoint) const noexcept {
            return endpoint == TextPatternRangeEndpoint_Start ? start_ : end_;
        }

        void SetEndpoint(TextPatternRangeEndpoint endpoint, std::size_t value) noexcept {
            startEndpointLast_ = endpoint == TextPatternRangeEndpoint_Start;
            if (endpoint == TextPatternRangeEndpoint_Start) start_ = value;
            else end_ = value;
        }

        static bool IsHigh(wchar_t c) noexcept { return c >= 0xD800 && c <= 0xDBFF; }
        static bool IsLow(wchar_t c) noexcept { return c >= 0xDC00 && c <= 0xDFFF; }

        static std::size_t NextChar(const std::wstring& text, std::size_t pos) noexcept {
            if (pos >= text.size()) return text.size();
            ++pos;
            if (pos < text.size() && IsHigh(text[pos - 1]) && IsLow(text[pos])) ++pos;
            return pos;
        }

        static std::size_t PrevChar(const std::wstring& text, std::size_t pos) noexcept {
            if (pos == 0) return 0;
            --pos;
            if (pos > 0 && IsLow(text[pos]) && IsHigh(text[pos - 1])) --pos;
            return pos;
        }

        static bool IsWordChar(wchar_t c) noexcept {
            return std::iswalnum(static_cast<wint_t>(c)) != 0 || c == L'\'' ||
                   c == L'_' || c == L'-';
        }

        static std::size_t StepForward(const std::wstring& text, std::size_t pos,
                                       TextUnit unit) {
            switch (unit) {
            case TextUnit_Character:
                return NextChar(text, pos);
            case TextUnit_Word:
                while (pos < text.size() && !IsWordChar(text[pos])) pos = NextChar(text, pos);
                while (pos < text.size() && IsWordChar(text[pos])) pos = NextChar(text, pos);
                return pos;
            case TextUnit_Line: {
                const std::size_t newline = text.find(L'\n', pos);
                return newline == std::wstring::npos ? text.size() : newline + 1;
            }
            case TextUnit_Paragraph: {
                // D5: a paragraph is a run of text separated by blank lines,
                // not one visual line - skip the line's newline and any
                // following empty lines so the next paragraph starts here.
                // AL14: CRLF-aware via input.h.
                return input::paragraphStepForward(text, pos);
            }
            case TextUnit_Document:
                return text.size();
            default:
                return NextChar(text, pos);
            }
        }

        static std::size_t StepBackward(const std::wstring& text, std::size_t pos,
                                        TextUnit unit) {
            switch (unit) {
            case TextUnit_Character:
                return PrevChar(text, pos);
            case TextUnit_Word:
                while (pos > 0 && !IsWordChar(text[pos - 1])) pos = PrevChar(text, pos);
                while (pos > 0 && IsWordChar(text[pos - 1])) pos = PrevChar(text, pos);
                return pos;
            case TextUnit_Line: {
                if (pos == 0) return 0;
                std::size_t end = pos;
                if (text[end - 1] == L'\n') --end;
                const std::size_t newline =
                    end == 0 ? std::wstring::npos : text.rfind(L'\n', end - 1);
                return newline == std::wstring::npos ? 0 : newline + 1;
            }
            case TextUnit_Paragraph: {
                // D5: mirror StepForward's paragraph rule - walk back over the
                // empty lines that separate paragraphs. AL14: CRLF-aware.
                return input::paragraphStepBackward(text, pos);
            }
            case TextUnit_Document:
                return 0;
            default:
                return PrevChar(text, pos);
            }
        }

        AccessibleNode* owner_;
        std::size_t start_;
        std::size_t end_;
        // Which endpoint the last SetEndpoint touched, for CollapseCrossed.
        bool startEndpointLast_ = false;
        std::atomic<ULONG> refCount_{1};
    };

    // ITextProvider (AH7: Details node only) --------------------------------
    // Builds a VT_UNKNOWN array from freshly created ranges. Ownership:
    // SafeArrayPutElement AddRefs interface elements (verified 1 -> 2 on put,
    // -> 1 on SafeArrayDestroy), so the caller's creation reference is
    // released here in every case - on success the array owns its own
    // reference, on failure the destroyed array drops whatever it took.
    static SAFEARRAY* RangeArray(std::span<ITextRangeProvider* const> ranges) {
        SAFEARRAY* array =
            SafeArrayCreateVector(VT_UNKNOWN, 0, static_cast<ULONG>(ranges.size()));
        if (array == nullptr) {
            for (ITextRangeProvider* range : ranges) {
                if (range != nullptr) range->Release();
            }
            return nullptr;
        }
        for (LONG i = 0; i < static_cast<LONG>(ranges.size()); ++i) {
            ITextRangeProvider* range = ranges[static_cast<std::size_t>(i)];
            const HRESULT put = SafeArrayPutElement(array, &i, range);
            if (range != nullptr) range->Release();
            if (FAILED(put)) {
                SafeArrayDestroy(array);
                return nullptr;
            }
        }
        return array;
    }

    HRESULT STDMETHODCALLTYPE RangeFromPoint(UiaPoint, ITextRangeProvider** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = nullptr;
        // The painted layout is not exposed for point hit-testing; no range.
        return E_INVALIDARG;
    }

    HRESULT STDMETHODCALLTYPE RangeFromChild(IRawElementProviderSimple*,
                                            ITextRangeProvider** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = nullptr;
        // The document has no child elements.
        return E_INVALIDARG;
    }

    HRESULT STDMETHODCALLTYPE GetVisibleRanges(SAFEARRAY** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = nullptr;
        const std::wstring text = detailsFullText(app_);
        ITextRangeProvider* range = new (std::nothrow) TextRange(this, 0, text.size());
        if (range == nullptr) return E_OUTOFMEMORY;
        *pRetVal = RangeArray(std::span<ITextRangeProvider* const>(&range, 1));
        // RangeArray consumed the creation reference either way.
        return *pRetVal != nullptr ? S_OK : E_OUTOFMEMORY;
    }

    HRESULT STDMETHODCALLTYPE get_DocumentRange(ITextRangeProvider** pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        const std::wstring text = detailsFullText(app_);
        *pRetVal = new (std::nothrow) TextRange(this, 0, text.size());
        return *pRetVal != nullptr ? S_OK : E_OUTOFMEMORY;
    }

    HRESULT STDMETHODCALLTYPE get_SupportedTextSelection(
        SupportedTextSelection* pRetVal) override {
        if (pRetVal == nullptr) return E_INVALIDARG;
        *pRetVal = SupportedTextSelection_Single;
        return S_OK;
    }

    AppState& app_;
    Node kind_;
    std::size_t index_;
    mutable AccessibleNode* parent_ = nullptr;
    mutable long parentChildId_ = CHILDID_SELF;
    std::atomic<ULONG> refCount_{1};
    // AH7: the details text selection exposed through TextPattern
    // (Select/AddToSelection) and returned by GetSelection; offsets into
    // the live details text, clamped on every read.
    std::size_t textSelStart_ = 0;
    std::size_t textSelEnd_ = 0;
    // Free-threaded marshaler backing IMarshal + IAgileObject comes from
    // Microsoft::WRL::FtmBase (its `marshaller_`, created in FtmBase()).
    // Child cache. Rows keep their id regardless of scrolling; a new query may
    // change what an id points at, and the proxy re-queries after StructureChanged.
    // The cache is lazy and created on demand, so the factory methods that
    // populate it are const and the members are mutable.
    mutable Microsoft::WRL::ComPtr<AccessibleNode> search_;
    mutable Microsoft::WRL::ComPtr<AccessibleNode> results_;
    mutable Microsoft::WRL::ComPtr<AccessibleNode> menu_;
    mutable Microsoft::WRL::ComPtr<AccessibleNode> details_;
    mutable Microsoft::WRL::ComPtr<AccessibleNode> status_;
    mutable std::vector<Microsoft::WRL::ComPtr<AccessibleNode>> rows_;
    mutable std::vector<Microsoft::WRL::ComPtr<AccessibleNode>> menuItems_;
};

// Option A: the Edit owns UIA focus in every state (uia-search-menu.md §7).
// The MSAA client object is created on the first WM_GETOBJECT and kept alive
// for the rest of the process. It reads live state on every call, so it never
// needs rebuilding, and holding a reference here keeps it valid while a
// client marshals the interface into another process.
Microsoft::WRL::ComPtr<AccessibleNode> g_accessibleRoot;

// Resolves the live UIA provider for a root child slot so nested elements can
// be named by UIA events. Returns nullptr while the slot is not reachable
// (compact collapsed, menu closed, ...).
AccessibleNode* accessibleSlotObject(AppState& app, long slot) noexcept {
    (void)app;
    if (!g_accessibleRoot) return nullptr;
    return g_accessibleRoot->childObject(slot);
}

void notifySelectionEvent(AppState& app, Node kind, std::size_t index) noexcept {
    if (!app.visible) return;
    const long child = static_cast<long>(index + 1);
    AccessibleNode* provider = nullptr;
    if (kind == Node::Row) {
        AccessibleNode* results = accessibleSlotObject(app, 2);
        if (results != nullptr) {
            provider = results->childObject(child);
        }
    } else if (kind == Node::MenuItem) {
        AccessibleNode* menu = accessibleSlotObject(app, 2);
        if (menu != nullptr) {
            provider = menu->childObject(child);
        }
    }
    // Legacy MSAA clients still get a selection event. In the nested tree the
    // proxy also receives the native UIA event on the concrete row/menu item;
    // WinEvent has no non-window object id for the Results/Menu container.
    notifyAccessibleEvent(app, EVENT_OBJECT_SELECTION, child);
    if (provider == nullptr) return;
    UiaRaiseAutomationEvent(
        static_cast<IRawElementProviderSimple*>(provider),
        UIA_SelectionItem_ElementSelectedEventId);
    // AL4 (safe code-hardening, focus policy unchanged): also raise the
    // SelectionItem IsSelected property change (false -> true here; the
    // previously selected row's poll already reads false live, and
    // ElementSelected above signals the move). UIA clients that track
    // selection by property instead of focus get a truthful event
    // without rows becoming focusable (pass-23 policy kept). Live
    // NVDA/Narrator announcement remains a user-run probe (ui-spec 4.5).
    VARIANT oldValue{};
    VariantInit(&oldValue);
    oldValue.vt = VT_BOOL;
    oldValue.boolVal = VARIANT_FALSE;
    VARIANT newValue{};
    VariantInit(&newValue);
    newValue.vt = VT_BOOL;
    newValue.boolVal = VARIANT_TRUE;
    UiaRaiseAutomationPropertyChangedEvent(
        static_cast<IRawElementProviderSimple*>(provider),
        UIA_SelectionItemIsSelectedPropertyId, oldValue, newValue);
    VariantClear(&oldValue);
    VariantClear(&newValue);
}

void notifyMenuOpened(AppState& app) noexcept {
    if (!app.visible) return;
    // UIA-native: the MSAA bridge resolves MENUPOPUP events to the root Pane
    // and ignores the child id, so the MenuOpened source could never be the
    // Menu element through the WinEvent. Raise it on the Menu provider itself
    // and do not raise the WinEvent too, or the boundary is announced twice.
    AccessibleNode* menu = accessibleSlotObject(app, 2);
    if (menu == nullptr) return;
    UiaRaiseAutomationEvent(static_cast<IRawElementProviderSimple*>(menu),
                            UIA_MenuOpenedEventId);
}

void notifyMenuClosed(AppState& app) noexcept {
    // Raised before the menu state is cleared, while slot 2 is still the Menu
    // element (closeMoreMenu calls this first).
    if (!app.visible) return;
    AccessibleNode* menu = accessibleSlotObject(app, 2);
    if (menu == nullptr) return;
    UiaRaiseAutomationEvent(static_cast<IRawElementProviderSimple*>(menu),
                            UIA_MenuClosedEventId);
}

// Z1 + AE7: push a status-sentence change. The dedicated Status node
// (carrying ONLY the sentence) is the raise target — UIA Name property
// + the MSAA name-change WinEvent on its slot. The Search fold no
// longer contains the sentence, so Search is not raised. The Root's
// description keeps carrying it for pull clients (accDescription has
// no UIA mapping, so the Root raises/supplies the same text as UIA
// HelpText — one raise per node, no doubles). Old value is VT_EMPTY
// (the live text is read on demand by clients; we do not track the
// previous sentence). No-op until an AT client has caused
// WM_GETOBJECT to create the root, mirroring notifySelectionEvent's
// provider discipline (raw provider, no AddRef — raises are
// synchronous on the UI thread like the selection/menu ones). Whether
// AT announces these raises unprompted still needs a real AT probe
// (see ui-spec §4.5) — structure only is claimed.
void notifyStatusChanged(AppState& app) noexcept {
    if (!app.visible || !g_accessibleRoot) return;
    // AF4(a): dedupe identical raises per target (Status Name, Root
    // HelpText). A persisted sentence re-announced on every
    // query-changing keystroke raised once per keystroke (20 identical
    // raises); now each target raises only when its value changes, until
    // clearStatus/hide resets the records. Tracking the pair (value,
    // target) means a target that was unreachable at raise time (compact
    // collapsed: no Status bar node) still gets its first raise when it
    // appears. Clear→set-same-text still raises (clear resets).
    const auto raise = [](AccessibleNode* node, PROPERTYID property,
                          const std::wstring& value) noexcept {
        if (node == nullptr) return;
        VARIANT oldValue{};
        VariantInit(&oldValue);
        VARIANT newValue{};
        VariantInit(&newValue);
        newValue.vt = VT_BSTR;
        newValue.bstrVal = SysAllocString(value.c_str());
        if (newValue.bstrVal != nullptr) {
            UiaRaiseAutomationPropertyChangedEvent(
                static_cast<IRawElementProviderSimple*>(node), property,
                oldValue, newValue);
            SysFreeString(newValue.bstrVal);
        }
    };
    const RootSlots slots = rootSlotsFor(app);
    if (slots.status) {
        AccessibleNode* statusNode = accessibleSlotObject(app, slots.statusId);
        if (statusNode != nullptr &&
            !(app.statusRaiseLastValid && app.statusRaiseLastText == app.statusText)) {
            raise(statusNode, UIA_NamePropertyId, app.statusText);
            notifyAccessibleEvent(app, EVENT_OBJECT_NAMECHANGE, slots.statusId);
            app.statusRaiseLastText = app.statusText;
            app.statusRaiseLastValid = true;
        }
    }
    const std::wstring rootText = g_accessibleRoot->descriptionText();
    if (app.statusRaiseRootValid && app.statusRaiseRootText == rootText) return;
    raise(g_accessibleRoot.Get(), UIA_HelpTextPropertyId, rootText);
    app.statusRaiseRootText = rootText;
    app.statusRaiseRootValid = true;
}

void ensureAccessibleRoot(AppState& app) {
    if (g_accessibleRoot) return;
    AccessibleNode* root = new (std::nothrow) AccessibleNode(app, Node::Root, 0);
    if (root != nullptr) {
        // The node starts at refcount 1 and Attach does not AddRef, so the
        // ComPtr takes that reference over. Releasing here would delete it and
        // leave g_accessibleRoot dangling.
        g_accessibleRoot.Attach(root);
    }
}

LRESULT accessibilityObject(AppState& app, WPARAM wParam) {
    ensureAccessibleRoot(app);
    if (!g_accessibleRoot) return 0;
    return LresultFromObject(IID_IAccessible, wParam,
                             static_cast<IUnknown*>(static_cast<IAccessible*>(g_accessibleRoot.Get())));
}

// UIA's WM_GETOBJECT with UiaRootObjectId asks for the raw provider directly;
// answering it with LresultFromObject would hand out the IAccessible and make
// the proxy fall back to field-by-field identity comparison.
LRESULT accessibilityRawObject(AppState& app, HWND hwnd, WPARAM wParam, LPARAM lParam) {
    ensureAccessibleRoot(app);
    if (!g_accessibleRoot) return 0;
    return UiaReturnRawElementProvider(
        hwnd, wParam, lParam,
        static_cast<IRawElementProviderSimple*>(g_accessibleRoot.Get()));
}

// Z7: the details-pane toggle shared by the menu item, the Ctrl+D chord
// and the Details bar cap. Clipboard-only; with no entry to show it says
// so instead of latching state that only applies to a later selection.
void toggleDetails(AppState& app, int target) {
    // AD6: never silently dead — Apps (and a missing history) explain.
    if (app.appsMode || app.clipboard == nullptr) {
        setStatus(app, status::detailsClipboardOnly());
        return;
    }
    if (target >= 0) {
        app.detailsOpen = !app.detailsOpen;
        // AA7.3: a stale failure sentence must not paint over the pane
        // context change; toggling ends the previous sentence's context.
        clearStatus(app);
    } else {
        setStatus(app, status::nothingSelected());
    }
}

void togglePinSelected(AppState& app, int target) {
    // Demo mode owns an in-memory history, so pinning there is safe and lets the
    // demo surface show the pin marker; nothing is written to disk.
    // AH2: the target is the cap target for a cap click, the selection for Ctrl+P.
    if (app.clipboard == nullptr || target < 0) {
        setStatus(app, status::nothingSelected());
        return;
    }
    const std::size_t index =
        app.results[static_cast<std::size_t>(target)].index;
    const clipboard::Entry* entry = app.clipboard->EntryAt(index);
    if (entry == nullptr) {
        setStatus(app, status::nothingSelected());
        return;
    }
    const bool pinning = !entry->pinned;
    const std::wstring_view preview = app.clipboard->PreviewAt(index);
    if (app.clipboard->SetPinned(index, pinning)) {
        markHistoryChanged(app);
        setStatus(app, pinning ? status::pinnedEntry(preview)
                               : status::unpinnedEntry(preview));
    } else if (pinning) {
        // The index is valid and the flag differs, so a refused pin is the
        // pinned-size budget (`History::SetPinned`); an unpin never refuses.
        setStatus(app, status::pinSizeLimitReached());
    } else {
        // AA7.3 audit: the pin toggle always sets its own sentence, so
        // no stale failure can survive it; this unreachable unpin-refusal
        // still clears rather than leaving the old sentence up.
        clearStatus(app);
    }
}

void deleteSelected(AppState& app, int target) {
    if (app.demoMode) return;
    // AH2: the target is the cap target for the Del cap click, the
    // keyboard selection for the Delete key; hover never re-binds the key.
    if (app.clipboard == nullptr || target < 0) {
        setStatus(app, status::nothingSelected());
        return;
    }
    const std::size_t index =
        app.results[static_cast<std::size_t>(target)].index;
    // Form the sentence before removing: the preview view dies with the entry.
    // AB4: the tail follows the next-undo truth table at producer time.
    const std::wstring sentence =
        status::deletedEntry(app.clipboard->PreviewAt(index), app.text.hasUndo());
    if (app.clipboard->Remove(index)) {
        // AD1: the hovered row itself was deleted — drop hover so the
        // target recomputes onto the keyboard selection instead of
        // pointing at whatever slid into the hovered slot.
        app.hoveredRow = -1;
        markHistoryChanged(app);
        setStatus(app, sentence);
    } else {
        setStatus(app, status::deleteFailure());
    }
}

// Session-only undo for the last delete/clear-all (Ctrl+Z, Clipboard mode).
// Restores through the same markHistoryChanged save path as the removal,
// then re-ranks now so the selection can land on the first restored entry
// (the dispatch refresh that follows sees the synced revision and leaves
// the selection where this puts it). Returns false when there is nothing
// to undo (in demo mode the snapshot is always empty: removals never run).
bool undoLastDelete(AppState& app) {
    if (app.clipboard == nullptr) return false;
    std::size_t restored = 0;
    std::size_t firstIndex = 0;
    if (app.clipboard->UndoRemove(restored, firstIndex) == 0) {
        setStatus(app, status::nothingToUndo());
        return false;
    }
    markHistoryChanged(app);
    setStatus(app, restored == 1
                       ? status::restoredEntry(app.clipboard->PreviewAt(firstIndex))
                       : status::restoredCleared(restored));
    app::refreshResults(app);
    const std::size_t count = std::min(app.resultCount, app.results.size());
    for (std::size_t i = 0; i < count; ++i) {
        if (app.results[i].index == firstIndex) {
            app::moveSelection(app, static_cast<int>(i) - static_cast<int>(app.selected));
            break;
        }
    }
    return true;
}

// Shared clear-all path (Ctrl+Shift+Delete and the menu item): removes
// every unpinned entry through the same snapshot/undo and sentence flow.
// Arm-and-confirm: the first invocation only arms (a changed count
// re-arms); a second invocation at the unchanged count executes.
void clearUnpinnedWithSentence(AppState& app) {
    if (app.demoMode || app.clipboard == nullptr) return;
    std::size_t unpinned = 0;
    for (const clipboard::Entry& entry : app.clipboard->Entries()) {
        if (!entry.pinned) ++unpinned;
    }
    if (unpinned > 0 &&
        !popup::clearAllConfirmed(app.clearAllArmed, app.clearAllArmedCount, unpinned)) {
        app.clearAllArmed = true;
        app.clearAllArmedCount = unpinned;
        setStatus(app, status::clearAllArmSentence(unpinned));
        return;
    }
    disarmClearAll(app);
    if (app.clipboard->ClearUnpinned()) {
        markHistoryChanged(app);
        setStatus(app, status::clearedUnpinned(unpinned, app.text.hasUndo()));
    } else {
        // Refused only when there is nothing unpinned to remove
        // (empty history, or every entry pinned).
        setStatus(app, status::clearUnpinnedFailure());
    }
}

// AA7.7: executeMoreAction closes for-action with suppressStatusClear
// so the action's own setStatus is the single status raise.
void closeMoreMenu(AppState& app, bool notifyFocus = true,
                   bool suppressStatusClear = false) {
    const bool wasOpen = app.moreMenuOpen;
    if (!wasOpen) return;
    // The MENUPOPUPEND source resolves from the live object (client child 2),
    // so raise it while the menu is still exposed, then mutate, render and
    // report the structure change and the focus return to Search
    // (uia-search-menu.md §6).
    notifyMenuClosed(app);
    app.moreMenuOpen = false;
    app.moreMenuHelp = false;
    app.moreCount = 0;
    if (app.popup != nullptr) draw(app); // mutate -> draw -> notify
    notifyStructureChanged(app);
    if (notifyFocus) notifyAccessibleFocus(app);
    // Z8.1: closing the menu ends its context in EVERY path (Esc/Ctrl+K/
    // cap already cleared explicitly): menu-context sentences must not
    // survive the close (executeMoreAction's own actions set theirs
    // after this). clearStatus disarms the clear-all arm as at Esc.
    // AA7.7: the close-for-action path suppresses this clear (and its
    // raise); the executed action raises the final sentence exactly
    // once, or toggleDetails/hide clears it exactly once.
    if (!suppressStatusClear) clearStatus(app);
}

// AL8: the ONE Settings-open path, shared by the tray command and the
// actions menu's Settings entry (counts captured exactly as the tray
// command always did).
void openSettingsWindow(AppState& app) {
    g_settingsOwner = &app;
    settings::Counts counts;
    if (app.appIndex != nullptr) {
        if (const auto snapshot = app.appIndex->Current()) {
            counts.indexedApps = snapshot->apps.size();
        }
    }
    if (app.clipboard != nullptr) {
        counts.clipboardEntries = app.clipboard->Count();
    }
    settings::open(app.popup, app.settings, counts, &onSettingsDone);
}

void executeMoreAction(HWND hwnd, AppState& app, popup::MoreAction action) {
    closeMoreMenu(app, /*notifyFocus=*/true, /*suppressStatusClear=*/true);
    // AB1: Help reopens the menu as the chord-explanation list (safe in
    // demo too — presentation only); a help entry just closes the menu.
    if (action == popup::MoreAction::Help) {
        openMoreMenu(app, /*help=*/true);
        return;
    }
    if (action == popup::MoreAction::HelpText) {
        clearStatus(app);
        onContentChanged(app);
        return;
    }
    if (app.demoMode) {
        clearStatus(app); // menu-context sentences never survive close
        onContentChanged(app);
        return;
    }
    // History/pane actions do not act on the selected row, so they run
    // before the no-selection guard below.
    if (action == popup::MoreAction::ClearAllUnpinned) {
        clearUnpinnedWithSentence(app);
        onContentChanged(app);
        return;
    }
    if (action == popup::MoreAction::ToggleDetails) {
        toggleDetails(app, keyActionTargetIndex(app));
        onContentChanged(app);
        return;
    }
    // AL8: Settings is a context action (like ToggleDetails) — the
    // keyboard-reachable route to the same window the tray command opens.
    // The popup hides first, as every launching action does.
    if (action == popup::MoreAction::Settings) {
        hide(app);
        openSettingsWindow(app);
        return;
    }
    const index::App* selected = app.appsMode ? app::appAtResult(app, app.selected) : nullptr;
    // The menu opens even with no row selected (Ctrl+K in the empty state);
    // invoking an action then says so once here instead of silently doing
    // nothing in whichever branch happens to guard on a null selection.
    const bool noSelection =
        app.appsMode ? selected == nullptr
                     : app.selected >= app.resultCount || app.clipboard == nullptr ||
                           app.clipboard->EntryAt(app.results[app.selected].index) == nullptr;
    if (noSelection) {
        setStatus(app, status::nothingSelected());
        return;
    }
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
        if (selected != nullptr) {
            if (copyToClipboard(hwnd, selected->target)) {
                setStatus(app, status::copiedPath(selected->target));
            } else {
                setStatus(app, status::copyFailure());
            }
        }
        break;
    case popup::MoreAction::Paste:
        activateSelected(app, false, keyActionTargetIndex(app));
        break;
    case popup::MoreAction::CopyOnly:
        activateSelected(app, true, keyActionTargetIndex(app));
        break;
    case popup::MoreAction::TogglePin:
        togglePinSelected(app, keyActionTargetIndex(app));
        break;
    case popup::MoreAction::DeleteItem:
        deleteSelected(app, keyActionTargetIndex(app));
        break;
    case popup::MoreAction::Help:
    case popup::MoreAction::HelpText:
    case popup::MoreAction::Settings:
        break; // handled above (reopen help / close / open settings)
    }
}

// Mode switch shared by Tab and mode-pill clicks: closes the menu, clears
// the status sentence, retains each mode's query text (the outgoing
// mode's is stored, the incoming mode's restored with the caret at the
// end), then flips the mode. No-op when the requested mode is already
// active (active-pill clicks).
void switchMode(AppState& app, bool toApps) {
    if (app.appsMode == toApps) return;
    closeMoreMenu(app, /*notifyFocus=*/false);
    clearStatus(app);
    // AH8: the recall belongs to the mode that was hidden; a mode switch
    // is a new context.
    app.escRecallArmed = false;
    app.escRecallQuery.clear();
    // A pre-capture follow key must not leak across the mode switch.
    app.captureFollowPending = false;
    app.captureFollowKey.clear();
    std::wstring live(app.text.value());
    popup::retainingModeSwitch(app.modeQueries, toApps, live);
    app.appsMode = toApps;
    app.text.assign(live);
}

// AE5: true while an IME composition owns the pending Enter. The
// START/END composition messages maintain the flag; the context probe
// covers compositions that began before tracking (or TSF paths that
// skip the messages): a non-empty composition string means composing.
bool imeIsComposing(HWND hwnd, const AppState& app) noexcept {
    if (app.composing) return true;
    if (hwnd == nullptr) return false;
    HIMC context = ImmGetContext(hwnd);
    if (context == nullptr) return false;
    const LONG length = ImmGetCompositionStringW(context, GCS_COMPSTR,
                                                 nullptr, 0);
    ImmReleaseContext(hwnd, context);
    return length > 0;
}

// AI9: park the IME's composition and candidate windows on the painted
// caret. The composition string itself is drawn inline by the painter
// (WM_IME_SETCONTEXT suppresses the IME's own composition window), so the
// point here is the caret anchor plus the candidate list placement.
void positionImeWindows(AppState& app, HWND hwnd) {
    if (app.gfx == nullptr || !app.gfx->painter.has_value()) return;
    const render::Painter::CaretPointInfo caret = app.gfx->painter->imeCaretPoint();
    if (!caret.valid) return;
    HIMC context = ImmGetContext(hwnd);
    if (context == nullptr) return;
    const float scale = static_cast<float>(app.dpi) / 96.0f;
    const POINT point{static_cast<LONG>(caret.xDip * scale),
                      static_cast<LONG>(caret.topDip * scale)};
    COMPOSITIONFORM composition{};
    composition.dwStyle = CFS_POINT;
    composition.ptCurrentPos = point;
    ImmSetCompositionWindow(context, &composition);
    CANDIDATEFORM candidate{};
    candidate.dwIndex = 0;
    // The SDK's imm.h defines the COMPOSITIONFORM CFS_CANDIDATEPOS name but
    // not its CANDIDATEFORM twin; the documented value is the same 0x0040.
    constexpr DWORD kCfCandidatePos = 0x0040;
    candidate.dwStyle = kCfCandidatePos;
    candidate.ptCurrentPos = POINT{point.x,
                                  static_cast<LONG>(caret.bottomDip * scale)};
    ImmSetCandidateWindow(context, &candidate);
    ImmReleaseContext(hwnd, context);
}

bool handleMoreMenu(HWND hwnd, AppState& app, WPARAM key) {
    if (!app.moreMenuOpen) return false;
    switch (key) {
    // Z8.5: menu arrows clamp at the ends like the result list
    // (app::moveSelection), instead of wrapping around.
    case VK_UP:
        if (app.moreCount > 0) {
            // AG8e: step through the help list skipping group captions.
            const int chosen = popup::menuStepIndex(
                std::span<const popup::MoreItem>(app.moreItems.data(), app.moreCount),
                static_cast<int>(app.moreSelected), -1);
            if (chosen != static_cast<int>(app.moreSelected)) {
                app.moreSelected = static_cast<std::size_t>(chosen);
                notifyMenuItemSelected(app);
            }
        }
        return true;
    case VK_DOWN:
        if (app.moreCount > 0) {
            const int chosen = popup::menuStepIndex(
                std::span<const popup::MoreItem>(app.moreItems.data(), app.moreCount),
                static_cast<int>(app.moreSelected), 1);
            if (chosen != static_cast<int>(app.moreSelected)) {
                app.moreSelected = static_cast<std::size_t>(chosen);
                notifyMenuItemSelected(app);
            }
        }
        return true;
    case VK_PRIOR:
    case VK_NEXT: {
        // Pages by a full window of rows, like the list - not a fixed ±4.
        // AG8e: captions are skipped (menuStepIndex), so a page lands on
        // an explanation row.
        const int visible = static_cast<int>(app::visibleRowCount(app));
        const int delta = key == VK_PRIOR ? -visible : visible;
        const int chosen = popup::menuStepIndex(
            std::span<const popup::MoreItem>(app.moreItems.data(), app.moreCount),
            static_cast<int>(app.moreSelected), delta);
        if (chosen != static_cast<int>(app.moreSelected)) {
            app.moreSelected = static_cast<std::size_t>(chosen);
            notifyMenuItemSelected(app);
        }
        return true;
    }
    case VK_BACK:
        app.moreFilter.backspace();
        return true;
    case VK_RETURN:
        // AE5: Enter confirms an IME composition first; it must never
        // execute the highlighted action mid-composition.
        if (imeIsComposing(hwnd, app)) return true;
        if (app.moreCount > 0) {
            // AE10 scroll-first (the list's AA4 funnel, mirrored): a
            // wheel-stranded offscreen highlight scrolls into view on
            // the first Enter instead of executing undrawn; the second
            // Enter executes. Clicks are slice-bounded by the hit-test.
            const std::size_t visible = menuVisibleCountFor(app, app.moreCount);
            if (!popup::menuSelectionInViewport(app.moreSelected,
                                                app.moreScrollOffset, visible)) {
                app.moreScrollOffset = popup::ensureSelectionVisible(
                    app.moreSelected, app.moreScrollOffset, visible,
                    app.moreCount);
                // AM14: confirm like the list path (AB5) - the first
                // Enter only scrolled; naming the item + the next press.
                if (app.moreSelected < app.moreCount) {
                    setStatus(app, status::scrolledToMenuItem(
                                       app.moreItems[app.moreSelected].label));
                }
                return true;
            }
            executeMoreAction(hwnd, app, app.moreItems[app.moreSelected].action);
        } else if (app.moreFilter.value().empty()) {
            // Z8.7: no filter was typed — there are simply no actions
            // here (e.g. Apps empty state), so do not blame a filter.
            setStatus(app, status::noActionsAvailable());
        } else {
            setStatus(app, status::noActionMatchesFilter());
        }
        return true;
    // Editing keys act on the filter text through the same TextBuffer ops
    // as the main query (dispatchEditing refreshes/notifies afterwards).
    case VK_DELETE:
        // AD2: same explanation in the menu filter at its caret end.
        if (popup::deleteForwardWouldNoOp(app.moreFilter.value(),
                                          app.moreFilter.caret(),
                                          app.moreFilter.hasSelection())) {
            setStatus(app, status::nothingAfterCursor());
        } else {
            app.moreFilter.deleteForward();
        }
        return true;
    case VK_LEFT:
        if (GetKeyState(VK_CONTROL) & 0x8000) {
            app.moreFilter.moveWordLeft(GetKeyState(VK_SHIFT) & 0x8000);
        } else {
            app.moreFilter.moveLeft(GetKeyState(VK_SHIFT) & 0x8000);
        }
        return true;
    case VK_RIGHT:
        if (GetKeyState(VK_CONTROL) & 0x8000) {
            app.moreFilter.moveWordRight(GetKeyState(VK_SHIFT) & 0x8000);
        } else {
            app.moreFilter.moveRight(GetKeyState(VK_SHIFT) & 0x8000);
        }
        return true;
    case VK_HOME:
        app.moreFilter.moveHome(GetKeyState(VK_SHIFT) & 0x8000);
        return true;
    case VK_END:
        app.moreFilter.moveEnd(GetKeyState(VK_SHIFT) & 0x8000);
        return true;
    case 'A':
        if (GetKeyState(VK_CONTROL) & 0x8000) app.moreFilter.selectAll();
        return true;
    case 'C':
        if (GetKeyState(VK_CONTROL) & 0x8000) {
            const std::wstring text = app.moreFilter.selectedText();
            if (copyToClipboard(hwnd, text)) {
                if (!text.empty()) {
                    setStatus(app, status::copiedText(text));
                } else {
                    setStatus(app, status::nothingToCopy());
                }
            } else {
                setStatus(app, status::copyFailure());
            }
        }
        return true;
    case 'X':
        if (GetKeyState(VK_CONTROL) & 0x8000) {
            const std::wstring text = app.moreFilter.selectedText();
            if (copyToClipboard(hwnd, text)) {
                app.moreFilter.replace(L"");
                if (!text.empty()) {
                    setStatus(app, status::cutText(text));
                } else {
                    setStatus(app, status::nothingToCut());
                }
            } else {
                setStatus(app, status::copyFailure());
            }
        }
        return true;
    case 'V':
        if (GetKeyState(VK_CONTROL) & 0x8000) {
            if (const std::optional<std::wstring> pasted =
                    pasteFromClipboard(hwnd)) {
                // AF11(iii): engaged-empty must not delete the filter
                // selection — no-op + plain notice instead.
                if (pasted->empty() &&
                    popup::emptyPasteWouldDestroySelection(
                        app.moreFilter.hasSelection())) {
                    setStatus(app, status::clipboardEmpty());
                } else {
                    app.moreFilter.replace(*pasted);
                }
            } else {
                setStatus(app, status::pasteUnavailable());
            }
        }
        return true;
    case 'P':
        // Ctrl+P is dead in the menu (say so); plain P is filter text and
        // falls through to the WM_CHAR insertion like every other letter.
        if (GetKeyState(VK_CONTROL) & 0x8000) {
            setStatus(app, status::pinUnavailableInMenu());
            return true;
        }
        return false;
    default:
        return false;
    }
}

bool handleEditingRaw(HWND hwnd, AppState& app, UINT message, WPARAM wParam);

std::wstring queryValue(const AppState& app) {
    if (app.moreMenuOpen) return std::wstring(app.moreFilter.value());
    return std::wstring(app.text.value());
}

// Runs one editing message, then draws, then notifies any committed query
// change on the Search node (uia-search-menu.md §6: mutate -> draw -> notify).
bool dispatchEditing(HWND hwnd, AppState& app, UINT message, WPARAM wParam) {
    const std::wstring before = queryValue(app);
    const std::uint64_t statusRevisionBefore = app.statusRevision;
    const bool appsModeBefore = app.appsMode;
    if (!handleEditingRaw(hwnd, app, message, wParam)) return false;
    // Any edit that changes the query text — typing (already cleared in
    // the WM_CHAR branch), Backspace/Delete repairs, ghost accept — ends
    // the previous sentence's context. Navigation keys that leave the
    // text alone keep it. A sentence the handler itself just set (Ctrl+X
    // cut confirmation, AD3's rebuilt delete sentence) survives its own
    // edit: AD3 tells them apart by statusRevision, which setStatus/
    // clearStatus bump even when the rebuilt text equals the old one.
    // AF4: persistent-class sentences (✕ failures, undo promises,
    // pending-on-show notices) survive the edit that would have
    // cleared them; they re-announce once below (single Z1 raise,
    // after the draw). AD3's restored sentence bumps the revision,
    // so it is never cleared here either way.
    bool persistedStatus = false;
    if (popup::queryChangedByEdit(before, queryValue(app)) &&
        app.statusRevision == statusRevisionBefore) {
        if (statusClearsOnEdit(app)) {
            clearStatus(app);
        } else {
            persistedStatus = true;
        }
    }
    onContentChanged(app);
    if (queryValue(app) != before) {
        notifyAccessibleEvent(app, EVENT_OBJECT_VALUECHANGE, kRootChildSearch);
    }
    if (persistedStatus) notifyStatusChanged(app);
    if (app.appsMode != appsModeBefore) {
        notifyAccessibleEvent(app, EVENT_OBJECT_NAMECHANGE, kRootChildSearch);
        notifyAccessibleFocus(app);
    }
    return true;
}

bool handleEditingRaw(HWND hwnd, AppState& app, UINT message, WPARAM wParam) {
    if (message == WM_CHAR) {
        const wchar_t ch = static_cast<wchar_t>(wParam);
        if (ch >= 0x20 && ch != 0x7F) {
            // Typing is a new attempt: the previous failure sentence stops being
            // true. Enter and Tab are handled below this branch, so the keystroke
            // that *causes* a failure never clears the message it produces.
            // AD11: typing also disarms a live clear-all arm — say so
            // once instead of dropping the arm silently. The cancelled
            // sentence replaces the clear (setStatus disarms itself), so
            // this keypress raises the status exactly once (Z1).
            const bool wasArmed = app.clearAllArmed;
            // AF4: typing clears plain sentences; a persistent-class
            // sentence stays (dispatchEditing re-announces it once).
            if (!wasArmed && statusClearsOnEdit(app)) clearStatus(app);
            if (app.moreMenuOpen) app.moreFilter.insert(std::wstring_view(&ch, 1));
            else app.text.insert(std::wstring_view(&ch, 1));
            if (wasArmed) setStatus(app, status::clearAllCancelled());
            // dispatchEditing emits EVENT_OBJECT_VALUECHANGE after draw.
        }
        return true;
    }
    if (message != WM_KEYDOWN) return false;

    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    // AF11(i): during IME composition the IME owns its chords — gate
    // Ctrl+P/D/Z and Delete routing here (same probe as Enter's gate;
    // mouse paths unchanged). Plain typing/caret keys still flow to
    // the composition. The chord test runs first so the IMM probe
    // only fires for gated chords.
    {
        const bool gatedChord =
            wParam == VK_DELETE ||
            (ctrl && (wParam == 'P' || wParam == 'D' || wParam == 'Z'));
        if (gatedChord && imeIsComposing(hwnd, app)) return true;
    }
    if (handleMoreMenu(hwnd, app, wParam)) return true;
    switch (wParam) {
    case VK_BACK:
        app.text.backspace();
        break;
    case VK_DELETE: {
        // AA2: plain Delete forward-edits text whenever the field has
        // text context (non-empty query or a selection); the entry is
        // deleted only from an empty field with a collapsed caret.
        const bool textContext = popup::fieldHasDeleteTextContext(
            app.text.value(), app.text.hasSelection());
        switch (popup::deleteKeyAction(app.appsMode, /*menuOpen=*/false,
                                       ctrl && shift, textContext)) {
        case popup::DeleteKeyAction::ClearAllUnpinned:
            clearUnpinnedWithSentence(app);
            break;
        case popup::DeleteKeyAction::TextForwardDelete:
            // AD2: explain a forward-delete that would change nothing
            // (caret end, collapsed selection) instead of silently
            // no-oping — in Apps mode too, for consistency.
            if (popup::deleteForwardWouldNoOp(app.text.value(),
                                              app.text.caret(),
                                              app.text.hasSelection())) {
                setStatus(app, status::nothingAfterCursor());
            } else {
                app.text.deleteForward();
            }
            break;
        case popup::DeleteKeyAction::DeleteEntry:
            deleteSelected(app, keyActionTargetIndex(app));
            break;
        }
        break;
    }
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
            // Y7.2: closing the menu ends its context (see Esc above).
            clearStatus(app);
        } else {
            openMoreMenu(app);
        }
        break;
    case VK_F1:
        // AI4: the Help cap names a real key now - F1 opens the same
        // help list as the cap (and as Ctrl+K > Help). While the menu is
        // open it is already the help surface's owner, so F1 is inert.
        if (!app.moreMenuOpen) openMoreMenu(app, /*help=*/true);
        break;
    case 'P':
        if (!ctrl) return false;
        if (app.appsMode) {
            setStatus(app, status::pinUnavailableOnApps());
            break;
        }
        togglePinSelected(app, keyActionTargetIndex(app));
        break;
    case 'Z': {
        if (!ctrl) return false;
        // Z4: text undo in the active edit buffer wins everywhere (the
        // menu filter while the menu is open, else the query); only with
        // no text step does Ctrl+Z mean restore-delete (Clipboard) or
        // report unavailable (Apps/menu, wording says text undo here).
        const bool hasTextUndo = app.moreMenuOpen ? app.moreFilter.hasUndo()
                                                  : app.text.hasUndo();
        switch (popup::ctrlZAction(app.moreMenuOpen, app.appsMode, hasTextUndo)) {
        case popup::CtrlZAction::TextUndo: {
            // AD3: remember a live delete sentence across the text step
            // and re-set it (tail rebuilt) below, so the second Ctrl+Z
            // visibly reaches the restore instead of a cleared bar.
            const std::wstring statusBefore = app.statusText;
            if (app.moreMenuOpen) {
                app.moreFilter.undo();
            } else {
                app.text.undo();
            }
            restoreDeleteSentenceAfterTextUndo(app, statusBefore);
            break;
        }
        case popup::CtrlZAction::UnavailableMenu:
            setStatus(app, status::ctrlZUnavailableInMenu());
            break;
        case popup::CtrlZAction::UnavailableApps:
            setStatus(app, status::ctrlZUnavailableOnApps());
            break;
        case popup::CtrlZAction::UndoDelete:
            // AF4: do not return false here — undoLastDelete sets its
            // sentence (failure or restored) and dispatchEditing's
            // reposition must run so the status line is not clipped
            // at the old window height (the false return skipped it).
            undoLastDelete(app);
            break;
        }
        break;
    }
    case 'D':
        // Z7/AD6: Ctrl+D toggles the details pane (same handler as the
        // Details cap and the menu item) — Clipboard mode, menu closed.
        // Never silently dead: Apps and the open menu explain.
        if (!ctrl) return false;
        if (app.moreMenuOpen) {
            setStatus(app, status::detailsUnavailableInMenu());
        } else if (app.appsMode) {
            setStatus(app, status::detailsClipboardOnly());
        } else {
            toggleDetails(app, keyActionTargetIndex(app));
        }
        break;
    case 'C':
        if (ctrl) {
            const std::wstring text = app.text.selectedText();
            if (copyToClipboard(hwnd, text)) {
                if (!text.empty()) setStatus(app, status::copiedText(text));
                else setStatus(app, status::nothingToCopy());
            } else {
                setStatus(app, status::copyFailure());
            }
        } else return false;
        break;
    case 'X':
        if (ctrl) {
            const std::wstring text = app.text.selectedText();
            if (copyToClipboard(hwnd, text)) {
                // A cut removes search-field text only: it never enters the
                // clipboard-history undo snapshot, so no Ctrl+Z hint is owed.
                app.text.replace(L"");
                if (!text.empty()) setStatus(app, status::cutText(text));
                else setStatus(app, status::nothingToCut());
            } else {
                setStatus(app, status::copyFailure());
            }
        } else return false;
        break;
    case 'V':
        if (ctrl) {
            if (const std::optional<std::wstring> pasted =
                    pasteFromClipboard(hwnd)) {
                // AF11(iii): engaged-empty must not delete the query
                // selection — no-op + plain notice instead.
                if (pasted->empty() &&
                    popup::emptyPasteWouldDestroySelection(
                        app.text.hasSelection())) {
                    setStatus(app, status::clipboardEmpty());
                } else {
                    app.text.replace(*pasted);
                }
            } else {
                // AE12: unavailable is a no-op + sentence, never a
                // silent deletion of the current selection.
                setStatus(app, status::pasteUnavailable());
            }
        } else return false;
        break;
    case VK_TAB:
        switchMode(app, !app.appsMode);
        // dispatchEditing emits NAMECHANGE + FOCUS after draw.
        break;
    case VK_RETURN: {
        // AE5: while an IME composition is in flight, Enter confirms
        // the composition (the IME/WM_CHAR flow owns the key) — never
        // launch/paste/copy pre-commit.
        if (imeIsComposing(hwnd, app)) break;
        const popup::EnterAction action = popup::enterAction(app.appsMode, shift);
        // AA4/AH2: keys target the keyboard selection; the first Enter on
        // an offscreen selection only scrolls it into view
        // (dispatchEditing redraws); the second activates.
        const int target = keyActionTargetIndex(app);
        if (action != popup::EnterAction::None &&
            scrollSelectionIntoViewIfOffscreen(app, action == popup::EnterAction::CopyOnly,
                                               target)) {
            break;
        }
        switch (action) {
        case popup::EnterAction::None:
            // Apps + Shift+Enter: `enterAction` yields None (no elevated
            // launch binding), but the keypress must not look inert.
            setStatus(app, status::shiftEnterUnavailableOnApps());
            break;
        case popup::EnterAction::Launch:
        case popup::EnterAction::Paste:
            activateSelected(app, false, target);
            break;
        case popup::EnterAction::CopyOnly:
            activateSelected(app, true, target);
            break;
        }
        break;
    }
    case VK_UP:
        moveSelectionWithSlide(app, -1);
        break;
    case VK_DOWN:
        moveSelectionWithSlide(app, 1);
        break;
    case VK_PRIOR:
        // AB7: Ctrl+PageUp/PageDown scrolls the details pane while it is
        // open (plain Page keys still page the list; the clamped Y5 bound).
        if (ctrl && detailsShown(app)) {
            app.detailsScrollDip = popup::detailsKeyboardScrollDip(
                app.detailsScrollDip, app.detailsMaxScrollDip, -1);
            break;
        }
        moveSelectionWithSlide(app, -static_cast<int>(app::visibleRowCount(app)));
        break;
    case VK_NEXT:
        if (ctrl && detailsShown(app)) {
            app.detailsScrollDip = popup::detailsKeyboardScrollDip(
                app.detailsScrollDip, app.detailsMaxScrollDip, 1);
            break;
        }
        moveSelectionWithSlide(app, static_cast<int>(app::visibleRowCount(app)));
        break;
    default:
        return false;
    }
    return true;
}

// Queues shell extraction for the first screenful of ranked result icons
// (visible rows only, never the whole index). The worker runs off the UI
// thread; keys already queued/cached are skipped by the loader, so callers
// may invoke this at show time and again when the index lands while hidden
// — the second call is what removes cold-open letter tiles on first show.
void primeVisibleRowIcons(AppState& app) {
    if (!app.appsMode || app.gfx == nullptr || !app.gfx->iconLoader ||
        app.snapshot == nullptr) {
        return;
    }
    const std::size_t k = app::visibleRowCount(app);
    std::vector<std::wstring> keys;
    keys.reserve(k);
    for (std::size_t i = 0; i < k; ++i) {
        const index::App* found = app::appAtResult(app, i);
        if (found == nullptr || found->iconKey.empty()) continue;
        keys.push_back(found->iconKey);
    }
    app.gfx->iconLoader->PrimeKeys(
        std::move(keys), popup::iconPixelSize(render::textScaleFactor(), app.dpi));
}

// Command-bar cap clicks route through the same handlers the keys call:
// 1 primary (Enter/Esc slot), 2 Actions/Esc slot, 3 Del, 4 Pin, 5 Undo,
// 6 Shift+Enter (copy only), 7 ghost Complete, 8 clear-all Confirm,
// 9 Details (Ctrl+D), 10 Help (F1 cap, AF8).
// Mouse-only paths refresh explicitly (the keyboard paths rely on
// dispatchEditing's after-refresh).
void handleEscape(AppState& app); // AH8/AH13 ladder, defined below

void activateCap(HWND hwnd, AppState& app, int cap) {
    switch (cap) {
    case 1:
        if (app.moreMenuOpen) {
            if (app.moreCount > 0 && app.moreSelected < app.moreCount) {
                // AM14: mirror the keyboard menu Enter (AE10): an
                // offscreen highlight scrolls into view first (with the
                // confirmation sentence), the second press executes.
                const std::size_t visible =
                    menuVisibleCountFor(app, app.moreCount);
                if (!popup::menuSelectionInViewport(app.moreSelected,
                                                     app.moreScrollOffset, visible)) {
                    app.moreScrollOffset = popup::ensureSelectionVisible(
                        app.moreSelected, app.moreScrollOffset, visible,
                        app.moreCount);
                    setStatus(app, status::scrolledToMenuItem(
                                       app.moreItems[app.moreSelected].label));
                    onContentChanged(app);
                } else {
                    executeMoreAction(hwnd, app, app.moreItems[app.moreSelected].action);
                }
            }
        } else if (popup::escRecallActive(app.escRecallArmed, app.text.value(),
                                          app.escRecallQuery)) {
            // AM12: the Esc primary cap (recalled-query state) runs the
            // same ladder as the Esc key, exactly as its label says.
            handleEscape(app);
        } else if (popup::needsEmptyState(
                       popup::listVisible(app.settings.window.compact, app.appsMode,
                                          app.text.value()),
                       app.resultCount)) {
            // Empty-state primary slot is Esc: same ladder as the key
            // (AH8: dismiss a sentence, clear a recalled query, else hide;
            // the query is retained, never destroyed by the first press).
            handleEscape(app);
        } else if (scrollSelectionIntoViewIfOffscreen(app, false,
                                                      capActionTargetIndex(app))) {
            // AA4/AD4: the primary cap runs Enter's handler, so an
            // offscreen cap target scrolls into view first (its label
            // says `Scroll to entry` while offscreen).
            onContentChanged(app);
        } else {
            // AH2: cap click activates the CAP target (hovered row).
            activateSelected(app, false, capActionTargetIndex(app));
        }
        break;
    case 2:
        if (app.moreMenuOpen) {
            closeMoreMenu(app);
            // Y7.2: same menu-close sentence clearing as Esc/Ctrl+K.
            clearStatus(app);
            onContentChanged(app);
        } else {
            // AU1: openMoreMenu syncs the menu height itself now.
            openMoreMenu(app);
        }
        break;
    case 3: {
        // AA2/AC1/AF2: branch on the builder's label/state for exact
        // click parity — "Delete text" forward-deletes, "Delete"
        // deletes the entry, and the dimmed cap (caret end, collapsed)
        // runs the same Nothing-after-cursor explanation as the Del
        // key instead of deleting an entry the key would not touch.
        // AD11: recompute the real empty state for exact parity with
        // the builder instead of hardcoding false.
        const bool emptyState = popup::needsEmptyState(
            popup::listVisible(app.settings.window.compact, app.appsMode,
                               app.text.value()),
            app.resultCount);
        const std::wstring_view label = popup::deleteCapLabel(
            app.appsMode, app.moreMenuOpen, emptyState, app.text.value(),
            app.text.caret(), app.text.hasSelection());
        if (popup::deleteCapDimmed(app.appsMode, app.moreMenuOpen, emptyState,
                                   app.text.value(), app.text.caret(),
                                   app.text.hasSelection())) {
            setStatus(app, status::nothingAfterCursor());
            // Blocker 1 (oracle): grow for the status line — a bare
            // setStatus draw clips it at the stale height (window
            // stuck 218 vs needed 258). Same sync as the AF6 hint;
            // keyboard Del reaches it via dispatchEditing (parity).
            onContentChanged(app);
        } else if (label == L" Delete text") {
            // AF4(c): same persistence gate as every other edit site —
            // plain confirmations clear on this query change, a
            // persisted-class sentence survives (re-announced once,
            // deduped by the Z1 funnel).
            const std::wstring before(app.text.value());
            const std::uint64_t revisionBefore = app.statusRevision;
            app.text.deleteForward();
            bool persistedStatus = false;
            if (popup::queryChangedByEdit(before, app.text.value()) &&
                app.statusRevision == revisionBefore) {
                if (statusClearsOnEdit(app)) {
                    clearStatus(app);
                } else {
                    persistedStatus = true;
                }
            }
            onContentChanged(app);
            if (persistedStatus) notifyStatusChanged(app);
        } else if (!label.empty()) {
            deleteSelected(app, capActionTargetIndex(app));
            onContentChanged(app);
        }
        break;
    }
    case 4:
        togglePinSelected(app, capActionTargetIndex(app));
        onContentChanged(app);
        break;
    case 5: {
        // AA3 repair: the click runs what the label promises, with the
        // same predicate source as the builder label
        // (app.text.hasUndo()). Text step pending -> text undo with
        // exactly the keyboard Ctrl+Z branch's side-effects
        // (handleEditingRaw TextUndo + dispatchEditing's status clear
        // on query change + VALUECHANGE notify); else restore-delete.
        if (app.text.hasUndo()) {
            const std::wstring before(app.text.value());
            const std::wstring beforeStatus = app.statusText;
            const std::uint64_t revisionBefore = app.statusRevision;
            app.text.undo();
            // AD3: a live delete sentence is re-set with its rebuilt
            // tail (not erased); any other sentence clears on the
            // query change exactly like the keyboard path.
            restoreDeleteSentenceAfterTextUndo(app, beforeStatus);
            // AF4: same persistence classification as dispatchEditing.
            bool persistedStatus = false;
            if (popup::queryChangedByEdit(before, app.text.value()) &&
                app.statusRevision == revisionBefore) {
                if (statusClearsOnEdit(app)) {
                    clearStatus(app);
                } else {
                    persistedStatus = true;
                }
            }
            onContentChanged(app);
            if (popup::queryChangedByEdit(before, app.text.value())) {
                notifyAccessibleEvent(app, EVENT_OBJECT_VALUECHANGE, kRootChildSearch);
            }
            if (persistedStatus) notifyStatusChanged(app);
        } else {
            // AF4: failure sentences from undoLastDelete reposition
            // too (same clipped-status fix as the keyboard path).
            undoLastDelete(app);
            onContentChanged(app);
        }
        break;
    }
    case 6:
        if (scrollSelectionIntoViewIfOffscreen(app, /*copyOnly=*/true,
                                               capActionTargetIndex(app))) {
            onContentChanged(app);
        } else {
            activateSelected(app, true, capActionTargetIndex(app));
        }
        break;
    case 7:
        if (popup::tryAcceptGhost(app.text, app::ghostTitle(app))) {
            // Accepting the ghost changes the query text: like every other
            // query-changing edit (dispatchEditing), the previous status
            // sentence and any clear-all arm end here (W8). The keyboard
            // Right path reaches this via dispatchEditing's clear; the cap
            // click bypasses it, so clear explicitly — AF4: a
            // persistent-class sentence survives ghost completion too
            // (keyboard Right reaches the same rule via dispatchEditing).
            const bool persistedStatus = !statusClearsOnEdit(app);
            if (!persistedStatus) clearStatus(app);
            onContentChanged(app);
            notifyAccessibleEvent(app, EVENT_OBJECT_VALUECHANGE, kRootChildSearch);
            if (persistedStatus) notifyStatusChanged(app);
        }
        break;
    case 8:
        // Confirm cap (W3): runs the shared clear-all handler; while armed
        // at the unchanged count it executes, exactly like the second
        // Ctrl+Shift+Delete press.
        clearUnpinnedWithSentence(app);
        onContentChanged(app);
        break;
    case 9:
        // Details cap (Z7): same toggle as Ctrl+D and the menu item.
        toggleDetails(app, capActionTargetIndex(app));
        onContentChanged(app);
        break;
    case 10:
        // AF8: "?" Help cap opens the help list directly (one level,
        // instead of Ctrl+K then Help last). Hidden while the menu is
        // open, so a stale rect there is a no-op.
        // AU1: openMoreMenu syncs the help card height itself now.
        if (!app.moreMenuOpen) {
            openMoreMenu(app, /*help=*/true);
        }
        break;
    default:
        break;
    }
}

// AH8/AH13: the one Esc ladder shared by the key and the empty-state cap.
// The first press never destroys the query: it closes the menu, dismisses a
// live sentence, or hides (query retained per mode). A recalled query
// (re-shown selected after an Esc hide) is cleared by the next Esc - the
// explicit second intent - and only a further Esc hides.
// AH8/AJ11: the explicit clear step shared by the Esc ladder's second
// intent - never hides the popup. The query has no clear button (owner
// decision); the More menu filter's clear button is a separate path.
void clearQuery(AppState& app) {
    app.text.clear();
    app.escRecallArmed = false;
    app.escRecallQuery.clear();
    clearStatus(app);
    onContentChanged(app);
    notifyAccessibleEvent(app, EVENT_OBJECT_VALUECHANGE, kRootChildSearch);
}

void handleEscape(AppState& app) {
    const bool recalled = popup::escRecallActive(
        app.escRecallArmed, app.text.value(), app.escRecallQuery);
    switch (popup::escAction(app.moreMenuOpen, !app.statusText.empty(), recalled)) {
    case popup::EscAction::CloseMenu: {
        const std::wstring before = queryValue(app);
        closeMoreMenu(app);
        // Y7.2: menu-context sentences (unavailable-in-menu,
        // filter/copy confirmations) do not survive menu close.
        clearStatus(app);
        onContentChanged(app);
        if (queryValue(app) != before) {
            notifyAccessibleEvent(app, EVENT_OBJECT_VALUECHANGE, kRootChildSearch);
        }
        break;
    }
    case popup::EscAction::DismissStatus:
        // AH13: Esc is the dismiss affordance for a stubborn sentence.
        clearStatus(app);
        onContentChanged(app);
        break;
    case popup::EscAction::ClearRecalledQuery:
        clearQuery(app);
        break;
    case popup::EscAction::Hide:
        hide(app);
        // hide() cleared the recall; re-arm it for the retained query so the
        // next Esc is the explicit second intent (the text re-shows selected).
        app.escRecallQuery = app.text.value();
        app.escRecallArmed = !app.escRecallQuery.empty();
        break;
    }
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
        // The popup has no child HWNDs. Expose its custom-drawn tree as an
        // MSAA client object; UIA bridges MSAA into its own tree and reaches
        // IAccessibleEx through IServiceProvider::QueryService. UI Automation
        // probes UiaRootObjectId (-25, "OBJID_APPOBJECTS" in the issue's
        // terms); answer it with a raw element provider, NOT LresultFromObject.
        if (app != nullptr) {
            if (static_cast<LONG>(lParam) == OBJID_CLIENT) {
                return accessibilityObject(*app, wParam);
            }
            if (static_cast<LONG>(lParam) == UiaRootObjectId) {
                return accessibilityRawObject(*app, hwnd, wParam, lParam);
            }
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
        if (app) resetCaretBlink(*app); // AU9: input restarts the blink lit
        // The status sentence clears on the next typed character (the
        // WM_CHAR insertion branch in handleEditingRaw), on a mode switch,
        // when Esc dismisses it (below), or on hide -- not on
        // navigation/editing keydowns.
        if (wParam == VK_ESCAPE) {
            if (app) handleEscape(*app);
            return 0;
        }
        // AH8: any other key is a first intent - it drops the Esc recall so
        // a later Esc hides instead of clearing the retained query.
        if (app) app->escRecallArmed = false;
        if (app && dispatchEditing(hwnd, *app, message, wParam)) return 0;
        break;
    case WM_CHAR:
        if (app) snapActive(*app);
        if (app) resetCaretBlink(*app); // AU9: typing keeps the caret lit
        // AH8: printable typing is a first intent. Control characters
        // (the WM_CHAR TranslateMessage synthesizes for keys like Esc)
        // are not text and must not drop the recall.
        if (app && wParam >= 32 && wParam != 127) app->escRecallArmed = false;
        if (app && dispatchEditing(hwnd, *app, message, wParam)) {
            return 0;
        }
        break;
    case WM_IME_SETCONTEXT:
        // AI9: the painter draws the composition inline (underlined) in
        // the search field, so suppress the IME's own composition window;
        // the candidate window stays and is positioned at the caret.
        lParam &= ~ISC_SHOWUICOMPOSITIONWINDOW;
        return DefWindowProcW(hwnd, message, wParam, lParam);
    case WM_IME_STARTCOMPOSITION:
        // AE5: track the composition (see imeIsComposing).
        if (app) {
            app->composing = true;
            app->imeComposition.clear();
            app->imeCompositionCaret = 0;
            resetCaretBlink(*app); // AU9: composition keeps the caret lit
            positionImeWindows(*app, hwnd);
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);
    case WM_IME_COMPOSITION:
        // AI9: read the composition string and caret, redraw it inline,
        // then let DefWindowProc deliver the committed result as WM_CHAR.
        if (app) {
            HIMC context = ImmGetContext(hwnd);
            if (context != nullptr) {
                if ((lParam & GCS_COMPSTR) != 0) {
                    const LONG bytes = ImmGetCompositionStringW(
                        context, GCS_COMPSTR, nullptr, 0);
                    if (bytes > 0) {
                        app->imeComposition.resize(
                            static_cast<std::size_t>(bytes) / sizeof(wchar_t));
                        ImmGetCompositionStringW(context, GCS_COMPSTR,
                                                 app->imeComposition.data(), bytes);
                    } else {
                        app->imeComposition.clear();
                    }
                    const LONG caret = ImmGetCompositionStringW(
                        context, GCS_CURSORPOS, nullptr, 0);
                    app->imeCompositionCaret =
                        caret > 0 ? static_cast<std::size_t>(caret) : 0;
                }
                if ((lParam & GCS_RESULTSTR) != 0) {
                    // The committed text arrives through WM_CHAR
                    // (DefWindowProc); only the inline display is done.
                    app->imeComposition.clear();
                    app->imeCompositionCaret = 0;
                }
                ImmReleaseContext(hwnd, context);
            }
            draw(*app);
            positionImeWindows(*app, hwnd);
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);
    case WM_IME_ENDCOMPOSITION:
        if (app) {
            app->composing = false;
            app->imeComposition.clear();
            app->imeCompositionCaret = 0;
            draw(*app);
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);
    case WM_SETCURSOR: {
        if (app && app->popup == reinterpret_cast<HWND>(wParam)) {
            POINT pt{};
            GetCursorPos(&pt);
            ScreenToClient(hwnd, &pt);
            const float scale = static_cast<float>(app->dpi) / 96.0f;
            const float xDip = static_cast<float>(pt.x) / scale;
            const float yDip = static_cast<float>(pt.y) / scale;
            bool hand = false;
            if (app->gfx != nullptr && app->gfx->painter) {
                // AU12: the menu filter's clear button is a real click target.
                hand = app->gfx->painter->filterClearButtonAt(xDip, yDip);
                if (!hand && !app->moreMenuOpen) {
                    // AG8d + AI11: BOTH pills are switch affordances while the
                    // query does not own focus; the active one is a plain no-op
                    // (no hand) when the query already has it.
                    const int pillMode = app->gfx->painter->modePillAt(xDip, yDip);
                    hand = pillMode >= 0 &&
                           ((pillMode == 0) != app->appsMode || GetFocus() != hwnd);
                }
            }
            if (!hand && app->gfx != nullptr && app->gfx->painter) {
                hand = app->gfx->painter->capAt(xDip, yDip) >= 0;
            }
            if (!hand && app->moreMenuOpen) {
                const int menuRow = menuRowAtPoint(*app, xDip, yDip);
                // AG8e: a group caption is not clickable, so no hand.
                hand = menuRow >= 0 && menuRow < static_cast<int>(app->moreCount) &&
                       popup::menuRowSelectable(app->moreItems[static_cast<std::size_t>(menuRow)]);
            }
            if (!hand) {
                hand = rowAtPoint(*app, pt.x, pt.y) >= 0;
            }
            SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(hand ? IDC_HAND : IDC_ARROW)));
            return TRUE;
        }
        break;
    }
    case WM_MOUSEMOVE: {
        if (app) {
            const float scale = static_cast<float>(app->dpi) / 96.0f;
            const float xDip = static_cast<float>(GET_X_LPARAM(lParam)) / scale;
            const float yDip = static_cast<float>(GET_Y_LPARAM(lParam)) / scale;
            // AR4/AR8: carry the pointer for the painter's hover cues and
            // repaint only when the hovered target set changes. Entering
            // from outside also arms leave tracking: caps/pills/thumbs have
            // no row-hover branch below to do it for them.
            const PointerHoverKey before =
                pointerHoverAt(*app, app->pointerXDip, app->pointerYDip);
            const PointerHoverKey after = pointerHoverAt(*app, xDip, yDip);
            const bool entering = app->pointerXDip < 0.0f;
            app->pointerXDip = xDip;
            app->pointerYDip = yDip;
            if (entering) {
                TRACKMOUSEEVENT track{};
                track.cbSize = sizeof(track);
                track.dwFlags = TME_LEAVE;
                track.hwndTrack = hwnd;
                TrackMouseEvent(&track);
            }
            if (!(before == after)) draw(*app);
        }
        if (app && app->scrollDragActive) {
            // AH15: dragging the thumb maps its top back to a scroll offset.
            const float scale = static_cast<float>(app->dpi) / 96.0f;
            const float yDip = static_cast<float>(GET_Y_LPARAM(lParam)) / scale;
            const std::size_t next = popup::scrollOffsetForThumbLinear(
                app->scrollDragTotalRows, app->scrollDragVisibleRows,
                app->scrollDragStartThumbTopDip + (yDip - app->scrollDragStartYDip),
                app->scrollDragRowsPerDip, app->scrollDragRowBias);
            if (next != app->scrollOffset) {
                app->scrollOffset = next;
                notifyStructureChanged(*app);
                onContentChanged(*app);
            }
            return 0;
        }
        if (app && app->detailsScrollDragActive) {
            // AJ9: map the dragged thumb top back to a clamped scroll offset.
            const float scale = static_cast<float>(app->dpi) / 96.0f;
            const float yDip = static_cast<float>(GET_Y_LPARAM(lParam)) / scale;
            const float next = popup::detailsScrollForThumbTop(
                app->detailsScrollDragStartThumbTopDip +
                    (yDip - app->detailsScrollDragStartYDip),
                app->detailsScrollDragTrackHeightDip,
                app->detailsScrollDragThumbHeightDip,
                app->detailsScrollDragMaxScrollDip);
            const float clamped =
                popup::clampedDetailsScrollDip(next, app->detailsScrollDragMaxScrollDip);
            if (clamped != app->detailsScrollDip) {
                app->detailsScrollDip = clamped;
                onContentChanged(*app);
            }
            return 0;
        }
        if (app && app->moreMenuOpen) {
            const float scale = static_cast<float>(app->dpi) / 96.0f;
            const float xDip = static_cast<float>(GET_X_LPARAM(lParam)) / scale;
            const float yDip = static_cast<float>(GET_Y_LPARAM(lParam)) / scale;
            const int item = menuRowAtPoint(*app, xDip, yDip);
            if (item >= 0 && static_cast<std::size_t>(item) != app->moreSelected &&
                static_cast<std::size_t>(item) < app->moreCount &&
                // AG8e: captions never take the highlight.
                popup::menuRowSelectable(app->moreItems[static_cast<std::size_t>(item)])) {
                app->moreSelected = static_cast<std::size_t>(item);
                draw(*app);
                notifyMenuItemSelected(*app);
            }
            return 0;
        }
        if (app) {
            const int row = rowAtPoint(*app, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            // AC8/AD1: hover moves the highlight/fill and the
            // details-pane preview, NEVER the selection — but since AD1
            // it BINDS Del/Pin/caps to the hovered row while the mouse is
            // over it (mouse-leave restores keyboard targeting); Enter is
            // a KEY and stays on the selection (AH2 split, AL3).
            // AH4 (superseding AE4's bind-first model): clicking a row
            // selects AND activates on the matching button-up (see the
            // WM_LBUTTONDOWN/UP handlers). Keyboard navigation clears
            // hover (T8).
            // Hover changes never raise selection events (AC9a).
            // (rowAtPoint −1 here means the pointer is outside the rows or
            // the list is hidden; the menu-open case returned above.)
            if (row != app->hoveredRow) {
                app->hoveredRow = row;
                // AH16: the tooltip follows the hovered row (empty off rows).
                updateRowTooltip(*app, row);
                if (row >= 0) {
                    // AE1: arm leave tracking so WM_MOUSELEAVE clears
                    // the hover when the pointer exits the window —
                    // otherwise a stale hoveredRow keeps binding
                    // Del/Pin/caps/Enter after the mouse is gone.
                    TRACKMOUSEEVENT track{};
                    track.cbSize = sizeof(track);
                    track.dwFlags = TME_LEAVE;
                    track.hwndTrack = hwnd;
                    TrackMouseEvent(&track);
                }
                // AF1: hover-marked labels can wrap the bar (or unwrap
                // on leave) — a bare draw would clip line 2 at the old
                // window height, so hover changes reposition like
                // every other content change.
                onContentChanged(*app);
            }
        }
        return 0;
    }
    case WM_MOUSELEAVE: {
        // AE1: the pointer left the window — drop the hover binding so
        // targeting reverts to the keyboard selection (spec mouse-leave
        // rule). Silent like every hover transition (AC9a): no
        // selection events, just the redraw.
        if (app) {
            const bool rowHovered = app->hoveredRow >= 0;
            const bool pointerHovered = app->pointerXDip >= 0.0f;
            if (rowHovered) {
                app->hoveredRow = -1;
                updateRowTooltip(*app, -1);
            }
            // AR4/AR8: the hover cues die with the pointer too.
            app->pointerXDip = -1.0f;
            app->pointerYDip = -1.0f;
            if (rowHovered) {
                onContentChanged(*app); // AF1: unwrap height sync (above)
            } else if (pointerHovered) {
                draw(*app);
            }
        }
        return 0;
    }
    case WM_LBUTTONDOWN: {
        if (app) {
            // AH8: a click is a first intent - it drops the Esc recall.
            // AM12 repair: capture the recalled state BEFORE the drop -
            // a click on the primary cap drawn `Esc Clear query` (the
            // recalled-query state) must reach activateCap's ladder
            // branch with the recall intact, or the generic drop would
            // make that branch unreachable by mouse and the click would
            // paste/open instead. Every other click still drops it.
            const bool escRecalledBeforeClick = popup::escRecallActive(
                app->escRecallArmed, app->text.value(), app->escRecallQuery);
            app->escRecallArmed = false;
            const float scale = static_cast<float>(app->dpi) / 96.0f;
            const float xDip = static_cast<float>(GET_X_LPARAM(lParam)) / scale;
            const float yDip = static_cast<float>(GET_Y_LPARAM(lParam)) / scale;
            // AH15: the scroll thumb is draggable - it looks like one. Hit
            // tested before rows/caps (it sits over the rows' right margin
            // with a forgiving horizontal band) and captured for the drag.
            if (app->gfx != nullptr && app->gfx->painter) {
                const render::ScrollThumbInfo thumb = app->gfx->painter->scrollThumb();
                if (thumb.shown && xDip >= thumb.leftDip - 6.0f &&
                    xDip <= thumb.leftDip + thumb.widthDip + 6.0f &&
                    yDip >= thumb.topDip && yDip <= thumb.topDip + thumb.heightDip) {
                    app->scrollDragActive = true;
                    app->scrollDragStartYDip = yDip;
                    // AH15: the drag inverse is track-relative - while
                    // ScrollThumbInfo::topDip is absolute within the popup
                    // (needed by the hit test above). Store the track-
                    // relative top or the first move jumps by the search
                    // row's height. AP6: the content mapping is affine, so
                    // its coefficients carry the header bands too.
                    app->scrollDragStartThumbTopDip =
                        thumb.topDip - thumb.trackTopDip;
                    app->scrollDragRowsPerDip = thumb.dragRowsPerDip;
                    app->scrollDragRowBias = thumb.dragRowBias;
                    app->scrollDragTotalRows = thumb.totalRows;
                    app->scrollDragVisibleRows = thumb.visibleRows;
                    SetCapture(hwnd);
                    return 0;
                }
                // AJ9: the details-pane thumb gets the same drag contract as
                // the list thumb (it looked draggable but only the wheel
                // worked). Checked after the list thumb: they never overlap.
                const render::ScrollThumbInfo detailsThumb = app->gfx->painter->detailsThumb();
                if (detailsThumb.shown && xDip >= detailsThumb.leftDip - 6.0f &&
                    xDip <= detailsThumb.leftDip + detailsThumb.widthDip + 6.0f &&
                    yDip >= detailsThumb.topDip &&
                    yDip <= detailsThumb.topDip + detailsThumb.heightDip) {
                    app->detailsScrollDragActive = true;
                    app->detailsScrollDragStartYDip = yDip;
                    app->detailsScrollDragStartThumbTopDip =
                        detailsThumb.topDip - detailsThumb.trackTopDip;
                    app->detailsScrollDragTrackHeightDip = detailsThumb.trackHeightDip;
                    app->detailsScrollDragThumbHeightDip = detailsThumb.heightDip;
                    app->detailsScrollDragMaxScrollDip = detailsThumb.maxScrollDip;
                    SetCapture(hwnd);
                    return 0;
                }
            }
            // AU12: the More menu filter's clear button empties the filter
            // and keeps the menu open (unlike Esc, which closes the menu and
            // discards it). It exists only while the menu is open, so no
            // query-clear branch is needed here.
            if (app->gfx != nullptr && app->gfx->painter &&
                app->gfx->painter->filterClearButtonAt(xDip, yDip)) {
                app->moreFilter.clear();
                onContentChanged(*app);
                notifyAccessibleEvent(*app, EVENT_OBJECT_VALUECHANGE,
                                      kRootChildSearch);
                return 0;
            }
            // AG8d + AI11: the pills are the single mode-switch affordance -
            // clicking the inactive pill switches (mirrors Tab). The active
            // pill only returns focus to the query; when the query already
            // has focus that click is a no-op, so it neither takes the hand
            // cursor (WM_SETCURSOR) nor runs here.
            if (!app->moreMenuOpen && app->gfx != nullptr && app->gfx->painter) {
                const int pillMode = app->gfx->painter->modePillAt(xDip, yDip);
                if (pillMode >= 0) {
                    if ((pillMode == 0) != app->appsMode) {
                        switchMode(*app, pillMode == 0);
                        onContentChanged(*app);
                        notifyAccessibleEvent(*app, EVENT_OBJECT_NAMECHANGE, kRootChildSearch);
                        notifyAccessibleFocus(*app);
                    } else if (GetFocus() != hwnd) {
                        SetFocus(hwnd);
                    }
                    return 0;
                }
            }
            // Clickable caps (glyph+label rects from the last draw).
            if (app->gfx != nullptr && app->gfx->painter) {
                const int cap = app->gfx->painter->capAt(xDip, yDip);
                if (cap >= 0) {
                    // AM12 repair: only the primary cap in the recalled
                    // state (menu closed - the menu branch pre-empts in
                    // activateCap) gets its recall back, so its ladder
                    // branch runs exactly as drawn; all other caps and
                    // clicks keep the AH8 drop above.
                    if (cap == 1 && escRecalledBeforeClick &&
                        !app->moreMenuOpen) {
                        app->escRecallArmed = true;
                    }
                    activateCap(hwnd, *app, cap);
                    return 0;
                }
            }
            if (app->moreMenuOpen) {
                const int menuRow = menuRowAtPoint(*app, xDip, yDip);
                if (menuRow >= 0) {
                    // AG8e: clicking a group caption is inert (no
                    // selection move, no action) - same bounded slice.
                    if (static_cast<std::size_t>(menuRow) >= app->moreCount ||
                        !popup::menuRowSelectable(
                            app->moreItems[static_cast<std::size_t>(menuRow)])) {
                        return 0;
                    }
                    app->moreSelected = static_cast<std::size_t>(menuRow);
                    draw(*app);
                    // AE11: Help entries are explanations, not actions —
                    // a click only moves the highlight (like hover);
                    // Enter/Esc/cap closes, as before.
                    if (app->moreMenuHelp) {
                        notifyMenuItemSelected(*app);
                        return 0;
                    }
                    executeMoreAction(hwnd, *app, app->moreItems[app->moreSelected].action);
                    return 0;
                }
            }
            const int row = rowAtPoint(*app, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            if (row >= 0) {
                // AH4 (user decision): the first click on a row ACTIVATES it
                // (select + open/paste), superseding AE4's bind-first model.
                // Inspection stays on hover (AC8), so no bind-first hint or
                // armed outline is needed: the click selects the row and runs
                // the same action Enter would.
                // AI5 hardening: the activation itself waits for the matching
                // button-UP (same row, inside the drag threshold) - the press
                // only selects. A press that becomes a scroll drag or ends on
                // another row must not paste/open.
                const int before = popup::slideVisibleRow(app->selected, app->scrollOffset);
                const std::size_t beforeSelected = app->selected;
                app->selected = app->scrollOffset + static_cast<std::size_t>(row);
                app->hoveredRow = row;
                app->clickDownRow = row;
                app->clickDownPos = POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                // AF1: arm leave-tracking on the click path too (the
                // hover-move and right-click paths already did) — a
                // stationary-pointer click then exit must still fire
                // WM_MOUSELEAVE so the stale hover stops binding caps.
                {
                    TRACKMOUSEEVENT track{};
                    track.cbSize = sizeof(track);
                    track.dwFlags = TME_LEAVE;
                    track.hwndTrack = hwnd;
                    TrackMouseEvent(&track);
                }
                // Sync height: the click changed the hover state and can
                // change cap labels (bar unwraps).
                onContentChanged(*app);
                if (app->selected != beforeSelected) notifyAccessibleSelection(*app);
                if (before >= 0) {
                    beginSelectionSlide(*app, static_cast<std::size_t>(before),
                                        static_cast<std::size_t>(row));
                }
            } else {
                // AE4: a click in the query field places the caret at
                // the point (painter metrics, surrogate-snapped) —
                // the menu-open filter field included.
                int caretIdx = -1;
                if (app->gfx != nullptr && app->gfx->painter) {
                    caretIdx = app->gfx->painter->caretIndexAt(xDip, yDip);
                }
                if (caretIdx >= 0) {
                    if (app->moreMenuOpen) {
                        app->moreFilter.placeCaret(static_cast<std::size_t>(caretIdx));
                    } else {
                        app->text.placeCaret(static_cast<std::size_t>(caretIdx));
                    }
                    resetCaretBlink(*app); // AU9: a moved caret starts lit
                    SetFocus(hwnd);
                    draw(*app);
                } else {
                    SetFocus(hwnd);
                }
            }
        }
        return 0;
    }
    case WM_RBUTTONDOWN: {
        // AH8: any click is a first intent - it drops the Esc recall
        // (right-click included; left-click does the same below).
        if (app) app->escRecallArmed = false;
        if (app && !app->moreMenuOpen) {
            const int row = rowAtPoint(*app, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            if (row >= 0) {
                const std::size_t beforeSelected = app->selected;
                app->selected = app->scrollOffset + static_cast<std::size_t>(row);
                app->hoveredRow = row;
                // AE1: same leave arming as the hover path.
                TRACKMOUSEEVENT track{};
                track.cbSize = sizeof(track);
                track.dwFlags = TME_LEAVE;
                track.hwndTrack = hwnd;
                TrackMouseEvent(&track);
                draw(*app);
                if (app->selected != beforeSelected) notifyAccessibleSelection(*app);
                openMoreMenu(*app);
            }
        }
        return 0;
    }
    case WM_LBUTTONUP:
        // AH15: end a thumb drag (capture is released with it).
        if (app && app->scrollDragActive) {
            app->scrollDragActive = false;
            ReleaseCapture();
            return 0;
        }
        // AJ9: same end for the details-pane thumb drag.
        if (app && app->detailsScrollDragActive) {
            app->detailsScrollDragActive = false;
            ReleaseCapture();
            return 0;
        }
        // AI5: a row click activates only on release over the same row and
        // within the system drag threshold (the press selected). A drag that
        // ends elsewhere is a scroll/selection gesture, not a paste.
        if (app && app->clickDownRow >= 0) {
            const int row =
                rowAtPoint(*app, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            const int dx = GET_X_LPARAM(lParam) - app->clickDownPos.x;
            const int dy = GET_Y_LPARAM(lParam) - app->clickDownPos.y;
            const bool sameRow = row == app->clickDownRow;
            const bool withinDrag =
                std::abs(dx) <= GetSystemMetrics(SM_CXDRAG) &&
                std::abs(dy) <= GetSystemMetrics(SM_CYDRAG);
            app->clickDownRow = -1;
            if (sameRow && withinDrag) {
                activateSelected(*app, false, keyActionTargetIndex(*app));
            }
        }
        return 0;
    case WM_CAPTURECHANGED:
        // AH15: losing capture (another window, Alt+Tab, hide) ends the drag.
        if (app) {
            app->scrollDragActive = false;
            app->detailsScrollDragActive = false;
        }
        return 0;
    case WM_MOUSEWHEEL:
        // AH8: the wheel is an interaction too - it drops the Esc recall
        // (spec lifecycle: any other key, click or hide).
        if (app) app->escRecallArmed = false;
        if (app && app->moreMenuOpen) {
            // AD10: wheel over the menu card scrolls the MENU viewport
            // (not the list behind it); selection keys re-home it via
            // refreshMoreMenu's ensure-visible. The card spans below the
            // search row inside the list width.
            const float wheelScale = static_cast<float>(app->dpi) / 96.0f;
            RECT wheelRect{};
            POINT wheelPt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            const bool overCard =
                app->popup != nullptr && GetWindowRect(hwnd, &wheelRect) &&
                ScreenToClient(hwnd, &wheelPt) &&
                wheelScale > 0.0f &&
                static_cast<float>(wheelPt.y) / wheelScale >=
                    popup::searchRowHeightDip(render::textScaleFactor()) &&
                static_cast<float>(wheelPt.x) / wheelScale <
                    static_cast<float>(popupWidths(*app).listDip);
            if (overCard) {
                const int notches = -GET_WHEEL_DELTA_WPARAM(wParam) / WHEEL_DELTA;
                const std::size_t visible =
                    menuVisibleCountFor(*app, app->moreCount);
                app->moreScrollOffset = popup::wheelScrollOffset(
                    app->moreCount, visible, app->moreScrollOffset, notches);
                draw(*app);
                return 0;
            }
            // Over the list side but not the card (search row): consume
            // rather than scrolling the hidden list behind the menu.
            // Over the pane: fall through to the pane scroll below.
            // AR6: the search row spans the full width now, so a point in
            // its band is consumed even over the pane column.
            if (wheelScale > 0.0f &&
                (static_cast<float>(wheelPt.y) / wheelScale <
                     popup::searchRowHeightDip(render::textScaleFactor()) ||
                 static_cast<float>(wheelPt.x) / wheelScale <
                     static_cast<float>(popupWidths(*app).listDip))) {
                return 0;
            }
        }
        if (app) {
            const int notches = -GET_WHEEL_DELTA_WPARAM(wParam) / WHEEL_DELTA;
            const details_layout::Widths widths = popupWidths(*app);
            RECT rect{};
            // AR6: the pane starts below the search band, so a wheel in the
            // top-right corner (now the search row) is not a pane scroll.
            const bool overPane = widths.paneDip > 0 && GetWindowRect(hwnd, &rect) &&
                (GET_X_LPARAM(lParam) - rect.left) * 96 >=
                    widths.listDip * static_cast<int>(app->dpi) &&
                (GET_Y_LPARAM(lParam) - rect.top) * 96 >=
                    static_cast<int>(popup::searchRowHeightDip(
                                         render::textScaleFactor()) *
                                     static_cast<float>(app->dpi));
            if (overPane) {
                const float next = app->detailsScrollDip +
                    static_cast<float>(notches) * 48.0f;
                // Y5: clamp the stored offset to the measured maximum
                // (and 0), same bound the renderer derives at draw time.
                app->detailsScrollDip = popup::clampedDetailsScrollDip(
                    next, app->detailsMaxScrollDip);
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
        else if (app && wParam == kTimestampTimerId) {
            // AG8b: one wake per minute; the redraw re-arms only when a
            // minute-granular stamp is still on screen.
            KillTimer(hwnd, kTimestampTimerId);
            app->timestampTimerActive = false;
            draw(*app);
        }
        else if (app && wParam == kCaretTimerId) {
            // AU9: one blink step; the redraw below re-arms it (one-shot
            // chain) only while the caret is still visible and focused.
            // A wake already queued when the blink was reset or stopped is
            // stale - KillTimer does not retract it - so ignore it instead
            // of flipping the caret dark right after a keystroke.
            KillTimer(hwnd, kCaretTimerId);
            const bool armed = app->caretTimerActive;
            app->caretTimerActive = false;
            if (armed) {
                app->caretVisible = !app->caretVisible;
                draw(*app);
            }
        }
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
                triggerIndexRebuild(*app, app->rebuildSource);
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
            scheduleIndexRebuild(*app, tapir::indexwatch::kIndexRebuildDebounceMs,
                                 kRebuildSourceStartMenu);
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
            onContentChanged(*app);
            // Warm the first screenful while still hidden, so the first
            // show hits the cache instead of cold letter tiles. Bounded to
            // visible-row count; already-queued keys are skipped.
            primeVisibleRowIcons(*app);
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
            case tray::Command::Show:
                // AH16: show from the tray without toggling (left click
                // already toggles; this is the discoverable explicit path).
                if (!app->visible) show(*app);
                break;
            case tray::Command::Animations: {
                const bool next = !app->settings.general.animations;
                const std::array<config_writer::Value, 1> values{{
                    {"general.animations", next ? "true" : "false"}}};
                commitConfig(*app, values);
                break;
            }
            case tray::Command::Settings: {
                openSettingsWindow(*app);
                break;
            }
            case tray::Command::RefreshIndex:
                if (app->appIndex != nullptr) {
                    diagnostics::append(util::config::logPath(),
                                        "tray: app index refresh requested\n");
                    triggerIndexRebuild(*app, kRebuildSourceTray, true);
                    // AI11: confirm the click was received - the rebuild is
                    // silent otherwise (log only) and can take a while.
                    tray::showInfo(L"App index",
                                   L"Refreshing the app index\u2026");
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
        if (app != nullptr && !app->demoMode && app->clipboard != nullptr) {
            // Z6/AA5b: capture the selected entry's stable key (its full
            // text) BEFORE Push mutates entries_ (insert / move-to-front),
            // so the re-rank that follows can follow the same entry by key
            // instead of by a positional index the Push just invalidated.
            // AA5b: derive ONCE — while hidden no re-rank runs between
            // captures, so results[] indices go stale after the first
            // Push and a per-capture re-derive would name the WRONG
            // entry. A pending full-text key stays valid across pushes.
            const bool hadPendingBefore = app->captureFollowPending;
            bool derivedNow = false;
            if (!app->appsMode && !app->captureFollowPending &&
                app->resultCount > 0 && app->selected < app->resultCount &&
                app->selected < app->results.size()) {
                if (const clipboard::Entry* selected =
                        app->clipboard->EntryAt(app->results[app->selected].index)) {
                    if (popup::captureFollowKeyNeedsDerivation(
                            app->captureFollowPending, true, selected->text)) {
                        app->captureFollowKey = selected->text;
                        app->captureFollowPending = true;
                        derivedNow = true;
                    }
                }
            }
            // AD8: snapshot transition across this capture, judged BEFORE
            // Push. While hidden the status text was already cleared at
            // hide, so refreshStatusAfterCapture's promise check cannot
            // see the invalidation — the transition itself is the signal.
            const bool hadUndoSnapshotBefore =
                app->clipboard->HasUndoSnapshot();
            const clipboard::CaptureOutcome captureOutcome =
                clipboard::CaptureUpdateOutcome(app->settings.history,
                                                *app->clipboard);
            if (captureOutcome == clipboard::CaptureOutcome::TooLarge) {
                // AE13: an oversized copy is not saved; say so once —
                // now while visible, stashed via pendingStatusOnShow
                // while hidden (consumed by the next show, AD8 pattern).
                // Privacy-blocked copies never reach here (silent).
                if (app->visible) {
                    setStatus(*app, status::copyTooLarge());
                } else {
                    app->pendingStatusOnShow = status::copyTooLarge();
                }
            }
            if (captureOutcome == clipboard::CaptureOutcome::NonText &&
                !app->nonTextNoticeShown) {
                // AH6: images/files are not saved; say it once per run
                // instead of vanishing silently. Privacy-blocked copies
                // never reach here (fail-closed silence stays).
                app->nonTextNoticeShown = true;
                if (app->visible) {
                    setStatus(*app, status::nonTextCopySkipped());
                } else {
                    app->pendingStatusOnShow = status::nonTextCopySkipped();
                }
            }
            if (captureOutcome == clipboard::CaptureOutcome::Changed) {
                refreshStatusAfterCapture(*app);
                if (!app->visible && hadUndoSnapshotBefore &&
                    !app->clipboard->HasUndoSnapshot()) {
                    app->pendingStatusOnShow = status::undoInvalidatedByCapture();
                }
                markHistoryChanged(*app);
                if (app->visible && !app->appsMode) onContentChanged(*app);
            } else if (derivedNow || !hadPendingBefore) {
                // Only a key derived by THIS (failed) update is dropped;
                // a pre-existing pending key survives a no-op update.
                app->captureFollowPending = false;
                app->captureFollowKey.clear();
            }
        }
        return 0;
    case WM_SETTINGCHANGE:
        if (app && !motionAllowed(*app)) {
            snapSelection(*app);
            snapCompact(*app);
        }
        if (app && wParam == SPI_SETHIGHCONTRAST) {
            if (app->gfx != nullptr && app->popup != nullptr) {
                gfx::applyPalette(*app->gfx, app->popup, app->settings);
            }
            if (app->popup != nullptr) draw(*app);
        } else if (app && app->visible && app->gfx != nullptr) {
            // Other setting changes (notably Windows text size): mirror
            // the WM_DPICHANGED path (AC4) — the painter re-reads the
            // factor, then reposition + resize so bar/row heights settle
            // at the new factor immediately instead of clipping until
            // the next content change. refreshSize draws once.
            gfx::applySettings(*app->gfx, app->popup, app->settings);
            reposition(*app, desiredHeightDip(*app));
            RECT rect{};
            if (GetWindowRect(hwnd, &rect)) app->showFinalPos = {rect.left, rect.top};
            refreshSize(*app);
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
    case kProbeMenuOpenMessage:
    case kProbeMenuCloseMessage:
        // Demo-only probe triggers: UIA verification drives the transient
        // menu by message instead of simulating Ctrl+K through the keyboard
        // hook. They never run outside --demo (tools/probe-uia.ps1).
        if (app && app->demoMode) {
            if (message == kProbeMenuOpenMessage) {
                // AU1: openMoreMenu syncs the menu height itself now.
                openMoreMenu(*app);
            } else {
                closeMoreMenu(*app);
                onContentChanged(*app);
            }
        }
        return 0;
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

    app.detailsOpen = app.settings.window.detailsPane;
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
    // AH16/D4: one row tooltip for the popup (launch target on app rows).
    // The v6 common-controls class must be initialized explicitly (the
    // manifest now declares the v6 dependency) or TOOLTIPS_CLASSW falls
    // back to a build where TTM_ADDTOOLW with the full TOOLINFO size fails.
    {
        INITCOMMONCONTROLSEX icc{};
        icc.dwSize = sizeof(icc);
        icc.dwICC = ICC_WIN95_CLASSES; // includes the tooltip class
        InitCommonControlsEx(&icc);
    }
    app.tooltip = CreateWindowExW(
        WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
        WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, CW_USEDEFAULT, CW_USEDEFAULT,
        CW_USEDEFAULT, CW_USEDEFAULT, app.popup, nullptr,
        GetModuleHandleW(nullptr), nullptr);
    if (app.tooltip != nullptr) {
        TTTOOLINFOW tool{};
        tool.cbSize = sizeof(tool);
        tool.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        tool.hwnd = app.popup;
        tool.uId = reinterpret_cast<UINT_PTR>(app.popup);
        tool.lpszText = const_cast<LPWSTR>(L"");
        const LRESULT added =
            SendMessageW(app.tooltip, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
        if (added == 0) {
            // D4: a tooltip that cannot register is dead weight - say so in
            // the log and drop it instead of silently claiming the feature.
            diagnostics::append(util::config::logPath(),
                                "row tooltip could not be registered\n");
            DestroyWindow(app.tooltip);
            app.tooltip = nullptr;
        } else {
            // Long launch targets wrap instead of running off the screen.
            SendMessageW(app.tooltip, TTM_SETMAXTIPWIDTH, 0, 600);
            applyTooltipTheme(app);
        }
    }
    if (!app.demoMode) ::AddClipboardFormatListener(app.popup);

    reposition(app, maxHeightDip(app));
    RECT rect{};
    GetWindowRect(app.popup, &rect);
    app.gfx = gfx::create(app.popup, app.dpi, rect.right - rect.left, rect.bottom - rect.top,
                          app.settings);
    // The popup starts hidden, so shrink the max-height buffers right away;
    // draw() restores them before the first present.
    if (app.gfx != nullptr) gfx::shrinkBuffers(*app.gfx);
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

// AI11: the shell surfaces that can be foreground when the popup opens from
// the tray. Their class names are stable; matching is exact.
bool isShellWindow(HWND hwnd) noexcept {
    if (hwnd == nullptr) return false;
    wchar_t cls[128]{};
    if (GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls))) == 0) return false;
    static constexpr const wchar_t* kShellClasses[] = {
        L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd", L"NotifyIconOverflowWindow",
        L"TopLevelWindowForOverflowXamlIsland", L"Progman", L"WorkerW",
        L"MultitaskingViewFrame", L"XamlExplorerHostIslandWindow"};
    for (const wchar_t* name : kShellClasses) {
        if (wcscmp(cls, name) == 0) return true;
    }
    return false;
}

// AJ12: the last non-shell foreground is tracked CONTINUOUSLY (an
// out-of-context WinEvent hook delivered on our own message loop, so no
// polling), not only when a show happens to see a non-shell window. The
// first tray-open after launch used to fall back to the taskbar because
// nothing had recorded the app the user came from.
namespace {
AppState* g_foregroundOwner = nullptr;
HWINEVENTHOOK g_foregroundHook = nullptr;

void CALLBACK foregroundEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject,
                                  LONG idChild, DWORD, DWORD) {
    if (event != EVENT_SYSTEM_FOREGROUND || hwnd == nullptr) return;
    if (idObject != OBJID_WINDOW || idChild != CHILDID_SELF) return;
    AppState* app = g_foregroundOwner;
    if (app == nullptr || hwnd == app->popup) return;
    if (!isShellWindow(hwnd) && IsWindowVisible(hwnd) != FALSE) {
        app->lastExternalForeground = hwnd;
    }
}
} // namespace

void installForegroundTracking(AppState& app) {
    g_foregroundOwner = &app;
    if (g_foregroundHook == nullptr) {
        g_foregroundHook = SetWinEventHook(
            EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
            foregroundEventProc, 0, 0, WINEVENT_OUTOFCONTEXT);
    }
    // Seed from whoever had focus before launch so the first show is right.
    const HWND foreground = GetForegroundWindow();
    if (foreground != nullptr && !isShellWindow(foreground)) {
        app.lastExternalForeground = foreground;
    }
}

void uninstallForegroundTracking() {
    if (g_foregroundHook != nullptr) {
        UnhookWinEvent(g_foregroundHook);
        g_foregroundHook = nullptr;
    }
    g_foregroundOwner = nullptr;
}

void show(AppState& app, bool animate) {
    if (app.popup == nullptr || app.visible) return;
    // AI11: when the popup opens from the tray icon the foreground window
    // is the taskbar (or its overflow), and "paste into the taskbar" is
    // never what the user means. The tracked last non-shell foreground is
    // the paste target in that case.
    const HWND foreground = GetForegroundWindow();
    if (foreground != nullptr && !isShellWindow(foreground)) {
        app.lastExternalForeground = foreground;
    }
    app.previous =
        isShellWindow(foreground) && app.lastExternalForeground != nullptr &&
                IsWindow(app.lastExternalForeground) != FALSE
            ? app.lastExternalForeground
            : foreground;
    stopCompactTimer(app);
    app.compactAnimation.reset();
    app::refreshResults(app);
    // AH8: a query recalled from an Esc hide re-shows SELECTED, so the next
    // explicit action (typing, Delete) replaces it and the next Esc is the
    // explicit second intent that clears it.
    if (app.escRecallArmed && !app.text.value().empty() &&
        app.text.value() == app.escRecallQuery) {
        app.text.selectAll();
    }
    syncDpiToMonitor(app);
    reposition(app, desiredHeightDip(app));
    RECT rect{};
    if (GetWindowRect(app.popup, &rect)) app.showFinalPos = {rect.left, rect.top};
    bool showAnimating = false;
    if (app.gfx != nullptr && motionAllowed(app) && animate) {
        const std::int64_t now = static_cast<std::int64_t>(GetTickCount64());
        app.showAnimation.reset();
        app.showAnimation.start(now, anim::kShowMs);
        setWindowTop(app, app.showFinalPos.y +
                              static_cast<int>(showOffsetPx(app, 0.0f)));
        if (SetTimer(app.popup, kShowTimerId, kFrameIntervalMs, nullptr) != 0) {
            app.showTimerActive = true;
            showAnimating = true;
        } else {
            app.showAnimation.snap();
            setWindowTop(app, app.showFinalPos.y);
        }
    }
    // AG8a: start the fade at (near) transparent before the window is
    // shown, so the first visible frame is not a full-opacity flash that
    // then dims. The rise and the fade share the one timeline; motion-off
    // shows at full opacity immediately.
    if (app.gfx != nullptr) gfx::setVisualState(*app.gfx, showAnimating ? 0.0f : 1.0f, 0.0f);
    draw(app);
    SetWindowPos(app.popup, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    ShowWindow(app.popup, SW_SHOWNOACTIVATE);
    // AH9: verify the foreground claim (direct, then the documented
    // AttachThreadInput fallback) instead of painting a caret while keys go
    // to the window behind. WM_SETFOCUS also updates focused if it lands
    // later; this is the truthful value at show time.
    app.focused = claimForeground(app.popup);
    if (!app.focused) {
        diagnostics::append(util::config::logPath(),
                            "tapir: popup shown without foreground focus\n");
        // AI11: a visible but keyless popup would cover the screen while
        // typing goes to the window behind it. Retract it; the hotkey
        // press simply did not open (the next press retries the claim).
        // AL1: a retract must explain itself — the log line alone left
        // the hotkey looking dead. The tray balloon is the visible
        // surface for a window that stayed hidden (the same notice the
        // tray refresh confirmation uses); the verified-focus invariant
        // above is unchanged.
        // AM21a: with no tray icon the balloon itself no-ops (showInfo
        // returns false) - the log line above already ran; add a
        // distinct one so the absent-tray case is diagnosable. The
        // popup still must not show keyless either way.
        if (!tray::showInfo(std::wstring(kAppName),
                            L"tapir could not take focus, so the popup stayed "
                            L"hidden. Press the hotkey again.")) {
            diagnostics::append(util::config::logPath(),
                                "tapir: focus-claim balloon not shown "
                                "(tray icon absent)\n");
        }
        stopShowTimer(app);
        app.showAnimation.snap();
        ShowWindow(app.popup, SW_HIDE);
        return;
    }
    draw(app);
    app.visible = true;
    // AU9: the draw above ran while still "hidden", so arm the blink now that
    // the popup counts as visible (nothing runs in demo mode).
    syncCaretTimer(app);

    // Prefetch icons for the visible rows before the show animation completes.
    // The worker runs off the UI thread; the top row gets the letter tile until
    // its HBITMAP lands via kIconReadyMessage. No per-row deadline beyond the
    // top row is enforced — rows 2..k arrive as the worker finishes them.
    primeVisibleRowIcons(app);
    // AG8a: the fade's own timer owns opacity while it runs (tickShow sets
    // it and finishes at 1.0); only an un-animated show forces full
    // opacity here.
    if (app.gfx != nullptr && !showAnimating) gfx::setVisualState(*app.gfx, 1.0f, 0.0f);
    notifyAccessibleEvent(app, EVENT_OBJECT_SHOW, CHILDID_SELF);
    notifyStructureChanged(app);
    notifyAccessibleFocus(app);

    // AD8: a capture killed the delete-undo promise while hidden —
    // surface that truth exactly once on this show, then consume it.
    // setStatus clears any pending notice, so copy it out first; a
    // newer sentence set meanwhile would already have cleared it.
    if (app.pendingStatusOnShow.has_value()) {
        const std::wstring pending = *app.pendingStatusOnShow;
        app.pendingStatusOnShow.reset();
        setStatus(app, pending);
    }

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
            triggerIndexRebuild(app, kRebuildSourceStaleOnShow);
        }
    }
}

void hide(AppState& app) {
    if (app.popup == nullptr || !app.visible) return;
    // AH8: every hide drops the Esc recall; the Esc path re-arms it after
    // this call (only an Esc hide is a first intent that can be repeated).
    app.escRecallArmed = false;
    app.escRecallQuery.clear();
    // AI10: each cold open shows the next first-run tip (when teaching is
    // still active), so a user who only opens the popup still learns it.
    // AM11: stop after one full cycle - rotating away forever leaves a
    // first-run user with no stable placeholder; after the last tip the
    // default hint (coldOpenPlaceholder) stays instead.
    if (app.firstRunHint) {
        if (app.firstRunTip + 1 >= popup::kFirstRunTipCount) {
            app.firstRunHint = false;
        } else {
            ++app.firstRunTip;
        }
    }
    // AH15/AJ9: a hide ends any thumb drag (capture loss also lands here).
    app.scrollDragActive = false;
    app.detailsScrollDragActive = false;
    // AI5: a hide ends any half-finished row click press.
    app.clickDownRow = -1;
    clearStatus(app);
    // AF4(a): hide resets the raise dedupe too (clearStatus already
    // did; belt-and-braces so a re-show + identical set always raises).
    app.statusRaiseLastValid = false;
    app.statusRaiseLastText.clear();
    app.statusRaiseRootValid = false;
    app.statusRaiseRootText.clear();
    // AA7.9: text-undo history does not survive hide/show (the query
    // text itself is retained in both buffers).
    app.text.clearUndo();
    app.moreFilter.clearUndo();
    app.composing = false; // AE5: a hide cancels any live composition
    app.imeComposition.clear(); // AI9: and its inline display
    app.imeCompositionCaret = 0;
    // AE1: hover does not survive hide/show. The pointer is gone while
    // hidden, and show()'s refreshResults can cache-hit with the query
    // and revision unchanged, skipping its own hover clears — a stale
    // hoveredRow would keep binding Enter/caps and drawing hover fill
    // until the next mouse/keyboard navigation. Silent like every hover
    // transition (AC9a): no selection events.
    app.hoveredRow = -1;
    // AR4/AR8: the pointer hover dies with the window too.
    app.pointerXDip = -1.0f;
    app.pointerYDip = -1.0f;
    closeMoreMenu(app);
    stopSelectionTimer(app);
    app.selectionAnimation.reset();
    stopShowTimer(app);
    app.showAnimation.snap();
    setWindowTop(app, app.showFinalPos.y);
    if (app.popup != nullptr && app.timestampTimerActive) {
        KillTimer(app.popup, kTimestampTimerId); // AG8b: no ticks while hidden
        app.timestampTimerActive = false;
    }
    if (app.popup != nullptr && app.caretTimerActive) {
        KillTimer(app.popup, kCaretTimerId); // AU9: no blink while hidden
        app.caretTimerActive = false;
    }
    app.caretVisible = true; // AU9: next show starts on the visible phase
    stopCompactTimer(app);
    app.compactAnimation.reset();
    if (app.gfx != nullptr) gfx::setVisualState(*app.gfx, 1.0f, 0.0f);
    if (app.gfx != nullptr) gfx::trim(*app.gfx);
    // Drop cached text layouts while hidden; they rebuild lazily on the
    // next show and only cost a sub-millisecond re-creation there.
    if (app.gfx != nullptr && app.gfx->painter.has_value())
        app.gfx->painter->clearTextCache();
    // Release the bulk of the icon cache (top rows stay warm) and shrink the
    // max-height swap-chain buffers to 1x1: both rebuild/restore on show.
    if (app.gfx != nullptr && app.gfx->iconLoader)
        app.gfx->iconLoader->TrimCacheTo(icons::kIconCacheKeepOnHide);
    if (app.gfx != nullptr) gfx::shrinkBuffers(*app.gfx);
    // Clipboard previews/fuzzy views are derived caches; drop them while
    // hidden so idle resident memory is raw text + folded forms only.
    if (app.clipboard != nullptr) app.clipboard->ReleaseDerived();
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
