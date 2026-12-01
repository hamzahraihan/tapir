# ADR-0002: Tray refresh and config-open actions

- **Status:** Accepted
- **Date:** 2026-12-01
- **Origin:** GitHub issues #31 and #32 (both `ready-for-agent`)

## Context

`AGENTS.md` §6 allows a manual app-index rescan but does not list a tray command for it, and `AGENTS.md` has no entry for opening config files from the UI. Issues #31 and #32 asked for both, so the tray menu grew from four items to six plus an "Open config" submenu.

## Decision

| Action | Behavior |
|---|---|
| Refresh app index | Calls the existing `Index::Refresh` background worker and reuses `kIndexReadyMessage` to re-rank results when the rebuild completes. A generation counter prevents an older `Start`/`Restart` build from publishing over a newer refresh. No new thread per click: `Refresh` coalesces into one existing worker. |
| Open config (folder, `config.toml`, `tapir.log`) | Resolves paths only through `util::config` (`TAPIR_CONFIG_DIR` honoured), then uses `ShellExecuteW`. Missing targets produce a reason-only log entry and never open anything. A fresh install creates an empty `tapir.log` so the log item works. If no default handler exists for `.toml`/`.log`, `notepad.exe` (or `explorer.exe` for the folder) is used as a fallback. |

All tray command handling stays inside the `!demoMode` guard in `window.cpp`, so demo mode is unaffected. No network, elevation, or new dependencies are used.

## Consequences

- `README.md` documents the new menu order and the manual checks for refresh and the Open config submenu.
- A failed open is visible only in `tapir.log`; there is no error dialog, per the spec's "reason-only diagnostic" requirement.
- Adding a tray command still touches three places (`tray.h` enum, `tray.cpp::buildMenu`, `window.cpp` command switch); keep the set small.
