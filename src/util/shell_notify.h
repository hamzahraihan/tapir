#pragma once

#include <windows.h>

namespace tapir::util {

// Registers SHChangeNotifyRegister on the shell:AppsFolder PIDL and returns the
// registration id, or 0 when the shell refused. The PIDL is freed immediately:
// the shell copies the entry. A failure is logged once, here.
ULONG registerAppsFolderNotifications(HWND window, unsigned int message) noexcept;

// Deregisters a registration from registerAppsFolderNotifications. Safe with 0.
void unregisterAppsFolderNotifications(ULONG id) noexcept;

// Drains one NewDelivery notification (wParam = change handle, lParam = process
// id). The event data is ignored on purpose: any change means "re-enumerate".
void acknowledgeAppsFolderChange(WPARAM wParam, LPARAM lParam) noexcept;

} // namespace tapir::util
