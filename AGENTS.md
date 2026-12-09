# AGENTS.md: tapir

Instructions for AI coding agents working on **tapir**. Read this whole file before writing code.

The app name is **tapir** (executable `tapir.exe`). Keep the name in one CMake variable (`APP_NAME`, default `tapir`) and in one constants header, so nothing else hardcodes it.

## 1. What we are building

A **Spotlight-style launcher for Windows**, written in **C++**, with exactly two user features:

1. **Fuzzy search** for apps (and nothing else at first).
2. **Clipboard history** with search and paste.

Three **support surfaces** ship alongside them: a tray icon, a Settings window and a local `update.toml` beside the executable. They only configure, refresh, diagnose or report on the two features; they add no feature, account, service, updater or network path. See ADR-0004.

Hard constraints:

- **Windows only** (Windows 10 and 11), for now. No cross-platform abstractions.
- **No bloat.** No telemetry, no accounts, no auto-updater service, no web runtime, no plugin store, no AI features, no network access of any kind. The local `update.toml` read in Settings is a read-only version comparison; it never fetches, installs or schedules anything.
- **Native.** Raw Win32 + Direct3D/Direct2D/DirectWrite + DirectComposition. No Electron, WebView, Qt, or WinUI.
- **Instant.** The popup appears the moment the hotkey is pressed. Search results update on every keystroke with no debounce.
- **Small.** One executable with a statically linked CRT. An optional installer packages it for convenience; the app installs no service, driver or background process.

Non-goals (do not build unless asked): file search, calculator, snippets, window switcher, web search, extensions/plugins, an online updater or background update service, contacts/calendar/mail integration, cloud sync, mobile or other OS support.

## 2. Tech stack

| Concern | Choice |
|---|---|
| Language | C++20, MSVC (Visual Studio Build Tools) |
| Build | CMake (Ninja or MSBuild generator) |
| Windowing | Raw Win32 (`wWinMain`, message loop) |
| Rendering | Direct3D 11 (hardware, WARP fallback) + DXGI flip-model swap chain + Direct2D + DirectWrite, presented through DirectComposition. Render on demand only. |
| Backdrop | DWM system backdrop (acrylic) and rounded corners via `DwmSetWindowAttribute`, with a solid fallback |
| UI glyphs | Segoe Fluent Icons font (Segoe MDL2 Assets fallback), no image assets |
| Hotkey | `RegisterHotKey` on the popup window or a message-only window |
| Clipboard | `AddClipboardFormatListener` (event-driven, never poll) |
| App discovery | Enumerate the shell `AppsFolder` (covers Win32 and UWP apps) plus Start Menu `.lnk` files via `IShellLink` as needed |
| Icons | `IShellItemImageFactory`, loaded lazily for visible rows and cached |
| Config | TOML via `toml++` (header-only) |
| Storage | A single history file in the config dir (see section 8). No database unless measurements prove it is needed. |
| At-rest protection | DPAPI (`CryptProtectData`), no extra dependency |
| Tests | `doctest` (header-only, dev only) |
| CRT | Static (`/MT`, `/MTd` in debug) |

Dependency policy: the only third-party libraries allowed are `toml++` and `doctest`. **Ask before adding anything else.** Prefer the standard library and Windows APIs. Use `wil` or `Microsoft::WRL::ComPtr` for COM and handle RAII only if you decide it is worth it, and ask first.

## 3. Project layout

```
tapir/
├─ CMakeLists.txt          # APP_NAME, source list, tests, `check` target
├─ AGENTS.md
├─ resources/              # app.manifest (PerMonitorV2 DPI, UTF-8, longPathAware), app.rc
├─ src/                    # app code
│  ├─ main.cpp             # wWinMain, single instance, message loop
│  ├─ window.{h,cpp}       # popup window, show/hide, focus handling, DWM backdrop and corners
│  ├─ gfx.{h,cpp}          # D3D11 device, swap chain, DirectComposition, Trim on hide
│  ├─ render.{h,cpp}       # Direct2D/DirectWrite drawing from plain data
│  ├─ fuzzy.{h,cpp}        # scoring, pure functions
│  ├─ constants.h          # app name and version
│  └─ util/                # shared helpers and Win32 wrappers (paths, history store, ...)
├─ tests/                  # doctest suites, one file per module
├─ tools/                  # capture, measure, probe and check scripts
├─ docs/                   # agents/, adr/, research/, superpowers/
├─ third_party/            # toml++, doctest
└─ installer/              # Inno Setup
```

