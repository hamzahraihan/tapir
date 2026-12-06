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
├─ CMakeLists.txt
├─ AGENTS.md
├─ resources/
│  ├─ app.manifest          # PerMonitorV2 DPI, UTF-8 code page, longPathAware
│  └─ app.rc
├─ src/
│  ├─ main.cpp              # wWinMain, single instance, message loop
│  ├─ app.{h,cpp}           # wiring, modes, state
│  ├─ hotkey.{h,cpp}
│  ├─ window.{h,cpp}        # popup window, show/hide, focus handling, DWM backdrop and corners
│  ├─ gfx.{h,cpp}           # D3D11 device, swap chain, DirectComposition, Trim on hide
│  ├─ render.{h,cpp}        # Direct2D/DirectWrite drawing helpers and screens (from plain data)
│  ├─ anim.{h,cpp}          # easing and animation timeline (pure logic where possible)
│  ├─ input.{h,cpp}         # single-line text field logic (caret, selection, editing)
│  ├─ index.{h,cpp}         # app discovery, refresh, icon cache
│  ├─ fuzzy.{h,cpp}         # scoring, pure functions
│  ├─ clipboard.{h,cpp}     # listener and history; store in util/history_store
│  ├─ config.{h,cpp}        # defaults and parsing; no bundled config file
│  ├─ config_writer.{h,cpp} # in-place patch of config.toml from Settings
│  ├─ tray.{h,cpp}          # tray icon, menu, first-run hint
│  ├─ settings_ui.{h,cpp}   # Settings window (opened from the tray only)
│  ├─ update_check.{h,cpp}  # pure version comparison for the local manifest
│  ├─ constants.h           # app name and version
│  └─ util/                 # string conversion, RAII wrappers, logging,
│                           # config paths, history store, update manifest
└─ tests/                   # fuzzy, input, history, config tests
```

Rules:

- `fuzzy`, `input` (editing logic), history logic, and `config` parsing must be **pure and testable**: no Win32 calls inside them.
- `render` only draws from plain data. It never searches, reads files, or touches the clipboard.
- `anim` easing and timeline math is pure and unit-tested; only the frame timer lives in `window`.
- All Win32/COM calls are confined to `window`, `gfx`, `render`, `hotkey`, `index`, `clipboard`, `tray`, `settings_ui`, `update_check`, `main`, and `util`.

Navigation:

- **UI data flow.** `render::PaletteView` is defined in `src/render.h`, assembled in `window.cpp::draw`, and its theme brushes are created in `render.cpp::recreateBrushes`. Read this when changing any Apps or Clipboard screen.
- **UI verification.** `tapir.exe --demo` with `tools/capture.ps1` captures real-surface screenshots, and README documents the harness. The demo path renders the built-in defaults; `--demo-config=<path>` (`tools/capture.ps1 -DemoConfig`) renders one fixture from `tools/fixtures/` instead. Read this when a change needs visual proof.
- **Support surfaces.** ADR-0004 bounds the tray, Settings and local update manifest; ADR-0002 and ADR-0003 hold the tray command and Settings reset/status details.

## 4. UI specification

**Reference: PowerToys Command Palette.** Match its Fluent-style look and keyboard-first feel: a frosted, rounded popup with a large search box, a list of icon rows, and a command bar at the bottom. The goal is the same polish at a fraction of the weight, with only two modes (Apps and Clipboard).

"Fancy" must come from the Windows compositor and short animations, not from heavy code or assets. If an effect costs idle CPU, GPU, or memory, do not use it.

### 4.1 Layout

```
┌──────────────────────────────────────────────┐
│ [icon]  Search apps...                       │  search row
├──────────────────────────────────────────────┤
│ Top result                                   │  optional section header
│ ▌[ic] Visual Studio Code            App      │  selected row
│   [ic] VS Code Insiders             App      │
│   [ic] Visual Studio 2022           App      │
├──────────────────────────────────────────────┤
│ Apps · Clipboard (Tab)    [Enter] Open  [Ctrl+K] More │  command bar
└──────────────────────────────────────────────┘
```

- **Window:** borderless, topmost, `WS_EX_TOOLWINDOW`, about 680 DIP wide (configurable), horizontally centered on the monitor chosen by config (default: monitor with the cursor), placed in the upper third.
- **Search row:** about 62 DIP tall. Large input text (18 to 20 DIP), muted placeholder (`Search apps...` or `Search clipboard...`), a mode glyph on the left.
- **Rows:** about 48 DIP tall. Icon 32 DIP, title 14 DIP, subtitle 12 DIP in the muted color, no right-aligned type label on result rows (see ADR-0001).
- **Selected row:** rounded rectangle (radius about 6 DIP) filled with the accent color at low alpha, plus a thin accent pill (about 3 DIP wide) on the left edge, like Fluent list selection. **Hover:** a subtler fill of the same shape.
- **Section header (optional):** small muted label: `Best match` / `Other` while a query is active, `Frequent` / `All apps` for an empty Apps query, and `Recent` for clipboard mode.
- **Empty state:** centered muted `No results`.
- **Command bar (footer):** about 40 DIP tall. Left: current mode and the `Tab` hint. Right: the primary action (`Enter  Open` or `Enter  Paste`) and `Ctrl+K  More`. Keys are drawn as small rounded key-cap rectangles. A launch or paste failure shows one short sentence in the free space to the left of those hints (`Could not paste: the previous window went away`) and adds no row, so the bar never changes height; the same event still writes `tapir: <operation> failed - <reason>` to `tapir.log`. The sentence is replaced by the next failure and cleared on the next keystroke, mode switch or hide.
- **Details pane:** a right-hand pane for clipboard mode that shows the full raw text of the selected entry, wraps long lines, and scrolls with the wheel when the pointer is over it. Enable with `details_pane = true` in `[window]`; off by default.
- **Compact mode:** with `compact = true` (default), an empty query shows only the search row, like Spotlight. The window animates open to show results on the first keystroke and collapses when the query is cleared. In clipboard mode the list shows immediately.
- **Icons:** app icons come from the shell (`IShellItemImageFactory`). UI glyphs (search, clipboard, pin) come from the **Segoe Fluent Icons** font, falling back to Segoe MDL2 Assets on Windows 10. **Ship no image assets for UI glyphs.**
- **Typography:** Segoe UI Variable, falling back to Segoe UI. Use DirectWrite text layouts cached per row, and clip long text with an ellipsis. Matched characters in titles are drawn in the accent color and semibold. Show dimmed **ghost text** for the likely completion in the search box.

### 4.2 Backdrop and theme

- On **Windows 11**, enable the DWM backdrop: `DwmSetWindowAttribute` with `DWMWA_SYSTEMBACKDROP_TYPE` set to acrylic for the transient popup, and `DWMWA_WINDOW_CORNER_PREFERENCE` set to round. The compositor draws blur, corners, and shadow, so this costs almost nothing in our process.
- Draw the theme background as a **tint** over the backdrop, with configurable opacity (`backdrop_opacity`).
- On **Windows 10**, if backdrop setup fails, or in **high-contrast mode**, fall back to a solid theme background with the same layout and system colors. Never leave a broken or fully transparent window.
- Config: `backdrop = "acrylic" | "mica" | "none"`.
- Theme colors come only from config: `background`, `foreground`, `accent`, `muted`, `surface`, `selection`. Default theme: `#2b2b2b` base with Catppuccin Mocha text, accent, muted and surface (`#cdd6f4`, `#cba6f7`, `#6c7086`, `#313244`). Never hardcode a color in the renderer.

