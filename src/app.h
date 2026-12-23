#pragma once

#include <windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "anim.h"
#include "config.h"
#include "config_file.h"
#include "fuzzy.h"
#include "gfx.h"
#include "input.h"
#include "popup_logic.h"
#include "util/start_menu_watcher.h"

namespace tapir {

namespace index {
struct App;
class Index;
struct Snapshot;
} // namespace index

namespace clipboard {
class History;
struct Entry;
} // namespace clipboard

inline constexpr std::size_t kMaxResults = 256;
// AM3: the More-menu buffer capacity lives with the menu lists it must
// fit (popup::kMaxMoreActions, sized for the 27-item unfiltered help
// list); AD10's menu viewport makes every row reachable.
inline constexpr unsigned int kIndexReadyMessage = WM_APP + 1;
inline constexpr unsigned int kSettingsChangedMessage = WM_APP + 2;
inline constexpr unsigned int kStartMenuChangedMessage = WM_APP + 7;
// SHChangeNotifyRegister delivery message for the shell:AppsFolder PIDL
// (see docs/research/appsfolder-notifications.md); every message means the
// folder view is dirty, so it schedules one debounced re-enumeration.
inline constexpr unsigned int kAppsFolderChangedMessage = WM_APP + 8;

struct AppState {
    ~AppState();

    HWND popup = nullptr;
    // AH16: row tooltip (launch target) owned by the popup; null if creation
    // failed (the feature is then simply absent).
    HWND tooltip = nullptr;
    HWND previous = nullptr;
    // AI11: last foreground window that was not the shell/taskbar. A
    // tray-opened popup sees the taskbar as foreground; pasting there is
    // never the intent, so show() falls back to this remembered window.
    HWND lastExternalForeground = nullptr;
    // AH3: the hotkey text that is actually registered right now (empty
    // when none). A rejected new hotkey restores this instead of leaving
    // the launcher with none.
    std::wstring activeHotkey;
    int hotkeyId = 1;
    config_file::Watcher configWatcher;
    bool visible = false;
    Settings settings = defaultSettings();
    bool demoMode = false;
    // Demo/capture override: render with Windows high-contrast system colors
    // without changing the machine's accessibility settings.
    bool demoHighContrast = false;
    std::wstring demoQuery;
    std::unique_ptr<gfx::Context> gfx;
    input::TextBuffer text;
    // Retained per-mode query text, swapped in/out by switchMode (the live
    // buffer above always holds the active mode's query).
    popup::ModeQueryBuffers modeQueries;
    bool appsMode = true;
    bool focused = false;
    // AH8: query retained by an Esc hide. The next show selects it, and the
    // next Esc is the explicit second intent that clears it (any other key
    // or a different hide path disarms). Holds the text at hide time so an
    // edit can never make a later Esc clear something else.
    std::wstring escRecallQuery;
    bool escRecallArmed = false;
    bool pasteActive = false;
    std::uint64_t deactivationTick = 0;
    bool selfWritePending = false;
    bool restartRequested = false;
    unsigned dpi = 96;
    anim::Timeline showAnimation;
    bool showTimerActive = false;
    POINT showFinalPos{};
    anim::Timeline selectionAnimation;
    bool selectionTimerActive = false;
    std::size_t selectionFromRow = 0;
    std::size_t selectionToRow = 0;
    anim::Timeline compactAnimation;
    bool compactTimerActive = false;
    int compactFromHeightDip = 0;
    int compactToHeightDip = 0;

