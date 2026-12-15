#include "tray.h"

#include "constants.h"

#include <shellapi.h>

#include <algorithm>
#include <string>
#include <string_view>

namespace tapir::tray {
namespace {

constexpr UINT kTrayIconId = 1;
// AH16: the toggle's label names the setting, and a Show item gives the
// hidden popup a discoverable path from the tray (left click already toggles).
constexpr const wchar_t* kShowLabel = L"Show";
constexpr const wchar_t* kAnimationsLabel = L"Animations";
constexpr const wchar_t* kSettingsLabel = L"Settings";
constexpr const wchar_t* kRefreshIndexLabel = L"Refresh app index";
constexpr const wchar_t* kOpenConfigLabel = L"Open config";
constexpr const wchar_t* kOpenConfigFolderLabel = L"Config folder";
constexpr const wchar_t* kOpenConfigFileLabel = L"config.toml";
constexpr const wchar_t* kOpenLogFileLabel = L"tapir.log";
constexpr const wchar_t* kRestartLabel = L"Restart";
constexpr const wchar_t* kQuitLabel = L"Quit";

HWND g_owner = nullptr;
HMENU g_menu = nullptr;
bool g_animationsChecked = true;

bool appendItem(HMENU menu, Command command, const wchar_t* label, bool checked) {
    UINT flags = MF_STRING;
    if (checked) flags |= MF_CHECKED;
    return AppendMenuW(menu, flags, static_cast<UINT_PTR>(command), label) != 0;
}

void discardMenu() {
    if (g_menu != nullptr) DestroyMenu(g_menu);
    g_menu = nullptr;
}

bool buildMenu() {
    g_menu = CreatePopupMenu();
    if (g_menu == nullptr) return false;

    // The submenu is owned by g_menu once appended; destroy it only before
    // that point (and on any failure path).
    HMENU openConfig = CreatePopupMenu();
    if (openConfig == nullptr) {
        discardMenu();
        return false;
    }
    if (!appendItem(openConfig, Command::OpenConfigFolder, kOpenConfigFolderLabel, false) ||
        !appendItem(openConfig, Command::OpenConfigFile, kOpenConfigFileLabel, false) ||
        !appendItem(openConfig, Command::OpenLogFile, kOpenLogFileLabel, false)) {
        DestroyMenu(openConfig);
        discardMenu();
        return false;
    }
    if (!appendItem(g_menu, Command::Show, kShowLabel, false) ||
        !appendItem(g_menu, Command::Animations, kAnimationsLabel, g_animationsChecked) ||
        !appendItem(g_menu, Command::Settings, kSettingsLabel, false) ||
        !appendItem(g_menu, Command::RefreshIndex, kRefreshIndexLabel, false)) {
        DestroyMenu(openConfig);
        discardMenu();
        return false;
    }
    // Keep the visible order in sync with README.md's tray menu contract.
    if (AppendMenuW(g_menu, MF_POPUP, reinterpret_cast<UINT_PTR>(openConfig),
                    kOpenConfigLabel) == 0) {
        DestroyMenu(openConfig);
        discardMenu();
        return false;
    }
    if (appendItem(g_menu, Command::Restart, kRestartLabel, false) &&
        appendItem(g_menu, Command::Quit, kQuitLabel, false)) {
        return true;
    }
    discardMenu();
    return false;
}

void showMenu() {
    if (g_owner == nullptr || g_menu == nullptr) return;
    SetForegroundWindow(g_owner);
    POINT point{};
    if (!GetCursorPos(&point)) return;
    const UINT chosen = static_cast<UINT>(TrackPopupMenu(
        g_menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, point.x, point.y, 0, g_owner,
        nullptr));
    if (chosen != 0) {
        PostMessageW(g_owner, kCommandMessage, static_cast<WPARAM>(chosen), 0);
    }
    // A menu opened from a notification icon needs a posted message to dismiss
    // when the user clicks outside it.
    PostMessageW(g_owner, WM_NULL, 0, 0);
}

} // namespace

bool create(HWND owner, HICON icon) {
    if (owner == nullptr) return false;
    if (g_owner != nullptr) destroy();
    if (!buildMenu()) return false;

    NOTIFYICONDATAW data{};
    data.cbSize = static_cast<DWORD>(sizeof(data));
    data.hWnd = owner;
    data.uID = kTrayIconId;
    data.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    data.uCallbackMessage = kNotifyMessage;
    data.hIcon = icon;
    wcscpy_s(data.szTip, std::wstring(kAppName).c_str());
    if (!Shell_NotifyIconW(NIM_ADD, &data)) {
        DestroyMenu(g_menu);
        g_menu = nullptr;
        return false;
    }
    g_owner = owner;
    return true;
}

void destroy() {
    if (g_owner != nullptr) {
        NOTIFYICONDATAW data{};
        data.cbSize = static_cast<DWORD>(sizeof(data));
        data.hWnd = g_owner;
        data.uID = kTrayIconId;
        Shell_NotifyIconW(NIM_DELETE, &data);
        g_owner = nullptr;
    }
    if (g_menu != nullptr) {
        DestroyMenu(g_menu);
        g_menu = nullptr;
    }
}

Event handleNotify(WPARAM wParam, LPARAM lParam) {
    if (g_owner == nullptr || wParam != kTrayIconId) return Event::None;
    switch (static_cast<UINT>(lParam)) {
    case WM_LBUTTONUP:
        return Event::LeftClick;
    case WM_RBUTTONUP:
        showMenu();
        return Event::None;
    default:
        return Event::None;
    }
}

void setAnimationsChecked(bool checked) {
    g_animationsChecked = checked;
    if (g_menu != nullptr) {
        CheckMenuItem(g_menu, static_cast<UINT>(Command::Animations),
                      MF_BYCOMMAND | (checked ? MF_CHECKED : MF_UNCHECKED));
    }
}

bool showInfo(std::wstring_view title, std::wstring_view body) {
    if (g_owner == nullptr || body.empty()) return false;

    NOTIFYICONDATAW data{};
    data.cbSize = static_cast<DWORD>(sizeof(data));
    data.hWnd = g_owner;
    data.uID = kTrayIconId;
    data.uFlags = NIF_INFO;
    data.dwInfoFlags = NIIF_INFO | NIIF_NOSOUND;
    data.uTimeout = 10000;
    wcscpy_s(data.szInfoTitle, std::wstring(title).c_str());
    const size_t maxBody = (sizeof(data.szInfo) / sizeof(data.szInfo[0])) - 1;
    std::wstring text(body);
    if (text.size() > maxBody) text.resize(maxBody);
    wcscpy_s(data.szInfo, text.c_str());

    return Shell_NotifyIconW(NIM_MODIFY, &data) != FALSE;
}

bool showFirstRunHint(std::wstring_view hotkey) {
    if (g_owner == nullptr || hotkey.empty()) return false;

    std::wstring body = L"Press ";
    body += hotkey;
    body += L" to open ";
    body += kAppName;
    body += L'.';
    return showInfo(kAppName, body);
}

} // namespace tapir::tray