The tree is a map, not an inventory. `src/`, `tests/` and `tools/` change often: list them instead of trusting this diagram for the module set.

Rules:

- `fuzzy`, `input` (editing logic), history logic, and `config` parsing must be **pure and testable**: no Win32 calls inside them.
- `render` only draws from plain data. It never searches, reads files, or touches the clipboard.
- `anim` easing and timeline math is pure and unit-tested; only the frame timer lives in `window`.
- All Win32/COM calls are confined to `window`, `gfx`, `render`, `hotkey`, `index`, `clipboard`, `tray`, `settings_ui`, `update_check`, `main`, and `util`.

Navigation:

- **UI data flow.** `render::PaletteView` is defined in `src/render.h`, assembled in `window.cpp::draw`, and its theme brushes are created in `render.cpp::recreateBrushes`. Read this when changing any Apps or Clipboard screen.
- **UI verification.** `tapir.exe --demo` with `tools/capture.ps1` captures real-surface screenshots, and README documents the harness. The demo path renders the built-in defaults; `--demo-config=<path>` (`tools/capture.ps1 -DemoConfig`) renders one fixture from `tools/fixtures/` instead. Read this when a change needs visual proof.
- **Support surfaces.** ADR-0004 bounds the tray, Settings and local update manifest; ADR-0002 and ADR-0003 hold the tray command and Settings reset/status details.

**Message/timer ownership** (numbers checked against `src/app.h`, `src/tray.h`, `src/window.cpp`; one line per live entry):

- `kIndexReadyMessage` — `WM_APP+1`, `src/app.h`; posted `src/index.cpp`, handled `src/window.cpp`.
- `tray::kNotifyMessage` — `WM_APP+3`, `src/tray.h`; shell tray callback to owner, registered `src/tray.cpp`, handled `src/window.cpp`.
- `tray::kCommandMessage` — `WM_APP+4`, `src/tray.h`; posted `src/tray.cpp`, handled `src/window.cpp`.
- `kStartMenuChangedMessage` — `WM_APP+7`, `src/app.h`; posted `src/main.cpp`, handled `src/window.cpp`.
- `kAppsFolderChangedMessage` — `WM_APP+8`, `src/app.h`; shell notification registered `src/util/shell_notify.cpp` / `src/window.cpp`, posted shell, handled `src/window.cpp`.
- `kIndexRebuildTimerId` — timer id `7`, `src/window.cpp`; armed `scheduleIndexRebuild`, handled `WM_TIMER`, killed `destroy`, all `src/window.cpp`.
- `TaskbarCreated` — dynamic `RegisterWindowMessageW(L"TaskbarCreated")`, `app.taskbarCreatedMessage`, `src/window.cpp`; posted Explorer on restart, handled `src/window.cpp`.
- `kSettingsChangedMessage` — `WM_APP+2`, `src/app.h`; posted `src/main.cpp`, handled `src/window.cpp`.
- `kIconReadyMessage` — `WM_APP+6`, `src/icons.h`; posted `src/index.cpp`, handled `src/window.cpp`.
- `kProbeMenuOpenMessage` / `kProbeMenuCloseMessage` — `WM_APP+41` / `WM_APP+42`, `src/window.cpp`; posted `tools/probe-uia.ps1`, handled `src/window.cpp`, demo-only.

## 4. UI specification

Read docs/ui-spec.md (layout, backdrop, rendering, motion, input, supporting surfaces). It is the visual contract: PowerToys Command Palette polish, two modes only.

## 5. Window and focus behavior (get this right)

