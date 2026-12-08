#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace tapir::input {
class TextBuffer;
}

namespace tapir::popup {

enum class EnterAction { None, Launch, Paste, CopyOnly };

enum class MoreAction {
  Open, RunAsAdmin, OpenFileLocation, CopyPath,
  Paste, CopyOnly, TogglePin, DeleteItem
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
int moreMenuRowAtPoint(float xDip, float yDip, float listWidthDip, std::size_t rowCount,
                       float searchHeightDip, float menuRowHeightDip) noexcept;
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
