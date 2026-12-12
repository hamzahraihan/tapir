# 4. UI specification

**Reference: PowerToys Command Palette.** Match its Fluent-style look and keyboard-first feel: a frosted, rounded popup with a large search box, a list of icon rows, and a command bar at the bottom. The goal is the same polish at a fraction of the weight, with only two modes (Apps and Clipboard).

"Fancy" must come from the Windows compositor and short animations, not from heavy code or assets. If an effect costs idle CPU, GPU, or memory, do not use it.

## 4.1 Layout

```
┌──────────────────────────────────────────────┐
│ [icon]  Search apps...        Apps Clipboard [Tab] │  search row
├──────────────────────────────────────────────┤
│ Top result                                   │  optional section header
│ ▌[ic] Visual Studio Code                     │  selected row
│   [ic] VS Code Insiders                      │
│   [ic] Visual Studio 2022                    │
├──────────────────────────────────────────────┤
│ funnel [Del][Ctrl+P][Ctrl+Z] …status… [Enter] Open "…" (offscreen) [Ctrl+K] │  command bar
└──────────────────────────────────────────────┘
```

The diagram shows the populated state; in the empty state the command bar carries only the `Esc` hint, any status sentence, and the `Ctrl+Z Undo` cap while an undo snapshot exists, as described under **Empty state** and **Command bar** below.