- Create the popup window **once** at startup and only show and hide it. Never destroy and recreate it.
- Pre-create all Direct2D and DirectWrite resources at startup.
- On hotkey press, **before showing the popup**, store `GetForegroundWindow()` as the previous window. This is used for pasting.
- `SetForegroundWindow` is restricted by Windows. Verify the popup actually receives keyboard focus in testing, and use a documented workaround if needed (for example, attaching input threads) with a comment explaining why.
- Hide on `WM_ACTIVATE` deactivation and on `Esc`.
- Single instance via a named mutex. A second launch signals the first to show itself, then exits.
- Declare per-monitor v2 DPI awareness in the manifest. Do layout in DIPs and handle `WM_DPICHANGED`.
- Multi-monitor: show on the monitor containing the cursor (or the active window; make it configurable).
- If `RegisterHotKey` fails (key already taken), show a clear message once and let the user pick another key in config. Do not crash.

## 6. Fuzzy search

- Index entries store the display name, a **precomputed lowercase copy**, the launch target, and a launch count.
- Matching is subsequence-based with scoring. Prefer:
  - strong bonus for a match at the start of the string and at word starts (after space, `-`, `_`, `.`, or a camelCase boundary)
  - bonus for consecutive matched characters
  - penalty for gaps between matches and for late first matches
  - exact and prefix matches rank first
  - a usage-first launch boost (`min(300, 30*floor(log2(n+1)))`), so frequently used apps can outrank better raw-string matches (see ADR-0001)
- Case-insensitive by default, smart-case optional. Unicode case folding is owned by `util::CaseFold` (`LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE)` plus an ASCII fast path): each index name and clipboard preview is folded once at build time into its `folded` buffer, and the query is folded once per keystroke into a reused buffer. `fuzzy::Score`/`Rank` take that **pre-folded** query and never fold internally; `fuzzy::FoldInto` delegates to `util::CaseFold`. `Entry::aligned` records whether the fold was 1:1 in code units; when it is not, `matchedCount` is zeroed so highlights never point into the wrong place. Full case folding (`Straße`≠`STRASSE`) is out of scope — the fold is `LCMAP_LOWERCASE` only.
- **Performance target:** under 1 ms for a few thousand entries on a typical laptop. No heap allocation per keystroke in the hot path: reuse buffers and keep the entries in contiguous arrays. The per-keystroke fold is a single `util::CaseFold` call; measured at 0.15 µs/call, so 3,000-entry ranks stay around 0.45 ms with all queries folded once.
- Keep scoring as a pure function with unit tests: ranking examples (`"vsc"` should rank Visual Studio Code above Visual Studio 2022), edge cases (empty query, single character, no match, Unicode names).

**App index**

- Build the index in a background thread at startup, then swap it in atomically. The UI must never block on indexing.
- Sources: shell `AppsFolder` and Start Menu `.lnk` files (user and all-users). Dedupe by target.
- Refresh with `ReadDirectoryChangesW` on the Start Menu folders, with debouncing. A manual rescan option is acceptable.
- Launch with `ShellExecuteEx` (or `IApplicationActivationManager` for UWP). Update and save the launch count.
- Load icons lazily for visible rows only, and cache them. Never load every icon at startup.

## 7. Clipboard history

- Capture with `AddClipboardFormatListener` (`WM_CLIPBOARDUPDATE`). Never poll.
- Start with **text only** (`CF_UNICODETEXT`). Images and files are out of scope for v1.
- Opening the clipboard can fail when another app holds it: retry a few times with a short delay and a timeout, then skip.
- Dedupe consecutive identical entries and move repeated copies to the top. Cap history (default 500 entries) and cap per-entry size (default 1 MB for text, truncated or skipped beyond that).
- Support **pinned** entries that are exempt from the count cap and from clearing, but bounded in total size: the per-entry cap applies to every entry and total pinned bytes may not exceed `max_entries × max_entry_bytes` (ADR-0005).
- Searching clipboard history uses the same fuzzy scorer.
- **Paste flow:** hide the popup, restore focus to the stored previous window, set the clipboard content (marking it so our own listener ignores the update), wait for focus to settle, then send `Ctrl+V` with `SendInput`. Handle failure to restore focus by leaving the item on the clipboard and doing nothing else.
- **Do not capture sensitive copies.** Skip any clipboard update that carries `ExcludeClipboardContentFromMonitorProcessing` or `CanIncludeInClipboardHistory` set to disallow (password managers set these registered formats). Support an ignore-list of process names in config.
- History stays **local**. No network code anywhere in this project.

