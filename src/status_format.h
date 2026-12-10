#pragma once

#include "paste_flow.h"

#include <cstddef>
#include <string>
#include <string_view>

namespace tapir::status {

// The visible half of a failure. `paste::failureText` stays the log format
// (`tapir: paste failed - <reason>`); these strings are what the command bar
// shows: one short sentence, the action and the reason, no codes, no paths.
// A failure is never silent: the same event writes the log line and sets the
// status line, and the line clears on the next keystroke, mode switch or hide.
std::wstring_view pasteFailure(paste::Failure failure) noexcept;

// ShellExecuteEx refused, or the launch target went away between index and
// click. Deliberately vague: the reason is in the log as the Win32 error.
std::wstring_view launchFailure() noexcept;

// Past-tense confirmation for a clipboard removal, shown through the same
// status line as the failures above. `deletedEntry` names the removed entry
// by its preview, truncated to one short line, and carries the undo hint
// (a snapshot always exists after one of these); `clearedUnpinned` names how
// many entries a clear-all removed. Empty when nothing was removed.
std::wstring deletedEntry(std::wstring_view preview);
std::wstring clearedUnpinned(std::size_t removed);

// The matching undo confirmations (`Restored …`), same truncation and
// counting as the deletion forms, without the hint. Empty when nothing was
// restored.
std::wstring restoredEntry(std::wstring_view preview);
std::wstring restoredCleared(std::size_t restored);

}  // namespace tapir::status