- **Window:** borderless, topmost, `WS_EX_TOOLWINDOW`, about 680 DIP wide (configurable, 320 DIP minimum — narrower widths are rejected at config validation and keep the default), horizontally centered on the monitor chosen by config (default: monitor with the cursor), placed in the upper third. Windows text-size scaling multiplies the text tiers and these heights by the same factor — search row 62, result row 48, command bar 40, section header 28, menu row 36, keycap 22, pill 24, pin glyph 20 and empty label 20 DIP, plus the menu gaps, the details footer bands (24/44 DIP, box 18) and the icon tile (32 DIP) — identically at factor 1.
- **Search row:** about 62 DIP tall. Large input text (18 to 20 DIP), muted placeholder (`Search apps...` or `Search clipboard...`), a mode glyph on the left, and the mode pills (`Apps` / `Clipboard`) plus the `Tab` key cap at the right end.
- **Rows:** about 48 DIP tall. Icon tile 32 DIP; the 14 DIP title sits on the title baseline, with no right-aligned type label on result rows (see ADR-0001). Apps rows add an 11pt muted subtitle on a second line only when the app differs from the common desktop case (`Store app` for packaged apps, `Start Menu` for Start Menu shortcuts); clipboard rows are single-line — the preview title with the relative timestamp right-aligned on the same baseline, kind shown by the tile glyph and pinned state by the pin marker. Long clipboard titles tail-ellipsize rather than clipping mid-word against the timestamp (Text/Code: simple prefix + `…`; Link/Path: last-component form); the full text stays available through the details pane and accessibility paths. When rows overflow the visible area, a thin scrollbar thumb at the right edge shows the scroll position. When the selection has been wheel-scrolled offscreen, a small chevron in the right gutter of the nearest visible edge row points toward it.
- **Selected row:** rounded rectangle (radius 8 DIP) filled with the selection color at low (0.10) alpha, plus a thin accent pill (about 3 DIP wide) on the left edge, like Fluent list selection. **Hover (inspect):** a subtler fill of the same shape plus a full accent outline, so the inspected row separates from the selected row by shape, not fill alone.
- **Section header (optional):** small muted label: `Best match` / `Other` while a query is active, `Frequent` / `All apps` for an empty Apps query, and `Recent` for clipboard mode.
- **Empty state:** centered muted label with a recovery hint: `No results — try fewer letters` (Apps with no matches, and Clipboard when a search filters an otherwise non-empty history to nothing), `Nothing copied yet — copy text and it will appear here` (Clipboard with an empty history), and `Loading apps...` while the app index is still building. No section header is shown above the empty label, and the command bar shows no selection-action hints while the list is empty — only the `Esc` recovery hint, any status sentence, and the `Ctrl+Z Undo` cap while an undo snapshot exists.
- **Command bar (footer):** about 40 DIP tall. A funnel glyph (`U+E71C`) at the bar's left marks an active text filter, with the word `filter` always spelled out beside it; it shows while the query is non-empty and results are showing, and is hidden while the More menu is open or the list is in its empty state. Left, by mode: in Apps, a `→ Complete` hint shown only while ghost text is visible in the search row and the list is not in its empty state (Right accepts the completion); in Clipboard, `Del  Delete` and `Ctrl+P  Pin`, plus a `Ctrl+Z  Undo` hint shown only while a deletion undo snapshot exists. The `Ctrl+P` cap reads `Pin` or `Unpin` for the selected entry, and the menu's pin item likewise names the action it will take; the row's pin glyph shows the current state. Right: the primary action (`Enter  Open` or `Enter  Paste`), in Clipboard also `Shift+Enter  Copy`, and `Ctrl+K  Actions`. When the selection has been wheel-scrolled out of view, the primary hint names it: `Enter  Open "…" (offscreen)` (or `Paste "…" (offscreen)`): Enter still acts on the offscreen selection, and the `Shift+Enter  Copy` hint is suppressed while that named label shows; against a status sentence it yields only when the estimated sentence would clip beside it at assembly time (the renderer re-decides with measured widths when drawing, so the two can differ at the margin — W7), never merely for showing. In the empty state the primary slot instead carries `Esc  Clear search` (or `Esc  Close` when the query is already empty). Keys are drawn as small rounded key-cap rectangles. A launch or paste failure shows one short sentence in the free space to the left of the right-side hints (`✕ Could not paste: the previous window went away …`); the same event still writes `tapir: <operation> failed - <reason>` to `tapir.log`. Failure and did-nothing sentences (the `Nothing…` family, `No action matches the filter`, and the unavailable-in-mode notices) carry a `✕` prefix and draw in the accent-derived failure color, so they differ from confirmations by marker and color, not wording alone. The same status line also confirms a clipboard removal in the past tense, naming the entry (`Deleted "…" (Ctrl+Z to undo)`) or the count for a clear-all; the last removal can be undone once with Ctrl+Z in Clipboard mode (session-only, restoring the entry or entries at their original positions, confirmed by a `Restored …` sentence; a new capture or removal replaces the undo snapshot). The `Ctrl+Z  Undo` hint shows while an undo snapshot exists, including alongside a status sentence, with two exceptions: it is suppressed while the More menu is open (that bar carries `Esc  Close` instead), and under bar load its rank-3 yield can hide it unwrapped (Ctrl+Z still works) or flow it to line 2 when wrapped. A new clipboard capture invalidates the snapshot: a status sentence still promising undo is cleared, and an armed clear-all prompt is regenerated at the fresh count (or disarmed when the count reaches zero). Clear-all (Ctrl+Shift+Delete or the menu's Delete all unpinned) is arm-and-confirm: the first invocation only shows the plain prompt `Press Ctrl+Shift+Delete again to delete N unpinned items` (no `✕` — it is neither a failure nor a success); a second invocation with the unpinned count unchanged executes, a changed count re-arms the prompt, and any status-clearing event disarms it. While armed, the clickable confirm cap reads `Delete all (N)` with the same count abbreviation as the prompt, and the prompt's protected floor runs through the count token. Every cap in the bar is clickable over its glyph and label area and runs the same handler as its key (including `Del`, `Ctrl+P`, `Shift+Enter  Copy`, and `→ Complete`); the hand cursor marks clickable caps, the inactive mode pill, result rows, and menu rows. When the caps plus a status sentence overflow one line, caps yield in order — `Pin`, then `Del`, then `Undo`/`Complete` and the secondary right hints — both keys still work, and their hints return when room allows, so the sentence never vanishes while caps draw and its allocation reaches one ellipsis width (below that, at extreme narrow widths, nothing draws rather than a bare `…`). When the caps plus a status sentence still exceed the list width, the bar wraps: the right hints and the status sentence stay anchored on the first line — the post-drop set, since `Shift+Enter` may already have been estimate-dropped at assembly before the wrap decision — yielded left caps flow to the second line, and the window grows by one bar-line height. The height verdict is an assembly-time estimate and the renderer re-decides with measured widths at draw time, so at the margin a false wrap can leave a blank second line inside the grown window or a false fit can clip a one-liner; the estimate is not a wrap guarantee. The primary action is never hidden — at narrow widths it ellipsizes instead — and a status sentence is never allocated below its floor (the `✕` plus first word for failures, plus the remedy tail where the sentence carries one, e.g. `(Ctrl+Z to undo)` or the `— try again` prescription; at extreme narrow widths the drawn text still clamps to the gap beside the primary). The same line also covers the otherwise-silent outcomes: Shift+Enter in Apps, a pin refused at the pinned size limit, confirmed copies and cuts (`Copied …` / `Cut …`), a refused clipboard write, Ctrl+Z with nothing to undo, and an action invoked with nothing selected. The sentence is replaced by the next status sentence and cleared when the query text changes (a character typed into the search or menu-filter field, a Backspace/Delete edit, ghost completion, or a Ctrl+V paste), when Tab switches mode, when Esc clears the search text, or when the popup hides — navigation keys and edits that leave the query unchanged do not clear it, and a sentence set by the edit itself (a cut or copy confirmation) is not cleared by its own query change.
- **Details pane:** a right-hand pane for clipboard mode that shows the full raw text of the selected entry, wraps long lines, and scrolls with the wheel when the pointer is over it. Enable with `details_pane = true` in `[window]`; off by default.
- **Compact mode:** with `compact = true` (default), an empty query shows only the search row, like Spotlight. In that collapsed state the placeholder reads `Search apps... · Tab: clipboard`. The window animates open to show results on the first keystroke and collapses when the query is cleared. In clipboard mode the list shows immediately.
- **Icons:** app icons come from the shell (`IShellItemImageFactory`). UI glyphs (search, clipboard, pin) come from the **Segoe Fluent Icons** font, falling back to Segoe MDL2 Assets on Windows 10. **Ship no image assets for UI glyphs.**
- **Typography:** Segoe UI Variable, falling back to Segoe UI. Use DirectWrite text layouts cached per row, and clip long text with an ellipsis. Matched characters in titles are drawn in the accent color and semibold. Show dimmed **ghost text** for the likely completion in the search box.