## 8. Configuration and storage

- Config directory: `%USERPROFILE%\.config\tapir\` (the same convention as the user's other tools; keep the path logic in one function so it is easy to change). Allow a `TAPIR_CONFIG_DIR` environment variable override for testing.
- Files: `config.toml` (settings) and `history.dat` (clipboard history). The config directory also holds `tapir.log`, `launches.dat`, `index.cache`, `first-run-hint.seen` (the one-time tray hint marker), and the transient `history.dat.tmp` / backup `history.dat.bak`. `update.toml` lives beside the executable, is written by CI/installer and is not config. On first run create the folder and a commented default `config.toml` from `src/config.cpp`. **Never overwrite an existing config.**
- Config keys: hotkey, popup monitor, position and width, `compact` (default true), `backdrop` (`acrylic` | `mica` | `none`), `backdrop_opacity`, `animations` (default true), font, theme preset and mode, theme colors, max visible rows, details pane, history size, per-entry size limit, ignore-list, app index sources, `encrypt_history`, `general.version`.
- Hot reload config on change (debounced). Invalid TOML keeps the last good config and logs an error. Missing keys use defaults. Unknown keys are warnings.
- History file: protect with DPAPI by default (`encrypt_history = true`). Write atomically (write to a temp file, then replace) and debounce writes so rapid copying does not thrash the disk. A corrupt or unreadable history file must never crash the app: back it up and start fresh.
- Never store secrets in config. Never log clipboard contents.

## 9. Reference docs

- **Budgets and milestones.** `docs/agents/milestones.md` holds the performance and size budgets and the ordered milestones. Read it when planning scope, sequencing work, or measuring a budget.
- **Workflow and done criteria.** `docs/agents/workflow.md` holds the working rules and the definition of done. Read it when choosing how to work or judging milestone completion.
- **Crash triage.** `docs/agents/crash-triage.md` holds WER ReportArchive and Application Error / Application Hang event-log commands for finding a tapir crash report. Read it when diagnosing a crash or hang.
- **Accepted spec deviations.** `docs/adr/0001-design-critique-deviations.md` records the three accepted deviations from the issue #16 spec (usage-first launch boost, 62 DIP search row, no result-row type label). Read it when changing fuzzy scoring, search-row height, or result-row layout.
- **Tray refresh and config-open actions.** `docs/adr/0002-tray-refresh-and-config-open.md` records the issue #31/#32 tray additions (manual index refresh, Open config submenu). Read it when changing tray commands or config-path opening behavior.
- **Post-v1 additions.** `docs/adr/0003-post-v1-additions.md` records the UIA result list, settings reset/status footer, first-run hint marker, and demo/capture flags. Read it when changing accessibility exposure, settings actions, the first-run marker, or demo mode; its accessibility section is superseded by the UIA decision in wayfinder #45.
- **Support surfaces.** `docs/adr/0004-support-surfaces.md` records why the tray, Settings and offline update manifest stay support surfaces rather than a third feature. Read it before adding a tray command, a Settings control or any update-manifest behaviour.
- **Prior research and design records.** `docs/research/` holds conclusions already dug out for hard questions (backdrop cost and compatibility, Unicode folding, UIA, icon prefetch timings, history format), and `docs/superpowers/` holds dated design specs and implementation plans. Read the matching file before re-investigating a subsystem.

## Agent skills

### Issue tracker

Issues and specs live in GitHub Issues for `hamzahraihan/tapir` (gh CLI). See `docs/agents/issue-tracker.md`.

### Triage labels

The five triage roles use `needs-triage`, `needs-info`, `ready-for-agent`, `ready-for-human`, and `wontfix`. See `docs/agents/triage-labels.md`.

### Domain docs

Single-context: one `GLOSSARY.md` and `docs/adr/` at the repo root. See `docs/agents/domain.md`.
