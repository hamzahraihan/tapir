# Milestones and budgets

## 9. Performance and size budgets

| Metric | Target |
|---|---|
| Hotkey to fully drawn popup | under 50 ms, ideally one frame |
| Keystroke to updated results | under 16 ms |
| Idle CPU | about 0% (no frame loop when nothing changes) |
| Animation | each under about 150 ms, frame timer runs only while animating, smooth at the display refresh rate |
| Hidden state | GPU and cache memory trimmed on hide (`IDXGIDevice3::Trim`, swap chain shrunk to 1x1 and restored on show, text/clipboard derived caches cleared, icon cache partial-evicts to 8), measure and report |
| Idle private memory | private bytes under 15 MiB (report total working set with its image/mapped/private split) |
| Executable size | under about 2 MB |
| Startup to hotkey ready | under 500 ms (index builds in the background) |

If a change risks a budget, measure before and after and report the numbers.

## 10. Milestones (one at a time, in this order)

1. **Skeleton.** CMake project, manifest, `wWinMain`, single instance, hidden popup window toggled by the hotkey.
   *Done when:* the hotkey shows and hides a blank, correctly sized, DPI-aware window instantly, and `Esc` or clicking away hides it.
2. **Rendering foundation and search row.** D3D11 + DXGI swap chain + DirectComposition + Direct2D/DirectWrite, DWM acrylic backdrop and rounded corners with solid fallback (Windows 10 and high-contrast), drawing helpers (rounded card, selection pill, key cap, text with ellipsis), `anim` easing, show animation, theme from defaults, single-line text field (caret, selection, copy/paste, Home/End, Ctrl+arrows, backspace repeat), ghost text.
   *Done when:* the popup appears as a frosted rounded window with the search box fully drawn on the first frame, typing and editing work, idle CPU is about 0%, and the fallback look works when the backdrop is unavailable.
3. **App index, fuzzy search, and the results list.** Background indexing, scorer with tests, result rows (icon, title, subtitle, matched-letter highlight), selection pill with slide animation, hover state, command bar footer, compact mode (search row only until the first keystroke, animated expand and collapse), launching apps.
   *Done when:* typing a few letters finds and launches the right app, the list and command bar match section 4, and scoring tests pass.
4. **Ranking and icons.** Launch counts persisted, boosted ranking, lazy icon loading and cache.
   *Done when:* frequently launched apps rise in results and scrolling does not stutter.
5. **Clipboard history.** Listener, history store, Apps/Clipboard mode switch, search, paste flow, privacy format checks, ignore-list.
   *Done when:* copying in other apps fills history, selecting an item pastes into the previously focused window, and password-manager copies are not stored.
6. **Config, theme, hot reload.** TOML config in the config dir, Catppuccin Mocha default, pin/delete/clear, encrypted history file.
   *Done when:* editing `config.toml` changes behavior without restart and a broken file does not break the app.
7. **Polish.** `Ctrl+K` More actions menu, clipboard details pane refinements, multi-monitor placement, startup-with-Windows option, high-DPI checks, budget measurements, release build size check, README.
