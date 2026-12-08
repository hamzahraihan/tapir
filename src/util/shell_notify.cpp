#include "util/shell_notify.h"

#include <shlobj.h>
#include <shlobj_core.h>

#include "diagnostics.h"
#include "util/config_path.h"

namespace tapir::util {

namespace {

// The docs require cEntries == 1 and fRecursive == FALSE for AppsFolder. The
// item-level bits are free and the handler is coarse, so ask for them too.
constexpr LONG kAppsFolderEvents = SHCNE_UPDATEDIR | SHCNE_CREATE |
                                   SHCNE_DELETE | SHCNE_RENAMEITEM |
                                   SHCNE_UPDATEITEM |
                                   SHCNE_ASSOCCHANGED;

constexpr DWORD kAppsFolderSources =
    SHCNRF_ShellLevel | SHCNRF_InterruptLevel | SHCNRF_NewDelivery;

void logLine(const char* text) {
    diagnostics::append(config::logPath(), text);
}

} // namespace

ULONG registerAppsFolderNotifications(HWND window, unsigned int message) noexcept {
    if (window == nullptr) return 0;

    PIDLIST_ABSOLUTE pidl = nullptr;
    if (FAILED(SHGetKnownFolderIDList(FOLDERID_AppsFolder, KF_FLAG_DEFAULT, nullptr,
                                      &pidl)) ||
        pidl == nullptr) {
        logLine("warning: appsfolder notifications unavailable (no pidl)\n");
        return 0;
    }

    SHChangeNotifyEntry entry{};
    entry.pidl = pidl;
    entry.fRecursive = FALSE;

    const ULONG id = SHChangeNotifyRegister(
        window, static_cast<int>(kAppsFolderSources), kAppsFolderEvents, message,
        1, &entry);
    // The shell copies the entry during the call, so the PIDL is ours to free.
    ILFree(pidl);

    if (id == 0) {
        logLine("warning: appsfolder notifications unavailable (refused)\n");
        return 0;
    }
    logLine("appsfolder notifications registered\n");
    return id;
}

void unregisterAppsFolderNotifications(ULONG id) noexcept {
    if (id == 0) return;
    SHChangeNotifyDeregister(id);
}

void acknowledgeAppsFolderChange(WPARAM wParam, LPARAM lParam) noexcept {
    PIDLIST_ABSOLUTE* pidls = nullptr;
    LONG event = 0;
    HANDLE lock = SHChangeNotification_Lock(
        reinterpret_cast<HANDLE>(wParam), static_cast<DWORD>(lParam), &pidls,
        &event);
    // The PIDLs are simple PIDLs and the handler only needs "something changed",
    // so they are neither inspected nor converted with SHGetRealIDL.
    (void)pidls;
    (void)event;
    if (lock != nullptr) SHChangeNotification_Unlock(lock);
}

} // namespace tapir::util
