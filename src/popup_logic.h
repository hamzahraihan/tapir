#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace tapir::input {
class TextBuffer;
}

namespace tapir::popup {

enum class EnterAction { None, Launch, Paste, CopyOnly };

enum class MoreAction {
  Open, RunAsAdmin, OpenFileLocation, CopyPath,
  Paste, CopyOnly, TogglePin, DeleteItem,
  ClearAllUnpinned, ToggleDetails
};

struct MoreItem {
  MoreAction action;
  std::wstring_view label;
};

// Apps launched through an AppsFolder AUMID (packaged and UWP apps) have no
// file path and cannot be elevated by ShellExecuteEx, so their menu collapses
// to Open: an action that can only fail is not offered. Clipboard mode ignores
// the flag.
std::span<const MoreItem> moreActions(bool appsMode, bool packagedApp) noexcept;
std::size_t filterMoreActions(bool appsMode, bool packagedApp,
                              std::wstring_view query,
                              std::span<MoreItem> out) noexcept;

EnterAction enterAction(bool appsMode, bool shift) noexcept;
// Bar-cap and menu labels that name the pin toggle's resulting action, so
// the state is visible before acting: the cap flips Pin/Unpin with the
// selected entry, and the menu item names what it will do. (Filtering
// still matches the static "Pin / Unpin" label, so both spellings find it.)
std::wstring_view pinCapLabel(bool pinned) noexcept;
std::wstring_view pinMenuLabel(bool pinned) noexcept;
// Menu PageUp/PageDown target: `current + delta` clamped into the item
// range (0 when there are no items), mirroring list paging.
int pageClampedIndex(int current, int delta, std::size_t count) noexcept;
// Bounds text appended to an accessibility HelpText: at most 512
// characters kept, plus a single ellipsis when longer. The full entry
// remains reachable in the details pane; this only caps the announcement.
std::wstring cappedFullText(std::wstring_view text);
// Root accessibility description: a present status sentence wins; in the
// empty state the painted empty label is the description, so assistive
// tech announces it instead of silence.
std::wstring accessibleRootDescription(std::wstring_view status,
                                       std::wstring_view emptyLabel,
                                       bool showEmptyState);
// Menu-open announcement for assistive tech: names the target item (when
// the menu names one) and how many actions are offered.
std::wstring menuTargetAnnouncement(std::wstring_view itemName,
                                    std::size_t actionCount);
// Per-mode query retention across Tab/pill switches: the outgoing mode's
// live query is stored and the incoming mode's retained query becomes
// live (caret lands at the end, as `TextBuffer::assign` leaves it).
struct ModeQueryBuffers {
    std::wstring apps;
    std::wstring clipboard;
};
void retainingModeSwitch(ModeQueryBuffers& buffers, bool toApps,
                         std::wstring& liveQuery);
// Apps-row subtitle in plain words, shown only when the app differs from
// the common desktop case: packaged (Store) apps say so, and Start Menu
// shortcuts (no AUMID) keep their source label; every other app shows no
// subtitle. `packaged` is the AUMID-contains-'!' test, as elsewhere.
std::wstring_view appKindLabel(bool packaged, bool hasAumid,
                               std::wstring_view shortLabel) noexcept;
bool hasVisibleQuery(std::wstring_view query) noexcept;
bool listVisible(bool compact, bool appsMode, std::wstring_view query) noexcept;
bool needsEmptyState(bool visible, std::size_t rowCount) noexcept;
// Gates result-row hit-testing while the More menu or compact-collapsed list is not showing rows.
bool resultRowHitTestAllowed(bool moreMenuOpen, bool listVisible) noexcept;
// Number of result rows the accessibility tree should expose for the current view.
std::size_t accessibleRowCount(bool listVisible, bool moreMenuOpen,
                               std::size_t resultCount) noexcept;
// True when a result index falls inside the scroll window that is drawn on screen.
bool resultRowInViewport(std::size_t resultIndex, std::size_t scrollOffset,
                         std::size_t visibleRows) noexcept;
// True when the selected row has been wheel-scrolled out of the window
// (selection independence is deliberate; callers cue it instead of acting).
bool selectionOffscreen(std::size_t selected, std::size_t scrollOffset,
                        std::size_t visibleRows, std::size_t totalRows) noexcept;
// Undo-cap precedence: a present status sentence always wins the bar's
// middle space over the (transient) undo hint cap.
bool showUndoHint(bool hasSnapshot, bool statusPresent) noexcept;
// One mode pill's hit rect (DIPs, search-row band) and the mode it selects
// (0 = Apps, 1 = Clipboard).
struct ModePillHit {
    float left = 0.0f;
    float width = 0.0f;
    int mode = -1;
};
// Mode whose pill contains the point, or -1. Points outside the pill band
// (top/height) hit nothing.
int modePillAt(float xDip, float yDip, float pillTopDip, float pillHeightDip,
               std::span<const ModePillHit> pills) noexcept;
// Proportional list scroll thumb within a track of `trackHeightDip`: shown
// only when rows overflow (`visibleRows < totalRows`), sized by the visible
// fraction (minimum 8 DIP, as on the details pane) and placed by the clamped
// scroll offset. Offsets/heights are relative to the track top.
struct ScrollThumbGeometry {
    bool show = false;
    float offsetDip = 0.0f;
    float heightDip = 0.0f;
};
ScrollThumbGeometry listScrollThumb(std::size_t totalRows, std::size_t visibleRows,
                                    std::size_t scrollOffset,
                                    float trackHeightDip) noexcept;
// Wheel-scroll offset after `notches`: clamped to the valid range only.
// The selection is not consulted — the view scrolls independently of it.
std::size_t wheelScrollOffset(std::size_t totalRows, std::size_t visibleRows,
                              std::size_t scrollOffset, int notches) noexcept;
// Keyboard-path offset: range-clamped, then adjusted just enough to keep
// `selected` inside the visible window.
std::size_t ensureSelectionVisible(std::size_t selected, std::size_t scrollOffset,
                                   std::size_t visibleRows,
                                   std::size_t totalRows) noexcept;
// `headerHeightDip` is the item-naming header band at the top of the menu
// card (0 when the menu names no item); points inside it hit no action row.
int moreMenuRowAtPoint(float xDip, float yDip, float listWidthDip, std::size_t rowCount,
                       float searchHeightDip, float menuRowHeightDip,
                       float headerHeightDip = 0.0f) noexcept;
// Length of the leading run of rows that were launched before. Empty-query
// ranking puts launched apps first, so the Frequent group - ranked by launch
// count, not by any timestamp - is always a prefix of the rows in display order.
std::size_t frequentRowCount(std::span<const std::uint32_t> launchCounts) noexcept;
// Maps a point inside the result list to the row under it. Section headers are
// drawn inline above each section's first row, so they shift every later row
// down. headerRows holds the row index of each header in ascending order.
int resultRowAtY(float yDip, std::size_t rowCount,
                 std::span<const std::size_t> headerRows, float searchHeightDip,
                 float headerHeightDip, float rowHeightDip) noexcept;
std::wstring_view ghostSuffix(std::wstring_view title, std::wstring_view query) noexcept;
// True while a ghost completion is actually drawn in the search row: a
// non-empty suffix over a non-empty query, a collapsed selection, and the
// caret at the end of the query. Mirrors the renderer's draw condition so
// callers can key transient hints on the ghost being on screen.
bool ghostVisible(std::wstring_view ghost, std::wstring_view query, std::size_t caret,
                  bool selectionCollapsed) noexcept;
bool tryAcceptGhost(input::TextBuffer& text, std::wstring_view completion) noexcept;

// First letter of an app name for the icon fallback tile: leading whitespace is
// skipped, the letter is upper-cased, and an empty name falls back to '?'.
wchar_t letterTileInitial(std::wstring_view name) noexcept;

// Pin marker slot on a clipboard result row, in DIP. The marker shares the
// timestamp's right inset, so the row's right edge stays free of any type label
// (ADR-0001), and `titleRight` is the furthest the title may run before it
// would collide with the marker. A zero `width` means the row is too narrow to
// show the marker without crowding the title.
struct PinMarker {
    float left = 0.0f;
    float width = 0.0f;
    float titleRight = 0.0f;
};

// Right inset shared by every trailing value on a result row: the clipboard
// timestamp and the pin marker both stop here.
inline constexpr float kResultRowRightInsetDip = 16.0f;

PinMarker pinMarkerLayout(float listWidthDip, float titleLeftDip) noexcept;
int interpolateHeight(int fromDip, int toDip, float progress) noexcept;
bool motionAllowed(bool configAnimations, bool clientAreaAnimations) noexcept;

}  // namespace tapir::popup
