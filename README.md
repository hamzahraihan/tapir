<p align="center">
  <img src="assets/tapir-icon.png" alt="tapir" width="100">
</p>

<h1 align="center">tapir</h1>

<p align="center">

[![Latest release](https://img.shields.io/github/v/release/hamzahraihan/tapir)](https://github.com/hamzahraihan/tapir/releases/latest)
![Windows](https://img.shields.io/badge/Windows-10%20and%2011-0078D6?logo=windows&logoColor=white)
![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C?logo=cplusplus&logoColor=white)

</p>


Press `Ctrl+Space`. Find an app or paste from clipboard history. tapir is a Spotlight-style launcher for Windows 10 and 11 with exactly two features: fuzzy app search and searchable clipboard history. It ships as one executable, with an optional installer, no network access, and no telemetry.

<p align="center">
  <img src="assets/hero.gif" alt="tapir filtering apps as you type" width="800">
</p>

## See it

| App search | Acronym search | Clipboard history |
|---|---|---|
| ![tapir app search results](assets/screenshots/apps-code.png) | ![tapir acronym search for chr](assets/screenshots/apps-chr.png) | ![tapir clipboard history](assets/screenshots/clipboard.png) |

The images use `tapir.exe --demo`, a curated, side-effect-free mode for reproducible captures. It does not read your app index, your clipboard history, or your `config.toml`: every shot shows the built-in defaults. Pass `--demo-config=<file>` (or `tools/capture.ps1 -DemoConfig <file>`) to render one fixture instead; `tools/fixtures/capture-mica-light.toml` is the alternate appearance (Nord light, Mica, 760 DIP). `--demo-first-run` forces the cold-open first-run teaching state so a capture can show the tip cycle without touching the real first-run marker.

## Why tapir

- **Instant.** The popup appears on the hotkey and results update on every keystroke with no debounce. Nothing runs at idle.
- **Native.** Win32, Direct3D 11, Direct2D, DirectWrite, and DirectComposition. No Electron, WebView, Qt, or WinUI.
- **Private.** Clipboard history stays local and is encrypted at rest with DPAPI. The app has no network code.
- **Small.** One statically linked executable under 1 MB. The installer is optional.
- **Keyboard-first.** Every action has a key. The mouse is an alternative, not a requirement.

## Get started

### Install

Download the [latest release](https://github.com/hamzahraihan/tapir/releases/latest) and run `tapir-setup.exe`. The installer puts `tapir.exe` in `%LOCALAPPDATA%\Programs\tapir`, adds a Start menu shortcut, and offers an optional desktop shortcut. It never asks for administrator rights.

#### Install with PowerShell

From Windows PowerShell 5.1 or PowerShell 7, paste:

```powershell
irm https://github.com/hamzahraihan/tapir/releases/latest/download/install.ps1 | iex
```

This downloads `install.ps1` from the latest stable release (pinned to that release, not to `main`), verifies the SHA256 digest GitHub publishes for `tapir-setup.exe`, runs it per-user into `%LOCALAPPDATA%\Programs\tapir`, and starts tapir when the installer finishes. To read the script before running it, download it instead — `Invoke-WebRequest https://github.com/hamzahraihan/tapir/releases/latest/download/install.ps1 -OutFile $env:TEMP\install-tapir.ps1` — then run `& $env:TEMP\install-tapir.ps1` with any of: `-Version v0.2.0` (or `nightly`) for a specific release, `-Portable` to copy `tapir.exe` and `update.toml` directly instead of running setup, `-Silent` for a wizard-free setup, `-Destination <path>`, and `-NoLaunch` to skip starting tapir afterwards. The script never touches `%USERPROFILE%\.config\tapir`; tapir creates its config on first launch. tapir itself still makes no network requests — this is a one-time download you invoke, the same as clicking the release link.

You can also download `tapir.exe` from the same release and run it from any folder. Uninstalling removes the executable and shortcuts but keeps the config directory, so settings and history survive a reinstall. To remove tapir completely, close it and delete the executable and its config directory.

### First launch

The popup starts hidden. Press `Ctrl+Space` to show it and press `Ctrl+Space` again to hide it. Clicking away or losing focus also hides it. If another app uses the hotkey, tapir shows a message once and the tray icon still opens the popup; pick another hotkey in Settings. Changing the hotkey to one that is unavailable keeps the previous hotkey active and says so. Startup is off by default. To turn it on, set `start_with_windows = true` in `[general]`. tapir then writes an HKCU `Run` value named `tapir` that points at the executable. Setting the key back to `false` removes the value.

### Update information

Settings shows the installed version and whether a newer version is advertised in `update.toml`, a small manifest placed next to `tapir.exe`. Every release ships `update.toml`, and the installer copies it into the install directory beside the executable. The **Open releases page** button opens the releases page in your default browser.

The check is entirely offline: tapir reads the local manifest and compares its version with the version compiled into the app. tapir itself makes no network requests and never downloads anything. If `update.toml` is missing or invalid, Settings says no update information is available.

## Two features

**Apps** - Type to filter apps from the shell AppsFolder and Start Menu shortcuts. Matching characters are highlighted, frequently launched apps float up, and `Enter` launches the selection. Icons load only for visible rows.

**Clipboard** - Press `Tab` to switch modes. tapir keeps text-only clipboard history, deduplicates consecutive copies, and protects sensitive copies. `Enter` pastes the selected entry into the window you came from. `Shift+Enter` copies it without pasting.

Each mode keeps its own query: switching modes stores the outgoing text and restores the other mode's. In compact mode the list stays hidden until you type, then expands. Clipboard mode shows the list right away.

### Keyboard

| Key | Action |
|---|---|
| `Ctrl+Space` | Show or hide the popup |
| Type | Filter results |
| `Up`, `Down` | Move the selection one row |
| `PageUp`, `PageDown` | Move the selection one page |
| `Enter` | Launch the selected app, or paste the selected clipboard entry |
| `Shift+Enter` | In Clipboard, copy the entry without pasting. In Apps, explains it is unavailable |
| `Ctrl+K` | Open or close the More actions menu for the selected item |
| `Ctrl+P` | Pin or unpin the selected clipboard entry. Apps ignores this key |
| `Delete` | Remove the selected clipboard entry. In Apps, delete forward in the text field |
| `Ctrl+Shift+Delete` | Clear all unpinned clipboard entries (press again at the same count to confirm) |
| `Esc` | Close the More menu, dismiss a status sentence, or hide the popup. The query is kept: after re-showing it is selected, and `Esc` clears it (a second press) before hiding |
| `Home`, `End` | Move the text caret |
| `Ctrl+Left`, `Ctrl+Right` | Move the caret one word |
| `Ctrl+A`, `Ctrl+C`, `Ctrl+X`, `Ctrl+V` | Select all, copy, cut, and paste in the text field |
| Focus loss | Hide the popup |

You can also hover a row to inspect it, click a row once to select and activate it, and use the wheel or drag the scrollbar to scroll.

### More actions

Press `Ctrl+K` to open a filterable menu for the selected item.

- Apps: Open, Run as administrator, Open file location, Copy path.
- Clipboard: Paste, Copy only, Pin or Unpin, Delete.

Set `details_pane = true` in `[window]` to show a pane beside the list in Clipboard mode. The pane shows the full raw text of the selected entry, wraps long lines, and scrolls with the wheel when the pointer is over the pane. It is off by default.

## Configure

tapir reads `%USERPROFILE%\.config\tapir\config.toml`. On first run it creates the directory and a commented default file. It never overwrites an existing config on startup. Set `TAPIR_CONFIG_DIR` to use a different directory.

The tray icon opens a Settings window. Every key can be edited there, and changes are written to `config.toml` when you press OK. The writer patches values in place, so comments and unknown keys survive. The tray menu has Show, an Animations toggle, Settings, Refresh app index, Open config (folder / `config.toml` / `tapir.log`), Restart, and Quit. Left-clicking the tray icon shows or hides the popup.

tapir watches the config directory and applies changes 300 ms after a change. Invalid TOML leaves the last good config in place and writes an error to the log. Missing keys use defaults. Unknown keys produce a warning in the log.

The default file is also the reference for every key and default:

<details>
<summary>Default config.toml</summary>

```toml
	[general]
	version = 1
	hotkey = "Ctrl+Space"
	animations = true
	start_with_windows = false

	[window]
	monitor = "cursor"
	position = "upper-center"
	width = 680
	compact = true
	max_visible_rows = 8
	details_pane = false

	[theme]
	backdrop = "acrylic"
	backdrop_opacity = 0.95
	font = "Segoe UI Variable"
	preset = "catppuccin"
	mode = "dark"
	background = "#2b2b2b"
	foreground = "#cdd6f4"
	accent = "#cba6f7"
	muted = "#a6adc8"
	surface = "#313244"
	selection = "#cba6f7"

	[history]
	max_entries = 500
	max_entry_bytes = 1048576
	ignore_processes = []

	[index]
	sources = ["appsfolder", "startmenu"]

	[privacy]
	encrypt_history = true
```

</details>

A few keys take a fixed set of values:

- `general.hotkey` takes one key from `A` to `Z`, `0` to `9`, `F1` to `F12`, or `space`, with at least one modifier from `Ctrl`, `Alt`, `Shift`, and `Win`. Join the parts with `+`, for example `Ctrl+Alt+F12`. The default `Ctrl+Space` is also the input-method toggle in some apps and IMEs; if it never reaches tapir, pick another combination.
- `window.width` is the width of the result LIST. While the details pane is open the window is wider by the pane (280 DIP, scaled with the text factor), so the pane never squeezes the list below its floor.
- `window.monitor` takes `cursor`, `active`, `primary`, or a 1-based monitor index.
- `window.position` takes `upper-center` or `center`.
- `theme.backdrop` takes `acrylic`, `mica`, or `none`. `acrylic` and `mica` ask DWM for the system material (transient and main-window variants); `none` draws the solid theme background.
- `theme.backdrop_opacity` takes a number from `0.0` to `1.0`. Lower values make the tint thinner so more of the system material shows through.
- `history.max_entry_bytes` is in bytes. `1048576` is 1 MB.
- `index.sources` takes `appsfolder`, `startmenu`, or both.

`theme.preset` takes `nord`, `catppuccin`, `kanagawa`, `material`, or `gruvbox`, and `theme.mode` takes `dark` or `light`. Explicit color keys override the preset, so an existing config with hand-edited colors keeps its appearance.

## Privacy

tapir captures text only, through `CF_UNICODETEXT`. It skips a copy that sets `ExcludeClipboardContentFromMonitorProcessing`. It also skips a copy that sets `CanIncludeInClipboardHistory` unless that format holds a `DWORD` equal to `1`. A present but unreadable value blocks capture; an absent format does not by itself block it. `CanUploadToCloudClipboard` is ignored. A copy that carries no text at all (an image, files) is not saved and says so once per run; blocked copies stay silent. `history.ignore_processes` matches the executable file name of the app that owns the clipboard at capture time.

History is protected with DPAPI by default. tapir writes `history.dat` to a temporary file and replaces it atomically, with writes debounced. A corrupt file is backed up and the app starts with fresh history. The log records reasons only and never contains clipboard text.

All app data lives in the config directory: `config.toml`, `history.dat`, `tapir.log`, `launches.dat`, `index.cache`, and `first-run-hint.seen`. `history.dat.tmp` exists only while a save is in flight, and an unreadable history file is renamed to `history.dat.bak` before the app starts fresh. `launches.dat` holds app keys and launch counts. `index.cache` is a local snapshot of the app list so results are available on the first keystroke; the list is rebuilt in the background and the cache is replaced then. `first-run-hint.seen` records that the one-time hotkey hint was shown; delete it to show the hint again on the next launch. A missing or corrupt cache is ignored. The startup `Run` value is opt in. One file lives outside the config directory: `update.toml` beside `tapir.exe`, written by CI or the installer and read once when Settings opens to show an offline version comparison. Nothing downloads, installs or schedules anything. For the evidence behind these claims, see [the privacy audit](docs/privacy-audit.md).

## Build from source

You need Visual Studio Build Tools with the C++ workload, CMake 3.24 or newer, and MSVC. tapir uses C++20 and a static CRT.

	cmake -S . -B build
	cmake --build build --config Release

The Release configuration enables link-time code generation and writes a separate PDB. The executable is written to `build\Release\tapir.exe`. Measured numbers are in [the budget report](docs/budget-report.md). To repeat them, run `tools/measure.ps1` from PowerShell 7 on Windows after a Release build. The harness uses local performance counters and screen capture only. To regenerate the README images, run `tools/capture.ps1` from PowerShell 7 after a Release build; it uses `ffmpeg` and the curated `--demo` mode. The script passes `--demo-mode=apps-expanded` for the full-list stills; `--demo-mode=clipboard` remains available for clipboard captures. The committed images come from a run without a fixture, so they always show the built-in defaults; add `-DemoConfig tools\fixtures\capture-mica-light.toml` to prove a different theme and backdrop render through the same harness without touching your own config. An unreadable or invalid fixture stops the run with exit code 2 instead of quietly capturing the defaults. To check that the committed images still match a fresh capture, run `tools/verify-assets.ps1` after a Release build: it captures to a temp directory and compares the three screenshots with a 1% pixel tolerance.

Build and run the tests with:

	cmake --build build --config Debug --target tapir_tests
	build\Debug\tapir_tests.exe

To build the optional installer, install Inno Setup 6 and run `ISCC.exe installer\tapir.iss`. The setup executable is written to `installer\Output\tapir-setup.exe`.

## Release

Stable releases are tag-driven. Bump `kAppVersion` in `src/constants.h`, commit it, then push a tag such as `v0.1.2`. The tag without the leading `v` becomes the installer version and the version written into `update.toml`. You can also run the `CI and Release` workflow manually with an existing tag.

Nightly releases are built from every push to `main` by the `Nightly` workflow, or manually from `main`. It publishes the same files on a `nightly` release whose tag is moved to the newest commit. Nightlies are marked as prereleases, so GitHub's `releases/latest` link, the README badge, and the stable `update.toml` keep pointing at the last stable release. Their own `update.toml` links to the `nightly` release page instead.

Both workflows build Release, run the tests, compile the installer, and publish `tapir-setup.exe`, `tapir.exe`, `update.toml`, and `install.ps1` (the PowerShell installer script above).

## Manual checks

Two areas still need a person at a real desktop: mixed-DPI behavior across monitors with different scaling, and the solid fallback on Windows 10 and in high-contrast mode. Automated tests do not cover either.

- [ ] Mixed-DPI behavior across monitors with different scaling
- [ ] Solid fallback on Windows 10 and in high-contrast mode
- [ ] Tray icon, Settings tabs, hotkey recording, and config reload
- [ ] History encryption toggle and restart
- [ ] Restart and Quit from the tray menu

<details>
<summary>Tray and settings checklist</summary>

1. Press the hotkey to show the popup, then left-click the tray icon to hide it; left-click again to show it.
2. Right-click the tray icon. The menu has Show, Animations, Settings, Refresh app index, Open config (submenu: Config folder, config.toml, tapir.log), Restart, Quit. Toggle Animations, confirm its checkmark follows, then edit `general.animations` in `config.toml` by hand and confirm the checkmark follows the reload. Choose Show with the popup hidden and confirm it appears; choose Refresh app index and confirm results still update without a restart.
3. Open Settings from the tray. Check all five tabs, edit a value and a hotkey with Record, press Cancel and confirm nothing changed, then press OK and confirm the value persists after a restart. Check that comments and unknown keys remain in `config.toml`.
4. Flip `privacy.encrypt_history` in Settings with an existing `history.dat`, confirm `history.dat.bak` appears and history still works after restart.
5. Choose Restart from the tray menu and confirm the popup and tray icon come back. Choose Quit and confirm the process exits and the tray icon disappears.

</details>
