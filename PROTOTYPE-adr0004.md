# PROTOTYPE — ADR-0004 / AGENTS.md (throwaway, not main)

> PROTOTYPE. Do not merge. This answers wayfinder #44: what should the spec say
> about the tray, Settings and the offline `update.toml` without opening the
> door to bloat? The artifacts below are deliberately rough so they are easy to
> reject. Branch: `prototype/adr-0004`.

## The proposed answer

**Two features, three support surfaces.** Fuzzy app search and clipboard
history remain the only features. The tray icon, Settings window and local
`update.toml` are *support surfaces*: they configure, refresh, diagnose or
report on those two features. Each surface has a closed inventory and may not
grow a feature, an account, a service, a scheduled task, a plugin surface or a
network path.

The three artifacts:

1. `docs/adr/0004-support-surfaces.md` — draft ADR text (Status: Proposed).
2. `AGENTS.md` — the exact proposed diff in this worktree (`git diff -- AGENTS.md`).
3. The drift checklist at the bottom of this file.

## Why this framing

- The shipped code already has all three surfaces; deleting them to make the
  literal "exactly two features" true would lose useful behaviour, while
  calling them features would legitimate an updater/service later.
- The update manifest is a **build artifact beside the executable**, read only
  when Settings opens, written only by CI/installer. No fetch, no download, no
  timer. That is the line between "update status" and "auto-updater".
- Settings edits only existing `config.toml` keys through `config_writer`; the
  status footer stays read-only. The manifest's `notes` field is parsed but not
  displayed — showing it would be a UI addition needing its own decision.

## Decisions the human must confirm

1. Accept "two features, three support surfaces" as the §1 framing?
2. Accept the tray menu as a **fixed inventory** (new commands need an ADR)?
3. Accept that `update.toml` stays CI-written, read once per Settings open,
   with `notes` parsed but unused (no "check now", no display)?
4. Accept the "nothing to install" rewording to "one executable, optional
   installer, no service/driver/background process"?

## Drift checklist (implementation, not this prototype)

- `AGENTS.md:55-56`: remove `config/config.toml` (no `config/` dir; defaults
  generated at runtime from `src/config.cpp` via `config_file.cpp:21-31`).
- `AGENTS.md:57-71`: layout omits shipped files (`tray`, `settings_ui`,
  `update_check`, `util/update_manifest`, `config_writer`, ...); add the ones
  belonging to the three support surfaces, not an exhaustive inventory.
- `AGENTS.md:79`: Win32/COM confinement list omits `tray`, `settings_ui`,
  `update_check` and `main`.
- `AGENTS.md:20`: "nothing to install" vs shipped `installer/tapir.iss`.
- `AGENTS.md:227-228`: file list omits `history.dat.tmp`/`.bak` and
  `update.toml`; key list omits `general.version`, `theme.preset`,
  `theme.mode`, `window.details_pane`.
- `src/icons.h:21-23`: stale "config parsing is a later milestone" comment;
  `kIconCacheEntries` is now a fixed non-configurable bound.
- `docs/privacy-audit.md:13,35`: linked-library list omits `oleacc`, `psapi`,
  `dxguid`, `windowsapp`; stale `CMakeLists.txt:84` references should be
  `CMakeLists.txt:107-108`. "Updater: Absent" stays true, but the offline
  manifest check deserves a note. `:11`'s "no curl in src/" claim is false for
  the demo-only string at `src/main.cpp:103`.
- ADR-0003 §1 will be rewritten by the accessibility decision (map #39 #45);
  this prototype only cross-references it.