## 4.2 Backdrop and theme

- On **Windows 11**, enable the DWM backdrop: `DwmSetWindowAttribute` with `DWMWA_SYSTEMBACKDROP_TYPE` set to acrylic for the transient popup, and `DWMWA_WINDOW_CORNER_PREFERENCE` set to round. The compositor draws blur, corners, and shadow, so this costs almost nothing in our process.
- Draw the theme background as a **tint** over the backdrop, with configurable opacity (`backdrop_opacity`). The 4.6:1 text-contrast correction assumes `backdrop_opacity` at its default 0.95; below that the composited ground shifts toward the unknown backdrop and no ratio is guaranteed.
- On **Windows 10**, if backdrop setup fails, or in **high-contrast mode**, fall back to a solid theme background with the same layout and system colors. Never leave a broken or fully transparent window.
- Config: `backdrop = "acrylic" | "mica" | "none"`.
- Theme colors come only from config: `background`, `foreground`, `accent`, `muted`, `surface`, `selection`. Default theme: `#2b2b2b` base with Catppuccin Mocha text, accent, muted and surface (`#cdd6f4`, `#cba6f7`, `#a6adc8`, `#313244`). Never hardcode a color in the renderer.

## 4.3 Rendering architecture

- Direct3D 11 device (hardware, falling back to WARP if unavailable) -> DXGI flip-model swap chain for composition with premultiplied alpha -> Direct2D device context drawing into the swap chain surface -> DirectComposition visual attached to the window (`WS_EX_NOREDIRECTIONBITMAP`).
- Create the device, swap chain, brushes, and text formats **once at startup**. Show and hide the window only.
- **Render on demand only.** No render loop at idle. A frame is drawn when input, data, or an animation changes something.
- When the window is hidden, call `IDXGIDevice3::Trim()` and drop non-essential caches (keep the app icon cache within a size limit) so idle GPU and system memory stay low. Report the measured numbers.
- Use Direct2D effects (blur, glow) only if measured cost is negligible. Prefer the DWM backdrop for any blur.
- Keep drawing helpers small and reusable: rounded card, selection pill, key cap, icon tile, text with ellipsis, animation helper. Build these **before** the screens.

