#pragma once

#include <cstddef>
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

std::span<const MoreItem> moreActions(bool appsMode) noexcept;
std::size_t filterMoreActions(bool appsMode, std::wstring_view query,
                              std::span<MoreItem> out) noexcept;

EnterAction enterAction(bool appsMode, bool shift) noexcept;
bool hasVisibleQuery(std::wstring_view query) noexcept;
bool listVisible(bool compact, bool appsMode, std::wstring_view query) noexcept;
bool needsEmptyState(bool visible, std::size_t rowCount) noexcept;
// Gates result-row hit-testing while the More menu or compact-collapsed list is not showing rows.
bool resultRowHitTestAllowed(bool moreMenuOpen, bool listVisible) noexcept;
int moreMenuRowAtPoint(float xDip, float yDip, float listWidthDip, std::size_t rowCount,
                       float searchHeightDip, float menuRowHeightDip) noexcept;
std::wstring_view ghostSuffix(std::wstring_view title, std::wstring_view query) noexcept;
bool tryAcceptGhost(input::TextBuffer& text, std::wstring_view completion) noexcept;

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
