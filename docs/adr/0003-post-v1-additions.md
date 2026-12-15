# ADR-0003: Post-v1 additions for settings, accessibility, and first run

## Status

Accepted.

## Context

Issues #33 through #38 extended tapir past the original v1 surface. AGENTS.md
section 4.5 said UI Automation was not required for v1, and section 8 listed the
config-directory files. The code review of `3e6f4e3..feaf143` found that the
new behaviour had no decision record, so this ADR records what was added and
why. It also records the small files and demo flags those additions introduced.

## Decision

### 1. The popup exposes a Pane + Edit + List/Menu tree through MSAA/UI Automation

The custom-drawn popup has no child windows, so `src/window.cpp` provides an
`IAccessible` client object through `WM_GETOBJECT`. The popup client is
`ROLE_SYSTEM_PANE` named `tapir`, not `ROLE_SYSTEM_LIST`. Its child `Edit`
(`ROLE_SYSTEM_TEXT`, search box) reports the current query, placeholder help,
keyboard focusability and `Value` pattern (`IValueProvider`, not read-only;
`SetValue` replaces the current query); `Name` remains `Search apps` /
`Search clipboard`, `Value` carries the query, and `HelpText` shows the
placeholder while empty.

Its second child is `List` `Search results` (or `Clipboard history` in
clipboard mode), `ROLE_SYSTEM_LIST`, with each result a one-based simple child
`ROLE_SYSTEM_LISTITEM`; or `Menu` `More actions`, `ROLE_SYSTEM_MENUPOPUP`,
with one-based `ROLE_SYSTEM_MENUITEM` children when the More menu is open.
Never both list and menu are present. List names, result rows, subtitles and
selection shapes are unchanged; menu-item names remain their action labels.
Menu items expose `Invoke` only, not `ExpandCollapse`. Result-set changes
raise reorder plus create/show alongside the existing selection events; the
menu boundary is raised as the native UIA `MenuOpened` / `MenuClosed` events on
the `Menu` element (the MSAA `MENUPOPUPSTART/END` pair was dropped: the bridge
attributed it to the root pane, never the menu); focus returns to `Search`, not
to a result row.

The existing object is grown with `IAccessibleEx` (and
`IRawElementProviderSimple`, reached through `IServiceProvider` for the UIA
bridge); we did not add a second native provider. Stable provider runtime ids
are tagged by node kind and index. The details pane remains custom-drawn and is
not part of the accessible tree. The list reports no list children while the
popup is hidden or the compact list is collapsed.

### 2. Settings can reset fields and describe local state

Settings gains a per-field reset action and a Restore all defaults action. Both
read the canonical defaults in `src/config.h`; no default value is duplicated in
the UI. A read-only footer shows the indexed app count, clipboard entry count,
and the sizes of `config.toml` and `history.dat`. It never displays clipboard
content and does not add a config key.

### 3. The first-run hint is recorded only after it is shown

The one-time tray hint uses a marker file named `first-run-hint.seen`. The hint
is shown first and the marker is written only when the tray accepted the
notification. If the tray is unavailable or the notification fails, the marker
stays absent and the next launch retries instead of silently consuming the hint.

### 4. Demo mode has an explicit expanded-list flag

`--demo-mode=apps-expanded` forces the non-compact list so the capture harness
can photograph the Recent/All apps sections. The existing `--demo-mode=clipboard`
behaves as before. `--demo-first-run` forces the first-run teaching state (the
in-popup tip cycle) for a capture without reading or writing the real
`first-run-hint.seen` marker. The curated demo app launch counts in
`src/index.cpp` and the extra capture stills in `tools/capture.ps1` exist only
for that harness. Demo mode also permits in-memory pinning of clipboard entries
so a capture can show the pin marker; nothing is written to `history.dat`.

## Consequences

- `first-run-hint.seen` is a config-directory file and must be documented
  alongside `config.toml`, `history.dat`, `tapir.log`, `launches.dat`, and
  `index.cache`.
- Linking `oleacc` (MSAA) and `uiautomationcore` (`UiautomationCore.lib`, UIA
  provider helpers and `IAccessibleEx`; CMake `uiautomationcore`) are Windows
  system-library dependencies, not third-party dependencies. No timers or
  polling were added for accessibility events. `UiaReturnRawElementProvider` is
  answered for `WM_GETOBJECT` `UiaRootObjectId` (-25); `OBJID_CLIENT` keeps
  returning `IAccessible` through `LresultFromObject`.
- The accessible tree covers the search field, result list or More menu, and
  result rows or menu items; it does not expose the details pane or Settings.
  Real screen-reader announcements, high-contrast visuals, and per-monitor DPI
  remain manual test targets; the UIA bridge and MSAA properties were verified
  with an independent probe.
- The Recent section orders by persisted launch count. `launches.dat` does not
  store a last-used timestamp, so "recently launched" is represented by
  "launched at least once" plus the count ordering. Adding recency would require
  a data-format change and is left as a follow-up.
- Section boundaries are stored as absolute result indices. Rendering and UIA
  geometry must both offset them by the scroll position; the review pass aligned
  the header loop and `rowScreenRect` to that rule.
