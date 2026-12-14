#pragma once
#include <windows.h>

#include <string_view>

namespace tapir::tray {
enum class Event { None, LeftClick };
enum class Command : WPARAM {
    Animations = 1,
    Settings = 2,
    Restart = 3,
    Quit = 4,
    RefreshIndex = 5,
    OpenConfigFolder = 6,
    OpenConfigFile = 7,
    OpenLogFile = 8,
    Show = 9,
};
inline constexpr UINT kNotifyMessage = WM_APP + 3;   // tray callback -> owner hwnd
inline constexpr UINT kCommandMessage = WM_APP + 4;  // menu command -> owner hwnd
bool create(HWND owner, HICON icon);                 // NIM_ADD, tooltip "tapir"
void destroy();                                       // NIM_DELETE, destroy menu
Event handleNotify(WPARAM wParam, LPARAM lParam);    // called from owner WndProc on kNotifyMessage
void setAnimationsChecked(bool checked);             // updates menu checkmark
// Non-blocking, reason-only first-run hint. No-op if the tray icon is not active.
bool showFirstRunHint(std::wstring_view hotkey);
// Non-blocking info balloon for a user-initiated tray action (no-op when
// the icon is not active). AI11: Refresh index confirms it was received.
bool showInfo(std::wstring_view title, std::wstring_view body);
}
