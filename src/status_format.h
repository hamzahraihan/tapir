#pragma once

#include "paste_flow.h"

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

}  // namespace tapir::status
