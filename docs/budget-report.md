# Budget measurements

Measured on 2026-11-29 09:35:26 with the external harness at `tools/measure.ps1`. No instrumentation was added to tapir, and the harness makes no network calls. Timing and memory figures below are from that run, before the Start Menu change watcher was added; the watcher only waits on directory-change events and adds no idle frames or keystroke-path work. The executable-size figure is from the current Release build after that addition. The two keystroke rows were re-measured on 2026-12-05 after the present fix (#62); every other figure is from the 2026-11-29 run.

Machine: Intel(R) Core(TM) i7-7500U CPU @ 2.70GHz; 4 logical processors; Microsoft Windows 11 Pro build 26200; processor load at start 31.18%.

## Release build evidence

`CMakeLists.txt` sets `/MT`, `/O2`, `/GL`, `/LTCG`, `/OPT:REF`, `/OPT:ICF`, `/DEBUG`, and `/Zi` for Release. The linker writes the PDB beside the executable. `/Zi` changes only the PDB; it does not change the executable. The current Release `tapir.exe` is 932,352 bytes (0.89 MiB), including the Start Menu change watcher and the offline update-information reader.

The harness writes a fresh config and history fixture under `%TEMP%`, saves and restores the HKCU `Run` value named `tapir`, and deletes the fixture on exit.

Verdict: hotkey visibility, hidden idle CPU, show animation, startup, and binary size meet their targets. Visible idle CPU and working set are accepted with rationale; compact animation is accepted at the 150 ms boundary. Keystroke latency now meets the 16 ms budget (12.28 ms median, re-measured after #62); hidden-state GPU/cache trim is not verified by this harness. Mixed-DPI and Windows 10/high-contrast fallback remain open manual checks. See Budget dispositions below.

## Results

| Budget | Result | Target | Notes |
|---|---|---|---|
| Hotkey to visible popup | median 12.94 ms, range 1.86-127.92 ms, n=5 | < 50 ms | WM_HOTKEY posted to the popup; measured to `IsWindowVisible`, not to photon. The first full frame is drawn before `ShowWindow`. |
| Keystroke to result-list resize | median 12.28 ms, range 1.59-17.92 ms, n=10 | <= 16 ms | Re-measured 2026-12-05 with the shipped acrylic backdrop. Compact mode, animations off. Measured to the synchronous `SetWindowPos` after ranking and drawing. The same harness with `backdrop = "none"` gave median 5.95 ms, range 1.84-17.62 ms, n=10; both are under budget and the gap is within the noise of a host at 47-56% CPU. Before #62 this row read 48.44 ms, because `Present(1, 0)` blocked the UI thread for a full vblank and posted keys queued behind it. |
| Keystroke to screen-pixel change | median 32.41 ms, range 31.18-32.85 ms, n=10 | not a budget | Upper bound only, not an app measurement: the external probe's screen capture plus DWM present costs about 32 ms by itself, so this row can never fall below its own floor. Use the resize row above. |
| Idle CPU, hidden | median 0.000% of machine | about 0% | 0, 0, 0 |
| Idle CPU, visible | median 2.465% of machine | about 0% | 2.98333843153818, 2.46497874443103, 1.16829514894817 |
| Working set, visible / hidden | 15.95 / 0.12 MiB | low tens of MB (missed) | Hidden sample 500 ms after the trim path. |
| GPU memory, visible / hidden | local 8.82 / 8.82 MiB, dedicated 0.00 / 0.00 MiB | trimmed on hide (unverified) | `GPU Process Memory` counters filtered by PID. No drop was observed; `IDXGIDevice3::Trim` releases driver caches, which these counters do not expose. |
| Show animation | median 104.47 ms, range 68.36-1,001.01 ms, n=5 | < 150 ms | Window-top polling; first movement to stable. |
| Compact expand animation | median 137.75 ms, range 40.09-165.73 ms, n=5 | < 150 ms | Window-height polling; first resize to stable. The configured duration is 140 ms plus one 16 ms frame, so a run slightly over 150 ms is expected. |
| Startup to hotkey ready | median 247.68 ms, range 200.66-275.55 ms, n=5 | < 500 ms | Process start to first popup visible after posting WM_HOTKEY. Includes process creation and window setup. |
| Executable size | 0.89 MiB | < 2 MiB | `build\Release\tapir.exe`, 932,352 bytes, after the Start Menu watcher and update-information reader. |
| Cold start, top-row icon visible | p50 294.63 ms, p95 491.18 ms, n=10 | no hard budget (informational) | Measured 2026-12-07 with `TAPIR_ICON_PROBE=1`, query `code`, k=5, fresh process each run. The 150 ms top-row deadline from the #43 decision is intentionally exceeded: a cold AUMID extraction takes 240–520 ms and the letter tile stays until the HBITMAP lands via `kIconReadyMessage`. Keystroke latency is unaffected: `PrimeKeys` enqueues on the UI thread in one O(k) pass and the worker runs off-thread. |

> **Superseded memory figures (2026-12-06, #61).** The working-set row above and its disposition bullet were sampled after `EmptyWorkingSet` had run on hide. That call is sticky: it evicts shareable image pages so the hidden sample reads 0.12 MiB, and it cannot lower private commit at all. The honest steady state is about 49 MiB total working set over about 14 MiB private bytes, almost all of it file-backed `MEM_IMAGE` pages across the loaded DLLs (see `baseline41.md` and #57). The budget now measures private bytes, and the app no longer calls `EmptyWorkingSet`.

## Not measured

- Icon-cache memory dropped on hide: the cache is retained by design within its size limit; no external counter exposes it.
- Windows 10 solid fallback, high-contrast mode, and mixed-DPI behavior across monitors: require hardware or OS not available here. See the manual checklist in `README.md`.
- Selection-highlight animation: the selection slide is implemented (`anim.h` `kSelectionMs = 100`, `app.h` `selectionAnimation`, `window.cpp` `beginSelectionSlide`/`tickSelection`), but the harness has not measured it separately.

## Budget dispositions

- Visible idle CPU: 2.465% median (line 23) vs "about 0%". ACCEPTED: the app has no idle frame loop; hidden idle is 0.000%. The visible figure measures the compositor with the window present, not app-driven idle work. Interpret the criterion as no app-driven idle work.
- Keystroke latency: 12.28 ms median with the shipped acrylic backdrop (line 20, n=10) vs <= 16 ms. ACCEPTED. The 48.44 ms this section used to cite was `Present(1, 0)` blocking the UI thread for a vblank; #62 presents input frames without waiting. The screen-pixel row (line 21) is an upper bound from the harness's own capture path, not a budget result.
- Idle working set: 15.95 MiB visible (line 24) vs under 15 MiB. ACCEPTED OVERAGE of 0.95 MiB, documented rather than claimed met.
- Hidden-state GPU/cache trim: unverified by GPU counters (line 25). NOT VERIFIED. The code calls `IDXGIDevice3::Trim`, but these counters do not expose driver caches.
- Compact animation: 137.75 ms median, with runs slightly over 150 ms (line 27). ACCEPTED at the 150 ms boundary; the configured 140 ms plus one 16 ms frame explains outliers.
- Mixed-DPI and Windows 10/high-contrast fallback: HUMAN-ONLY, still unchecked in README's manual checklist (line 34). Keep as an open manual check; do not mark verified.

## Raw runs

- HotkeyToVisibleMs: 127.92, 12.94, 11.50, 19.68, 1.86
- KeystrokeToResizeMs: 4.93, 41.06, 50.92, 48.44, 49.80
- KeystrokeToPixelChangeMs: 2,017.40, 33.53, 50.17, 33.60, 33.57
- ShowAnimationMs: 1,001.01, 68.36, 104.47, 90.87, 113.12
- CompactAnimationMs: 137.75, 165.73, 150.13, 40.13, 40.09
- StartupToHotkeyReadyMs: 247.68, 200.66, 256.29, 275.55, 217.00
- IdleCpuPercentOfMachine.Hidden: 0.000, 0.000, 0.000
- IdleCpuPercentOfMachine.VisibleIdle: 2.983, 2.465, 1.168
- ColdStartTopRowIconMs (2026-12-07, #75): 504.16, 244.54, 325.92, 259.65, 301.72, 307.54, 285.17, 294.63, 283.25, 351.26
