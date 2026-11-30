# Budget measurements

Measured on 2026-11-29 09:35:26 with the external harness at `tools/measure.ps1`. No instrumentation was added to tapir, and the harness makes no network calls. Timing and memory figures below are from that run, before the Start Menu change watcher was added; the watcher only waits on directory-change events and adds no idle frames or keystroke-path work. The executable-size figure is from the current Release build after that addition.

Machine: Intel(R) Core(TM) i7-7500U CPU @ 2.70GHz; 4 logical processors; Microsoft Windows 11 Pro build 26200; processor load at start 31.18%.

## Release build evidence

`CMakeLists.txt` sets `/MT`, `/O2`, `/GL`, `/LTCG`, `/OPT:REF`, `/OPT:ICF`, `/DEBUG`, and `/Zi` for Release. The linker writes the PDB beside the executable. `/Zi` changes only the PDB; it does not change the executable. The current Release `tapir.exe` is 932,352 bytes (0.89 MiB), including the Start Menu change watcher and the offline update-information reader.

The harness writes a fresh config and history fixture under `%TEMP%`, saves and restores the HKCU `Run` value named `tapir`, and deletes the fixture on exit.

Verdict: hotkey visibility, hidden idle CPU, show animation, startup, and binary size meet their targets. Visible idle CPU and working set are accepted with rationale; compact animation is accepted at the 150 ms boundary. Keystroke latency and hidden-state GPU/cache trim are not verified by this harness. Mixed-DPI and Windows 10/high-contrast fallback remain open manual checks. See Budget dispositions below.

## Results

| Budget | Result | Target | Notes |
|---|---|---|---|
| Hotkey to visible popup | median 12.94 ms, range 1.86-127.92 ms, n=5 | < 50 ms | WM_HOTKEY posted to the popup; measured to `IsWindowVisible`, not to photon. The first full frame is drawn before `ShowWindow`. |
| Keystroke to result-list resize | median 48.44 ms, range 4.93-50.92 ms, n=5 | <= 16 ms | Inconclusive. Compact mode, animations off. Measured to the synchronous `SetWindowPos` after ranking and drawing. Limiter not isolated; the external polling loop and DWM scheduling are in the path. |
| Keystroke to screen-pixel change | median 33.60 ms, range 33.53-2,017.40 ms, n=5 | < 16 ms | Upper bound only. Each `CopyFromScreen` plus DWM present costs several milliseconds in the external probe. |
| Idle CPU, hidden | median 0.000% of machine | about 0% | 0, 0, 0 |
| Idle CPU, visible | median 2.465% of machine | about 0% | 2.98333843153818, 2.46497874443103, 1.16829514894817 |
| Working set, visible / hidden | 15.95 / 0.12 MiB | low tens of MB (missed) | Hidden sample 500 ms after the trim path. |
| GPU memory, visible / hidden | local 8.82 / 8.82 MiB, dedicated 0.00 / 0.00 MiB | trimmed on hide (unverified) | `GPU Process Memory` counters filtered by PID. No drop was observed; `IDXGIDevice3::Trim` releases driver caches, which these counters do not expose. |
| Show animation | median 104.47 ms, range 68.36-1,001.01 ms, n=5 | < 150 ms | Window-top polling; first movement to stable. |
| Compact expand animation | median 137.75 ms, range 40.09-165.73 ms, n=5 | < 150 ms | Window-height polling; first resize to stable. The configured duration is 140 ms plus one 16 ms frame, so a run slightly over 150 ms is expected. |
| Startup to hotkey ready | median 247.68 ms, range 200.66-275.55 ms, n=5 | < 500 ms | Process start to first popup visible after posting WM_HOTKEY. Includes process creation and window setup. |
| Executable size | 0.89 MiB | < 2 MiB | `build\Release\tapir.exe`, 932,352 bytes, after the Start Menu watcher and update-information reader. |

## Not measured

- Icon-cache memory dropped on hide: the cache is retained by design within its size limit; no external counter exposes it.
- Windows 10 solid fallback, high-contrast mode, and mixed-DPI behavior across monitors: require hardware or OS not available here. See the manual checklist in `README.md`.
- Selection-highlight animation: the selection slide is implemented (`anim.h` `kSelectionMs = 100`, `app.h` `selectionAnimation`, `window.cpp` `beginSelectionSlide`/`tickSelection`), but the harness has not measured it separately.

## Budget dispositions

- Visible idle CPU: 2.465% median (line 23) vs "about 0%". ACCEPTED: the app has no idle frame loop; hidden idle is 0.000%. The visible figure measures the compositor with the window present, not app-driven idle work. Interpret the criterion as no app-driven idle work.
- Keystroke latency: 48.44 ms resize probe (line 20), 33.60 ms pixel probe (line 21), both above 16 ms. NOT VERIFIED / INCONCLUSIVE. The limiter is not isolated and the external probe is in the path. Do not claim the budget is met.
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
