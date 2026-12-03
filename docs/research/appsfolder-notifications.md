# Which shell change notifications reliably report new `AppsFolder` entries?

Research for wayfinder ticket
[#42](https://github.com/hamzahraihan/tapir/issues/42). Answers what
`SHChangeNotifyRegister` actually delivers for `FOLDERID_AppsFolder`, what it
misses, and the smallest subscription v0.2 can implement.

Status of each claim is tagged:

- **Verified here** — measured on this Windows 11 machine with the throwaway
  probe in `G:\Temp\tmp\opencode\appsnotify\probe.cpp` (raw Win32, no installs,
  no writes outside temp). Numbers are from that machine, one run each.
- **Documented** — Microsoft Learn.
- **Engineering report** — first-party Microsoft or Mozilla source comments,
  not API documentation.
- **Unverified** — plausible but not proven here; test before relying on it.

## TL;DR recommendation

1. **Keep** the existing `ReadDirectoryChangesW` watcher on `FOLDERID_Programs`
   and `FOLDERID_CommonPrograms` (`src/main.cpp:119-123`,
   `src/util/start_menu_watcher.cpp`). It is per-file, kernel-side, survives an
   Explorer restart and needs no shell.
2. **Add one** `SHChangeNotifyRegister` registration on the
   `FOLDERID_AppsFolder` PIDL (`fRecursive = FALSE`, `cEntries = 1`) with:

   ```cpp
   fSources = SHCNRF_ShellLevel | SHCNRF_InterruptLevel | SHCNRF_NewDelivery;
   fEvents  = SHCNE_UPDATEDIR | SHCNE_CREATE | SHCNE_DELETE |
              SHCNE_RENAMEITEM | SHCNE_ASSOCCHANGED;
   wMsg     = WM_APP + 8;   // kAppsFolderChangedMessage
   ```

   Treat every message as "the AppsFolder view is dirty", ignore the PIDLs, and
   run the existing full rebuild. `SHCNE_UPDATEDIR` and `SHCNE_ASSOCCHANGED`
   are the two that matter; the item-level bits are included because the mask
   is free and the handler is coarse.
3. **Debounce the shell-notify path at 750-1000 ms** (existing constant is
   300 ms, `src/index_watch_logic.h:15`). A rebuild costs ~1 s of background
   work, and an install emits a burst of notifications.
4. **Do not** treat shell notifications as the packaging-aware source of truth.
   Microsoft's own launchers learn about packaged installs from
   `PackageCatalog` events, not from `AppsFolder`. Use a bounded, asynchronous
   fallback: refresh when the popup opens and the index is older than a few
   minutes, never blocking the first frame.
5. **Re-register on `TaskbarCreated`**. The registration is brokered by a
   window in the shell process; it dies when Explorer restarts.

## 1. What tapir does today

| Piece | Where | Behaviour |
|---|---|---|
| `ReadDirectoryChangesW` on both Start-menu folders | `src/util/start_menu_watcher.cpp` | Per-file add/remove/rename of `.lnk`, events handed to the UI loop |
| 300 ms rebuild debounce | `src/index_watch_logic.cpp`, `src/window.cpp:1994-2000` | `kStartMenuChangedMessage` restarts `kIndexRebuildTimerId`, then `Index::Refresh` |
| Full rebuild on the worker thread | `src/index.cpp:528-582` | `Refresh` bumps a generation and coalesces; a superseded build is discarded |
| AppsFolder enumeration | `src/index.cpp:153-204` | `SHGetKnownFolderIDList` + `BindToObject` + `EnumObjects`, AUMID read per item |

Nothing subscribes to shell notifications, and the tray icon does not handle
`TaskbarCreated` (grep: no hit in `src/`).

## 2. How `SHChangeNotifyRegister` actually works

Documented facts (MS Learn, links in §9):

- A window is registered per PIDL (`SHChangeNotifyEntry`, `cEntries = 1`).
  The docs say the array "should always be set to one ... or
  `SHChangeNotifyDeregister` will not work properly".
- `SHCNRF_NewDelivery` (0x8000) is the recommended delivery mode: the window
  receives a *posted* message whose `wParam` is a change handle and `lParam` a
  process id, resolved with `SHChangeNotification_Lock` /
  `SHChangeNotification_Unlock`. The old mode passes a raw pointer and needs a
  broker window.
- `SHCNRF_ShellLevel` (0x0002) covers shell-level events (associations, image
  lists); `SHCNRF_InterruptLevel` (0x0001) covers filesystem change
  notifications; `SHCNRF_RecursiveInterrupt` (0x1000) only makes sense with
  `InterruptLevel` and a recursive entry.
- Notifications are *coalesced*: "if a large number of `SHCNE_UPDATEITEM`
  notifications are generated for files in the same folder, they can be joined
  into a single `SHCNE_UPDATEDIR` notification". Never rely on one message per
  item.
- Item PIDLs arriving in notifications are *simple* PIDLs (header comment in
  `ShlObj_core.h` next to `SHChangeNotification_Lock`: use `SHGetRealIDL` to get
  a true PIDL). Ignoring them, as tapir should, avoids that entirely.
- Header comment on the event groups, `ShlObj_core.h`:
  `SHCNE_GLOBALEVENTS 0x0C0581E0L // Events that dont match pidls first`.
  `SHCNE_ASSOCCHANGED` (0x08000000) is in that group, so it is delivered to
  *any* registration that includes the bit, regardless of the folder PIDL.
- `SHCNE_EXTENDED_EVENT` (0x04000000) carries `SHCNEE_MSI_CHANGE` (4) and
  `SHCNEE_MSI_UNINSTALL` (5) — still defined in `ShlObj_core.h`, not documented
  on Learn, historical MSI product-key notifications.

Registration lives in the shell, not in the caller: in the ReactOS
reimplementation `SHChangeNotifyRegister` forwards a `CN_REGISTER` message to a
notification-server window owned by the shell process and keeps the entry in
shared memory (`dll/win32/shell32/changenotify.cpp`). That is why the
registration stops working after an Explorer restart (see §7).

## 3. Does `FOLDERID_AppsFolder` accept registration? Yes

**Verified here.** `SHGetKnownFolderIDList(FOLDERID_AppsFolder, ...)` then
`SHChangeNotifyRegister(hwnd, SHCNRF_ShellLevel|SHCNRF_InterruptLevel|SHCNRF_NewDelivery, mask, msg, 1, &entry)`
returned a non-zero registration id. `SHChangeNotifyDeregister` accepted it.

The same call on `FOLDERID_Programs` with `fRecursive = TRUE` also registered.
A single call with two entries also registered and deregistered in this probe,
but the docs explicitly forbid it; use one call per folder.

`AppsFolder` is a virtual shell namespace backed by Start-menu shortcuts plus
packaged-app registrations, so `ReadDirectoryChangesW` cannot open it — there
is no filesystem path. That is exactly why the existing watcher never covered
it, and why `SHChangeNotifyRegister` is the only in-proc, documented way to
subscribe to it.

## 4. Which events fire, and what they tell you

**Verified here** (probe sent the notifications itself, so this proves routing,
not that Windows raises them in a given scenario):

| Event sent | Reached AppsFolder registration | Reached Programs (recursive) registration | Item info |
|---|---|---|---|
| `SHCNE_ASSOCCHANGED` (global) | yes | yes | neither PIDL set |
| `SHCNE_UPDATEDIR` on the AppsFolder PIDL | yes | no | folder PIDL only |
| `SHCNE_UPDATEITEM` on the AppsFolder PIDL | yes | no | folder PIDL only (the item PIDL was not matched back to the item) |

Behaviour of the real shell, from engineers who implemented this:

- **Mozilla** (`browser/components/shell/nsWindowsShellService.cpp`, comment
  above `PollAppsFolderForShortcut`, lines ~1661-1690): *"`shell:appsfolder` is
  a virtual directory, composed of shortcut files ... `SHChangeNotifyRegister`
  should listen for `SHCNE_UPDATEDIR` on `FOLDERID_AppsFolder`. `SHCNE_CREATE`
  events are not issued for shortcuts added to `FOLDERID_AppsFolder` likely due
  to its virtual nature."* They still chose a bounded poll for a one-shot
  "is it there yet?" check, purely because the event plumbing was judged too
  much code for that call site.
- **Explorer++** ([#106](https://github.com/derceg/explorerplusplus/issues/106)):
  virtual folders "can be monitored", but notifications for them are
  view-dependent — the Recycle Bin produces none unless an Explorer view is
  open on it. Treat any virtual-folder subscription as best-effort.
- **Firefox itself calls** `SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST,
  nullptr, nullptr)` after creating an app shortcut
  (`nsWindowsShellService.cpp:2651`), i.e. third parties deliberately use
  `ASSOCCHANGED` as the "app space changed" broadcast. Installers that register
  file types or protocols do the same (`SHChangeNotify` docs: "A file type
  association has changed ... should also be sent for registered protocols").

What this means for tapir:

- You get a **folder-level dirty flag**, not an item. `SHCNE_UPDATEDIR` on
  `AppsFolder` means "re-enumerate", which the existing full rebuild already
  does. There is nothing to diff from the message.
- Expect **no** `SHCNE_CREATE` for items appearing in the virtual folder, and
  expect the shell to **merge** per-item events into `UPDATEDIR`.
- `SHCNE_ASSOCCHANGED` arrives for any registration masking it, and it is the
  only signal that covers installs that never touch the Start menu but change
  the app/association space (MSI, MSIX with extensions, protocol handlers,
  third-party launchers pinning themselves).

## 5. Packaged (Appx/MSIX) apps: not reliable through the shell

This is the part the ticket really asks about, and the answer is "no, do not
count on it".

**Engineering report, Microsoft.** PowerToys'
[#2729](https://github.com/microsoft/PowerToys/issues/2729) ("investigate
monitoring shell:appsfolder for updates") was resolved with an internal answer:

> - Listening to the package catalog to learn of UWP app install/uninstall
> - `SHChangeNotifyRegister` on the Start menu folders to learn of Win32 app
>   install/uninstall

PowerToys Run and Command Palette both ship exactly that split: a
`PackageRepository` fed by `PackageCatalog.PackageInstalling` /
`PackageUninstalling` / `PackageStatusChanged`
(`src/modules/launcher/Plugins/Microsoft.Plugin.Program/Storage/PackageRepository.cs`,
plus the same file under `src/modules/cmdpal/ext/Microsoft.CmdPal.Ext.Apps/`).
The Win32 half is a filesystem watcher on `Programs`/`CommonPrograms`/`Desktop`,
not a shell notification.

**Documented.** `PackageCatalog.OpenForCurrentUser()` delivers
`PackageInstalling`, `PackageUninstalling`, `PackageUpdating`,
`PackageStatusChanged` "for all packages being installed for the current user"
([PackageCatalog](https://learn.microsoft.com/en-us/uwp/api/windows.applicationmodel.packagecatalog)).
That is the only public, event-driven API for package install state; there is no
Win32 equivalent.

**Unverified.** Whether an MSIX install also raises `SHCNE_UPDATEDIR` on the
AppsFolder PIDL or `SHCNE_ASSOCCHANGED`: plausible (the Start menu repaints
live, `twinui.dll` imports `SHChangeNotify`, and package registration adds
associations), but not proven here and not what Microsoft's launchers rely on.
Test on a real Store install before writing any comment that claims it.

Fallback options, in order of fit for tapir:

1. **Bounded async refresh on show** (recommended for v0.2). On `show`, if the
   last successful build is older than N minutes, call `Index::Refresh` after
   the first frame is drawn. The cached snapshot keeps the popup instant; the
   list updates in place when `kIndexReadyMessage` lands. A rebuild measures
   ~1 s (§6), so N should be minutes, not seconds (suggest 5).
2. **`PackageCatalog` in C++** — correct but costly: WinRT activation
   (`RoGetActivationFactory`), agile event handlers, per-thread WinRT init, or
   C++/WinRT as a new dependency. `AGENTS.md` §2 requires asking before adding
   it. Only worth it if packaged-app latency becomes a complaint.
3. **Watch `%ProgramData%\Microsoft\Windows\AppRepository`** with
   `ReadDirectoryChangesW` — event-driven and cheap, but undocumented
   internals that can change between Windows builds. Rejected for a
   no-bloat product.
4. **Poll on a timer** — rejected: it burns CPU while idle, against the
   "render/work on demand only" rule.

## 6. Cost: events are cheap, rebuilds are not

**Verified here**, 277 apps registered, this machine:

| Operation | Time |
|---|---|
| Register on AppsFolder / Programs | < 1 ms each |
| Receive one notification + `SHChangeNotification_Lock`/`Unlock` | microseconds; posted message |
| Full AppsFolder walk via `IShellFolder::EnumObjects` (~272-277 items) | 0.93-1.8 s (warm runs ~0.95-1.05 s) |
| Same walk via `IShellItem` + `BHID_EnumItems` | ~0.94 s (no faster) |
| Items-only walk, no `IPropertyStore` per item | ~0.93-1.97 s (the per-item AUMID read is not the cost) |
| `BindToObject` alone | ~0 ms — the cost is in `EnumObjects`/`Next` |

So: the message path costs nothing, and every event that is turned into a
rebuild costs about a second of worker-thread shell work (plus the Start-menu
`.lnk` pass and cache write in `BuildSnapshot`). Consequences:

- Coalesce hard. A Store or MSI install emits a burst; without a debounce you
  get several 1 s rebuilds back to back.
- `Index::Refresh` bumps `generation_` on every call and `Publish` discards a
  build whose generation is stale (`src/index.cpp:537-541, 584-601`). A trigger
  that lands mid-build therefore throws the in-flight second away and starts
  over. Gate triggers on "a build is in flight / last publish was < 2 s ago"
  rather than relying on the debounce alone.
- Do not add a "cheap dirty check": counting the folder's items already costs
  the same ~1 s, because the virtual folder resolves lazily during enumeration.

## 7. Coexistence with the Start-menu watcher, and Explorer restarts

- The two mechanisms are complementary: `ReadDirectoryChangesW` gives exact
  per-file `.lnk` adds/removes (instant, kernel-side, survives an Explorer
  restart, no COM), while the shell registration gives "something in the app
  space changed", including packaged apps and association changes.
- Overlap is harmless because both funnel into the same debounced rebuild.
  Duplicate triggers collapse into one timer, and the timer into one build.
- Do **not** register on `Programs`/`CommonPrograms` too unless the extra
  coverage is needed. The AppsFolder subscription already reports those
  shortcuts as `UPDATEDIR`/`ASSOCCHANGED`, and a second registration multiplies
  every `ASSOCCHANGED` delivery (the probe received one copy per registration).
- **Explorer restart:** the registration is brokered by a shell-process window
  (ReactOS `changenotify.cpp`), so it dies with Explorer. Known symptom:
  "`SHChangeNotifyRegister` is registered once ... when explorer.exe restarts,
  app changes stop arriving"
  ([rusty-start #33](https://github.com/jav76/rusty-start/issues/33)). The fix
  is to listen for the `TaskbarCreated` broadcast
  (`RegisterWindowMessage(L"TaskbarCreated")`), `SHChangeNotifyDeregister` the
  stale id, and register again. `twinui.dll` on this machine imports
  `SHChangeNotify`, so the shell itself sends these notifications as well.
- The existing tray icon has the same gap (no `TaskbarCreated` handling), so
  adding the handler fixes two bugs at once.

## 8. Concrete v0.2 shape

```
// app startup, after the popup window exists
kTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
appsNotifyMsg   = WM_APP + 8;           // kAppsFolderChangedMessage
RegisterAppsFolderNotifications();       // see below, keeps a ULONG id

RegisterAppsFolderNotifications():
    pidl = SHGetKnownFolderIDList(FOLDERID_AppsFolder, KF_FLAG_DEFAULT, ...)
    entry = { pidl, FALSE };             // NOT recursive
    id = SHChangeNotifyRegister(hwnd, SHCNRF_ShellLevel | SHCNRF_InterruptLevel
                                      | SHCNRF_NewDelivery,
                                SHCNE_UPDATEDIR | SHCNE_CREATE | SHCNE_DELETE
                                      | SHCNE_RENAMEITEM | SHCNE_ASSOCCHANGED,
                                appsNotifyMsg, 1, &entry);
    if (id == 0) log("warning: appsfolder notifications unavailable");
    ILFree(pidl);                        // the shell copies the entry

WM_APP + 8:
    lock = SHChangeNotification_Lock((HANDLE)wParam, (DWORD)lParam, &pidls, &event);
    if (lock) SHChangeNotification_Unlock(lock);   // PIDLs ignored on purpose
    scheduleIndexRebuild(kAppsFolderDebounceMs);   // 750-1000 ms, one timer

WM_APP + 9 (kTaskbarCreated):
    if (appsNotifyId) SHChangeNotifyDeregister(appsNotifyId);
    RegisterAppsFolderNotifications();
    re-add the tray icon
```

Rules that go with it:

- One timer for both sources; whatever fires first starts it, later triggers
  restart it only while it is under ~2 s of total delay (burst cap).
- Suppress a rebuild while one is running; set a "rebuild again afterwards"
  flag instead of bumping the generation.
- Keep the refresh on the existing worker thread; never touch the shell on the
  UI thread inside the message handler.
- Fallback per §5.1 on show, only when the snapshot is older than N minutes.

## 9. Sources

Primary (Microsoft):

- `SHChangeNotifyRegister` — https://learn.microsoft.com/en-us/windows/win32/api/shlobj_core/nf-shlobj_core-shchangenotifyregister
- `SHChangeNotify` (all `SHCNE_*`, delivery flags) — https://learn.microsoft.com/en-us/windows/win32/api/shlobj_core/nf-shlobj_core-shchangenotify
- `SHChangeNotifyEntry` — https://learn.microsoft.com/en-us/windows/win32/api/shlobj_core/ns-shlobj_core-shchangenotifyentry
- `SHChangeNotification_Lock` — https://learn.microsoft.com/en-us/windows/win32/api/shlobj_core/nf-shlobj_core-shchangenotification_lock
- `PackageCatalog` (events for release/manifest install and removal) — https://learn.microsoft.com/en-us/uwp/api/windows.applicationmodel.packagecatalog
- `PackageCatalog.OpenForCurrentUser` — https://learn.microsoft.com/en-us/uwp/api/windows.applicationmodel.packagecatalog.openforcurrentuser
- Local SDK evidence: `C:\Program Files (x86)\Windows Kits\10\Include\10.0.26100.0\um\ShlObj_core.h`
  (`SHCNRF_*` 0x0001/0x0002/0x1000/0x8000; `SHCNE_UPDATEDIR` 0x00001000;
  `SHCNE_ASSOCCHANGED` 0x08000000; `SHCNE_GLOBALEVENTS 0x0C0581E0L // Events
  that dont match pidls first`; `SHCNEE_MSI_CHANGE/UNINSTALL`; note above
  `SHChangeNotification_Lock` that notification PIDLs are simple PIDLs)

First-party engineering evidence:

- PowerToys #2729, resolution comment — https://github.com/microsoft/PowerToys/issues/2729
- PowerToys Run `PackageRepository` — https://github.com/microsoft/PowerToys/blob/main/src/modules/launcher/Plugins/Microsoft.Plugin.Program/Storage/PackageRepository.cs
- Firefox `nsWindowsShellService.cpp` (AppsFolder is virtual, no `SHCNE_CREATE`, listen for `SHCNE_UPDATEDIR`) — https://searchfox.org/mozilla-central/source/browser/components/shell/nsWindowsShellService.cpp
- ReactOS `SHChangeNotifyRegister` broker implementation — https://github.com/reactos/reactos/blob/master/dll/win32/shell32/changenotify.cpp

Community reports (used only for failure modes, tagged as such):

- Explorer++ #106, virtual-folder notifications are view-dependent — https://github.com/derceg/explorerplusplus/issues/106
- rusty-start #33, registration dies on Explorer restart — https://github.com/jav76/rusty-start/issues/33
- Sheriff `ShellChangeWatcher.cs`, a shipping launcher registering on `shell:AppsFolder` — https://github.com/mustafawiped/Sheriff/blob/main/Sheriff.App/ShellChangeWatcher.cs
- Glint `src/apps.rs`, registers AppsFolder + both Start-menu folders in one place — https://github.com/ZulFath1/Glint/blob/main/src/apps.rs

Probe: `G:\Temp\tmp\opencode\appsnotify\probe.cpp` (temp, not committed).

## 10. New questions this raises

1. Does a real MSIX install emit `SHCNE_UPDATEDIR` on the AppsFolder PIDL or
   `SHCNE_ASSOCCHANGED`? Needs one Store install while a listener runs; if it
   does, the fallback in §5.1 can be pushed out to 30+ minutes.
2. Is a ~1 s AppsFolder walk acceptable for the tray "Refresh index" action
   today, or does it already show feedback lag? (`Refresh(..., feedback=true)`
   only logs.)
3. Should the index cache store an AUMID bitmap/hash so a rebuild can be
   skipped when membership is unchanged? The walk is the cost, so this only
   helps after a walk — not worth it before measuring a real install.
4. Is `SHCNE_ASSOCCHANGED` frequent enough in normal use (theme changes, app
   updates, protocol registration) to cause rebuild churn? Measure a day with
   logging before shipping.