    std::unique_ptr<index::Index> appIndex;
    std::unique_ptr<util::StartMenuWatcher> startMenuWatcher;
    bool indexRebuildTimerActive = false;
    // Triggering source for the rebuild armed on kIndexRebuildTimerId
    // (e.g. "appsfolder", "startmenu", "stale-on-show"); stamped by
    // scheduleIndexRebuild, read when the debounce fires. Last trigger wins
    // when several sources share one pending rebuild.
    std::string rebuildSource;
    // SHChangeNotifyRegister id for shell:AppsFolder, 0 when unavailable.
    ULONG appsFolderNotifyId = 0;
    // RegisterWindowMessageW(L"TaskbarCreated"); 0 when the broadcast is
    // unavailable. Explorer sends it after a restart, which drops both the shell
    // notification registration and the tray icon.
    UINT taskbarCreatedMessage = 0;
    // Started at the first notification of a burst; used to cap how long further
    // notifications may keep restarting the rebuild timer.
    std::uint64_t appsFolderBurstStartTick = 0;
    bool appsFolderBurstActive = false;
    std::shared_ptr<const index::Snapshot> snapshot;
    std::unique_ptr<clipboard::History> clipboard;
    std::uint64_t clipboardRevision = 0;
    bool historySaveTimerActive = false;
    // AG8b: the minute-aligned timestamp redraw timer is armed (only while
    // visible and only when a drawn relative stamp is minute-granular).
    bool timestampTimerActive = false;
    // AU9: the caret blink is a one-shot timer chain armed only while the
    // popup is visible and focused (never in demo captures, which keep a
    // solid caret). caretVisible is the on phase the painter draws.
    bool caretTimerActive = false;
    bool caretVisible = true;
    // AH6: the one-time "only text is saved" notice already fired this run.
    bool nonTextNoticeShown = false;
    std::array<fuzzy::Result, kMaxResults> results{};
    // Bumped whenever refreshResults actually re-ranks, so window.cpp can emit
    // an accessibility structure event only when the visible data changed.
    std::uint64_t resultsRevision = 0;
    std::size_t resultCount = 0;
    std::size_t selected = 0;
    std::size_t scrollOffset = 0;
    int hoveredRow = -1;
    // AR4/AR8: last pointer position over the popup in DIP (-1 = outside or
    // unknown), updated on WM_MOUSEMOVE and cleared on mouse-leave/hide. The
    // painter derives its hover cues (caps, mode pills, menu filter clear
    // button, scroll thumbs) from it; it never changes layout or targeting.
    float pointerXDip = -1.0f;
    float pointerYDip = -1.0f;
    // AI10: the first-run teaching cycle (placeholder tips) - independent
    // of the tray balloon, which the shell may suppress. Cleared by the
    // same marker the balloon writes.
    bool firstRunHint = false;
    int firstRunTip = 0;
    // AI5: press-pair tracking for row activation. A row click selects on
    // press but only activates on release over the same row within the
    // system drag threshold - a press that turns into a drag must never
    // paste into another window or open an app by accident.
    int clickDownRow = -1;
    POINT clickDownPos{};
    // AH15: list scrollbar thumb drag state (captured while the pointer
    // holds the thumb; the thumb geometry comes from the last draw).
    bool scrollDragActive = false;
    float scrollDragStartYDip = 0.0f;
    float scrollDragStartThumbTopDip = 0.0f;
    // AP6: affine content-mapping coefficients of the thumb the drag started
    // on (header bands count as content, not rows), replacing the row-only
    // track fraction the inverse used before.
    float scrollDragRowsPerDip = 0.0f;
    float scrollDragRowBias = 0.0f;
    std::size_t scrollDragTotalRows = 0;
    std::size_t scrollDragVisibleRows = 0;
    // AJ9: details-pane scrollbar thumb drag state (same capture pattern as
    // the list thumb; geometry from the last draw's detailsThumb()).
    bool detailsScrollDragActive = false;
    float detailsScrollDragStartYDip = 0.0f;
    float detailsScrollDragStartThumbTopDip = 0.0f;
    float detailsScrollDragTrackHeightDip = 0.0f;
    float detailsScrollDragThumbHeightDip = 0.0f;
    float detailsScrollDragMaxScrollDip = 0.0f;
    // AE5: an IME composition is in flight in the query/filter field
    // (WM_IME_STARTCOMPOSITION..ENDCOMPOSITION). While composing,
    // Enter confirms the composition instead of activating — the
    // activation chords are suppressed until ENDCOMPOSITION.
    bool composing = false;
    // AI9: the live IME composition string (display-only: spliced at the
    // caret and underlined by the painter) and the IME caret inside it.
    std::wstring imeComposition;
    std::size_t imeCompositionCaret = 0;
    float detailsScrollDip = 0;
    // Y5: measured maximum details-pane scroll (DIP) from the last draw;
    // the wheel handler clamps the stored offset to it.
    float detailsMaxScrollDip = 0;
    const clipboard::Entry* detailsEntry = nullptr;
    // D2: history revision that detailsEntry was resolved at. Entry
    // storage can recycle the same address for a different entry after
    // an erase, so the pointer alone is not a stable cache key.
    std::uint64_t detailsEntryRevision = 0;
    // AJ12: identity of the entry the current details scroll belongs to
    // (text hash). A clipboard revision change no longer resets the pane
    // scroll unless the displayed text itself changed.
    std::uint64_t detailsScrollEntryHash = 0;
    // AG8c/verifier: code-point count of detailsEntry->text, computed once
    // when the displayed entry changes (a 1 MB scan per draw otherwise).
    std::size_t detailsCodePointCount = 0;
    std::wstring rankedQuery;
    // Pre-folded copy of rankedQuery, updated alongside it. Reused buffer;
    // no allocation after the first keystroke of the session.
    std::wstring rankedFoldedQuery;
    const index::Snapshot* rankedSnapshot = nullptr;
    bool rankedAppsMode = true;
    std::uint64_t rankedClipboardRevision = 0;
    bool moreMenuOpen = false;
    // AB1: the open menu is showing the help list (chord explanations)
    // instead of row actions; cleared on any menu close/open.
    bool moreMenuHelp = false;
    // The transient status sentence in the command bar (#77): failures,
    // did-nothing notices, confirmations and the clear-all arm prompt.
    // Empty while nothing to report; replaced, never stacked. AF4
    // persistence classes decide what a query-changing edit does
    // (popup::statusPersistence at the clearStatus funnel): plain
    // confirmations/prompts/no-op notices and pure context notices
    // (unavailable here / nothing to act on, AG8g) clear; failure
    // sentences with a remedy, undo-promising sentences and the
    // pending-on-show capture notice persist until the next action
    // attempt sets its own sentence, Esc/dismiss clears, mode switch,
    // menu close, pane toggle or hide. Navigation keys that leave the
    // query unchanged never clear it.
    std::wstring statusText;
    // AF4(a) oracle repair: last value actually raised by
    // notifyStatusChanged, tracked per raise target (the Status node's
    // Name, the Root's HelpText) so a target that was unreachable when
    // the other raised still gets its first raise later. A persisted
    // sentence re-announced on every keystroke raises only once;
    // clearStatus/hide reset both so Clear→set-same-text still raises.
    std::wstring statusRaiseLastText;
    std::wstring statusRaiseRootText;
    bool statusRaiseLastValid = false;
    bool statusRaiseRootValid = false;
    // AD8: a capture invalidated the delete-undo snapshot while hidden;
    // the sentence is stashed here and applied on the next show (only if
    // no newer setStatus landed meanwhile — setStatus clears it).
    std::optional<std::wstring> pendingStatusOnShow;
    // (AD3 preservation rides statusRevision below, not a flag.)
    // Clear-all arm-and-confirm: the first invocation arms with the live
    // unpinned count and shows the arm sentence; a second invocation at
    // the same count executes (popup::clearAllConfirmed). Any
    // status-clearing event disarms (see clearStatus in window.cpp).
    bool clearAllArmed = false;
    std::size_t clearAllArmedCount = 0;
    input::TextBuffer moreFilter;
    std::size_t moreSelected = 0;
    std::size_t moreCount = 0;
    // AD10: first absolute menu row in the (work-area-capped) menu
    // viewport; kept so the selected row stays visible and hit-testing
    // matches the painted rows.
    std::size_t moreScrollOffset = 0;
    // AD3: bumped by setStatus/clearStatus so dispatchEditing can tell a
    // handler-set sentence (even an identical rebuild) from a stale one.
    std::uint64_t statusRevision = 0;
    std::array<popup::MoreItem, popup::kMaxMoreActions> moreItems{};
    // Live label for the clear-all menu item ("Delete all unpinned (n)"),
    // owned here because MoreItem labels are views.
    std::wstring moreClearLabel;
    // Runtime details-pane toggle (menu action), initialized from
    // settings.window.detailsPane at window creation; config untouched.
    bool detailsOpen = false;
    // Z6: stable capture-follow key (the selected entry's full text,
    // captured before a clipboard Push mutates entries_) consumed by the
    // next clipboard re-rank in refreshResults, then cleared.
    std::wstring captureFollowKey;
    bool captureFollowPending = false;
    // Z2: measured bar-wrap verdict from the painter's last draw, keyed by
    // the bar signature it was measured for (-1/empty = none). The bar
    // builder substitutes it for the estimated wrap verdict on a matching
    // signature, so window height follows measured widths (custom fonts
    // included) instead of the Segoe per-char estimate.
    int barWrapMeasureOverride = -1;
    std::wstring barWrapMeasureSignature;
};

namespace app {

void refreshResults(AppState& app);
std::size_t visibleRowCount(const AppState& app);
const fuzzy::Result* resultAtRow(const AppState& app, std::size_t row);
const index::App* appAtRow(const AppState& app, std::size_t row);
const clipboard::Entry* clipboardEntryAtRow(const AppState& app, std::size_t row);
const index::App* appAtEntry(const AppState& app, std::size_t entryIndex);
const index::App* appAtResult(const AppState& app, std::size_t resultIndex);
std::wstring_view ghostTitle(const AppState& app) noexcept;
void moveSelection(AppState& app, int delta);
void scrollResults(AppState& app, int notches);
// On failure, `failureReason` carries the detailed log text and
// `errorCode` (when given) the Win32/HRESULT code behind it.
bool launchSelected(AppState& app, std::wstring& failureReason,
                    DWORD* errorCode = nullptr);

} // namespace app
} // namespace tapir