### 4.3 Rendering architecture

- Direct3D 11 device (hardware, falling back to WARP if unavailable) -> DXGI flip-model swap chain for composition with premultiplied alpha -> Direct2D device context drawing into the swap chain surface -> DirectComposition visual attached to the window (`WS_EX_NOREDIRECTIONBITMAP`).
- Create the device, swap chain, brushes, and text formats **once at startup**. Show and hide the window only.
- **Render on demand only.** No render loop at idle. A frame is drawn when input, data, or an animation changes something.
- When the window is hidden, call `IDXGIDevice3::Trim()` and drop non-essential caches (keep the app icon cache within a size limit) so idle GPU and system memory stay low. Report the measured numbers.
- Use Direct2D effects (blur, glow) only if measured cost is negligible. Prefer the DWM backdrop for any blur.
- Keep drawing helpers small and reusable: rounded card, selection pill, key cap, icon tile, text with ellipsis, animation helper. Build these **before** the screens.

### 4.4 Motion

| Motion | Duration | Notes |
|---|---|---|
| Show | about 120 ms | Fade in plus a slight rise (about 6 DIP), ease-out |
| Selection highlight | about 100 ms | The pill slides between rows, ease-out |
| Compact expand / collapse | about 140 ms | Animate window height |
| Hide | none | Dismiss instantly |