## 4.4 Motion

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

## 4.5 Input and interaction

- Mouse: hover moves the selection (and the details pane follows it) while the selection is in view; once the selection has been wheel-scrolled out of view, hover only highlights the inspected row and never steals the selection. Click selects and activates the clicked row, right-click opens the More-actions menu for that row, and the wheel scrolls the view. The wheel scrolls the view only and never moves the selection — Enter still acts on the selected row even when it has been scrolled out of view (see §4.1).
- The popup must be fully usable by keyboard alone.
- Accessibility (UI Automation) is exposed for the result list through the MSAA client object described in ADR-0003. Keep the UI structured as a list of items so names, subtitles, and selection state stay correct. Respect high-contrast mode. The primary cap is spoken with its full label even when the drawn label ellipsizes at narrow widths — drawn-ellipsized/spoken-full is intentional and AT-friendlier (W12). Point queries map as follows: search band → Search, result rows → the absolute row, menu rows → the menu item, points inside the menu card but on no row → the Menu container (points outside the card stay on the Root), the details pane → the selected row in both UIA and MSAA (MSAA hit-testing from the Root returns the Results child, whose own hit test maps the pane point to that row), and other in-window points outside every child (command bar included) → the Root. The status sentence is appended to the Search node's HelpText fold as well as carried by the Root description (intentional duplication for pull-model UIA/MSAA clients); no live-region push is implemented, so whether assistive tech announces status changes unprompted still needs a real AT probe.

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
| Delete | Clipboard mode: remove the selected clipboard item (Ctrl+Shift+Delete arms clear-all unpinned: press again at the same count to delete; the menu's Delete all unpinned arms the same way); Apps mode: delete the character after the caret (text editing) |
| Esc | Close the More menu if open, else clear the query if not empty, else hide the popup |
| Focus loss | Hide the popup |

**More actions menu (`Ctrl+K`)**: a small filterable list, fixed and minimal. A muted naming line at the top of the menu (`For <selected item>`, ellipsized to the card width) names the row the actions will act on; it is omitted when nothing is selected. While the menu is open, the search row shows a single `Actions` pill (no mode pills or Tab cap) with the filter text, and a command bar with an `Esc Close` hint stays visible below the card. Enter executes the highlighted action, and the command-bar primary hint names that action while the menu is open; when the filter matches no actions, no primary hint is offered. Pressing Tab while the menu is open closes the menu and switches mode; each mode retains its own query text, restored on switch-back. With no row selected, row-dependent actions are withheld and only history/pane actions remain (in Clipboard: Delete all unpinned, Toggle details).

- Apps: Open, Run as administrator, Open file location, Copy path
- Clipboard: Paste, Copy only, Pin / Unpin, Delete, Delete all unpinned (when unpinned items exist), Toggle details

Do not add other actions without asking.

## 4.6 Supporting surfaces (ADR-0004)

- **Tray:** left-click toggles the popup; right-click opens a fixed menu: Show/Hide animation, Settings, Refresh app index, Open config (folder / `config.toml` / `tapir.log`), Restart, Quit. No network, elevation or new commands without an ADR.
- **Settings:** opened from the tray only. Edits only `config.toml` keys through `config_writer`, with per-field Reset and Restore all defaults. Version, item counts and file sizes are read-only. No accounts, cloud, hidden keys, manifest editing or "check now" button.
- **Update status:** `update.toml` beside the executable is written by CI/installer and read once when Settings opens. The comparison is pure and offline; a missing or invalid file is a status line, never a dialog. No download, install, service, schedule or polling.
