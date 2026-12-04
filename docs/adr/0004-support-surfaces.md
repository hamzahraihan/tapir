# ADR-0004: Tray, Settings and the local update manifest are support surfaces

- **Status:** Proposed (prototype for wayfinder #44; not accepted yet)
- **Date:** 2026-12-04
- **Origin:** Wayfinder map #39, ticket #44

## Context

`AGENTS.md` says tapir has "exactly two features" and "no bloat", but the
shipped app also has a tray icon, a custom Settings window and a local
`update.toml` beside the executable. ADR-0002 covers the tray refresh and
config-open actions, ADR-0003 covers Settings reset/status, and README documents
all three, but the spec never says what these surfaces are allowed to become. A
reader could conclude either that a third feature slipped in, or that an update
manifest implies an updater. This ADR records the boundary.

## Decision

The two user features remain fuzzy app search and clipboard history. The tray
icon, Settings window and local update manifest are **support surfaces**: they
exist only to configure, refresh, diagnose or report on those two features.
They are not a third feature and may not grow into one.

- **Tray.** The menu inventory is fixed: left-click toggles the popup;
  right-click offers Show/Hide animation (writes `general.animations`),
  Settings, Refresh app index, Open config (folder / `config.toml` /
  `tapir.log`), Restart and Quit, plus the one-time hint balloon. Tray commands
  may only call existing app operations and write existing `config.toml` keys.
  Adding a command requires an ADR, not a tray-only change.

- **Settings.** Opened from the tray only. It edits the existing `config.toml`
  keys through `config_writer`; each field has a Reset, Restore all defaults is
  available, and the version, item counts and file sizes are read-only. No
  account, cloud, telemetry, log viewer, hidden key, update-manifest editor or
  "check now" button. Changing `encrypt_history` may back up and convert
  `history.dat`; that is the only data-file write this surface performs.

- **Local update manifest.** `update.toml` sits beside the executable and is
  written by CI/installer, never by the app. The app reads it once per Settings
  open, parses the `[update]` fields (`version`, `url`, `notes`) and compares
  `version` against `kAppVersion` with a pure function. Nothing is downloaded,
  installed, scheduled or polled. `notes` is parsed but not displayed: showing
  it would be a UI addition requiring its own decision. The releases link opens
  in the user's browser through `ShellExecuteW` after an explicit click. There
  is no network code in the process.

Rejected alternatives: deleting the surfaces to restore the literal "exactly
two features" wording (they are shipped and useful), and treating them as
features (which would legitimate accounts, an updater service and plugin-like
settings).

## Consequences

- `AGENTS.md` §1 now says "two features, three support surfaces"; §3 lists the
  shipped support-surface files, §4.6 names the surfaces, and §8 separates
  config-directory files from the manifest beside the executable.
- ADR-0002 and ADR-0003 remain in force; this ADR bounds the surfaces they
  describe. ADR-0003 §1 is rewritten separately by the accessibility decision
  (map #39, ticket #45).
- The CI-generated manifest is a build artifact, not config. A missing or
  invalid manifest is a status line, never an error dialog.
- A future network, updater, account or plugin proposal is out of scope until
  this ADR is superseded.