- Animations run on a frame timer **only while active**, then the timer stops.
- Disable all motion when `animations = false` in config, or when Windows has client-area animations off (`SPI_GETCLIENTAREAANIMATION`).
- Nothing animates continuously (no pulsing, no looping gradients).
- The first frame after the hotkey must already contain the full content. Animations must never delay input.

### 4.5 Input and interaction

- Mouse: hover highlight, click to activate, wheel to scroll.
- The popup must be fully usable by keyboard alone.
- Accessibility (UI Automation) is exposed for the result list through the MSAA client object described in ADR-0003. Keep the UI structured as a list of items so names, subtitles, and selection state stay correct. Respect high-contrast mode.

**Keyboard map** (all configurable later, these are the defaults):

| Key | Action |
|---|---|
| Hotkey (default `Ctrl+Space`) | Toggle the popup |
| Type | Filter results |
| Up / Down, Page Up / Page Down | Move selection (Home / End stay with the text field caret) |
| Enter | Launch app, or paste the selected clipboard item |
| Shift+Enter | Clipboard mode: copy only, do not paste |
| Ctrl+K | Open the **More actions** menu for the selected item |
| Tab | Switch between Apps and Clipboard |
| Ctrl+P | Pin or unpin the selected clipboard item |
| Delete | Remove the selected clipboard item |
| Esc | Close the More menu if open, else clear the query if not empty, else hide the popup |
| Focus loss | Hide the popup |

**More actions menu (`Ctrl+K`)**: a small filterable list, fixed and minimal:

- Apps: Open, Run as administrator, Open file location, Copy path
- Clipboard: Paste, Copy only, Pin / Unpin, Delete

Do not add other actions without asking.

### 4.6 Supporting surfaces (ADR-0004)

- **Tray:** left-click toggles the popup; right-click opens a fixed menu: Show/Hide animation, Settings, Refresh app index, Open config (folder / `config.toml` / `tapir.log`), Restart, Quit. No network, elevation or new commands without an ADR.
- **Settings:** opened from the tray only. Edits only `config.toml` keys through `config_writer`, with per-field Reset and Restore all defaults. Version, item counts and file sizes are read-only. No accounts, cloud, hidden keys, manifest editing or "check now" button.
- **Update status:** `update.toml` beside the executable is written by CI/installer and read once when Settings opens. The comparison is pure and offline; a missing or invalid file is a status line, never a dialog. No download, install, service, schedule or polling.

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
- Support **pinned** entries that are exempt from the cap and from clearing.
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
- **Accepted spec deviations.** `docs/adr/0001-design-critique-deviations.md` records the three accepted deviations from the issue #16 spec (usage-first launch boost, 62 DIP search row, no result-row type label). Read it when changing fuzzy scoring, search-row height, or result-row layout.
- **Tray refresh and config-open actions.** `docs/adr/0002-tray-refresh-and-config-open.md` records the issue #31/#32 tray additions (manual index refresh, Open config submenu). Read it when changing tray commands or config-path opening behavior.
- **Post-v1 additions.** `docs/adr/0003-post-v1-additions.md` records the UIA result list, settings reset/status footer, first-run hint marker, and demo/capture flags. Read it when changing accessibility exposure, settings actions, the first-run marker, or demo mode; its accessibility section is superseded by the UIA decision in wayfinder #45.
- **Support surfaces.** `docs/adr/0004-support-surfaces.md` records why the tray, Settings and offline update manifest stay support surfaces rather than a third feature. Read it before adding a tray command, a Settings control or any update-manifest behaviour.

## Agent skills

### Issue tracker

Issues and specs live in GitHub Issues for `hamzahraihan/tapir` (gh CLI). See `docs/agents/issue-tracker.md`.

### Triage labels

The five triage roles use `needs-triage`, `needs-info`, `ready-for-agent`, `ready-for-human`, and `wontfix`. See `docs/agents/triage-labels.md`.

### Domain docs

Single-context: one `GLOSSARY.md` and `docs/adr/` at the repo root. See `docs/agents/domain.md`.
