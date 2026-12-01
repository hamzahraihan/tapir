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

### 1. Result rows are exposed through MSAA/UI Automation

The custom-drawn result list has no child windows, so `src/window.cpp` provides
a minimal `IAccessible` client object through `WM_GETOBJECT`. The popup client
is `ROLE_SYSTEM_LIST` and each result is a one-based simple child
`ROLE_SYSTEM_LISTITEM`. Names come from the visible title, descriptions come
from the visible subtitle or relative timestamp, and selection/focus events are
raised only when the selected row actually moves. The list reports zero children
while the popup is hidden, the More menu is open, or the compact list is
collapsed.

Only the result list is exposed. The search box, More menu, and details pane
remain custom-drawn and are not part of the accessible tree.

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
behaves as before. The curated demo app launch counts in `src/index.cpp` and the
extra capture stills in `tools/capture.ps1` exist only for that harness. Demo
mode also permits in-memory pinning of clipboard entries so a capture can show
the pin marker; nothing is written to `history.dat`.

## Consequences

- `first-run-hint.seen` is a config-directory file and must be documented
  alongside `config.toml`, `history.dat`, `tapir.log`, `launches.dat`, and
  `index.cache`.
- Linking `oleacc` is a Windows system-library dependency, not a third-party
  dependency. No timers or polling were added for accessibility events.
- The accessible tree covers result rows only. Real screen-reader announcements,
  high-contrast visuals, and per-monitor DPI remain manual test targets; the UIA
  bridge and MSAA properties were verified with an independent probe.
- The Recent section orders by persisted launch count. `launches.dat` does not
  store a last-used timestamp, so "recently launched" is represented by
  "launched at least once" plus the count ordering. Adding recency would require
  a data-format change and is left as a follow-up.
- Section boundaries are stored as absolute result indices. Rendering and UIA
  geometry must both offset them by the scroll position; the review pass aligned
  the header loop and `rowScreenRect` to that rule.
