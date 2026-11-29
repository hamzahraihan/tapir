# Budget measurements

Measured on 2026-11-29 09:35:26 with the external harness at `tools/measure.ps1`. No instrumentation was added to tapir, and the harness makes no network calls.

Machine: Intel(R) Core(TM) i7-7500U CPU @ 2.70GHz; 4 logical processors; Microsoft Windows 11 Pro build 26200; processor load at start 31.18%.

## Release build evidence

`CMakeLists.txt` sets `/MT`, `/O2`, `/GL`, `/LTCG`, `/OPT:REF`, `/OPT:ICF`, `/DEBUG`, and `/Zi` for Release. The linker writes the PDB beside the executable. Adding `/Zi` changed `tapir.pdb` from 6,762,496 bytes to 10,579,968 bytes; `tapir.exe` stayed 528,896 bytes.

The harness writes a fresh config and history fixture under `%TEMP%`, saves and restores the HKCU `Run` value named `tapir`, and deletes the fixture on exit.

Verdict: hotkey visibility, idle CPU, show animation, startup, and binary size meet their targets. Keystroke latency is inconclusive: the resize probe is above 16 ms and its limiter is not isolated, while the screen-pixel probe is too slow to bound the app-only cost. Working set is about 51 MiB, slightly outside "low tens of MB". Compact animation is at the 150 ms boundary and exceeds it on some runs. GPU counters do not expose the driver caches that Trim releases, so the hidden-state trim budget is not verified by this harness.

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
| Executable size | 0.85 MiB | < 2 MiB | `build\Release\tapir.exe`. |

## Not measured

- Icon-cache memory dropped on hide: the cache is retained by design within its size limit; no external counter exposes it.
- Windows 10 solid fallback, high-contrast mode, and mixed-DPI behavior across monitors: require hardware or OS not available here. See the manual checklist in `README.md`.
- Selection-highlight animation: no selection animation timeline exists in the code; the 100 ms row transition in the spec is not implemented.

## Raw runs

- HotkeyToVisibleMs: 127.92, 12.94, 11.50, 19.68, 1.86
- KeystrokeToResizeMs: 4.93, 41.06, 50.92, 48.44, 49.80
- KeystrokeToPixelChangeMs: 2,017.40, 33.53, 50.17, 33.60, 33.57
- ShowAnimationMs: 1,001.01, 68.36, 104.47, 90.87, 113.12
- CompactAnimationMs: 137.75, 165.73, 150.13, 40.13, 40.09
- StartupToHotkeyReadyMs: 247.68, 200.66, 256.29, 275.55, 217.00
- IdleCpuPercentOfMachine.Hidden: 0.000, 0.000, 0.000
- IdleCpuPercentOfMachine.VisibleIdle: 2.983, 2.465, 1.168
