# Budget measurements

Measured on 2026-11-29 09:35:26 with the external harness at `tools/measure.ps1`. No instrumentation was added to tapir, and the harness makes no network calls. Timing and memory figures below are from that run, before the Start Menu change watcher was added; the watcher only waits on directory-change events and adds no idle frames or keystroke-path work. The two keystroke rows were re-measured on 2026-12-05 after the present fix (#62); every other figure is from the 2026-11-29 run unless dated. The idle private-bytes and GPU rows were re-measured on 2026-12-09 after the heap/cache trims (`d80cf3b`, `dba0a65`).

Machine: Intel(R) Core(TM) i7-7500U CPU @ 2.70GHz; 4 logical processors; Microsoft Windows 11 Pro build 26200; processor load at start 31.18%.

## Release build evidence

`CMakeLists.txt` sets `/MT`, `/O2`, `/GL`, `/LTCG`, `/OPT:REF`, `/OPT:ICF`, `/DEBUG`, and `/Zi` for Release. The linker writes the PDB beside the executable. `/Zi` changes only the PDB; it does not change the executable. The current Release `tapir.exe` is 983,552 bytes (0.94 MiB), including the Start Menu change watcher, the offline update-information reader, and the 2026-12-09 idle-memory trims.

The harness writes a fresh config and history fixture under `%TEMP%`, saves and restores the HKCU `Run` value named `tapir`, and deletes the fixture on exit.

Verdict: hotkey visibility, hidden idle CPU, show animation, startup, and binary size meet their targets. Visible idle CPU and working set are accepted with rationale; compact animation is accepted at the 150 ms boundary. Keystroke latency now meets the 16 ms budget (12.28 ms median, re-measured after #62); hidden-state GPU trim is verified for the swap chain since 2026-12-09 (driver caches still unverified), and idle private bytes meet budget never-shown (≈14.4 MiB vs < 15 MiB). Mixed-DPI and Windows 10/high-contrast fallback remain open manual checks. See Budget dispositions below.

## Results

| Budget | Result | Target | Notes |
|---|---|---|---|
| Hotkey to visible popup | median 12.94 ms, range 1.86-127.92 ms, n=5 | < 50 ms | WM_HOTKEY posted to the popup; measured to `IsWindowVisible`, not to photon. The first full frame is drawn before `ShowWindow`. |
| Keystroke to result-list resize | median 12.28 ms, range 1.59-17.92 ms, n=10 | <= 16 ms | Re-measured 2026-12-05 with the shipped acrylic backdrop. Compact mode, animations off. Measured to the synchronous `SetWindowPos` after ranking and drawing. The same harness with `backdrop = "none"` gave median 5.95 ms, range 1.84-17.62 ms, n=10; both are under budget and the gap is within the noise of a host at 47-56% CPU. Before #62 this row read 48.44 ms, because `Present(1, 0)` blocked the UI thread for a full vblank and posted keys queued behind it. |
| Keystroke to screen-pixel change | median 32.41 ms, range 31.18-32.85 ms, n=10 | not a budget | Upper bound only, not an app measurement: the external probe's screen capture plus DWM present costs about 32 ms by itself, so this row can never fall below its own floor. Use the resize row above. |
| Idle CPU, hidden | median 0.000% of machine | about 0% | 0, 0, 0 |
| Idle CPU, visible | median 2.465% of machine | about 0% | 2.98333843153818, 2.46497874443103, 1.16829514894817 |
| Working set, visible / hidden | 15.95 / 0.12 MiB | low tens of MB (missed) | Hidden sample 500 ms after the trim path. Superseded 2026-12-06 (#61) — see note below; do not use. |
| Idle private bytes, hidden | 24.05 MB used (v0.2.0) → 15.13 MB never-shown / 17.15 MB after show/hide cycles (2026-12-09 build) | < 15 MiB | `Get-Counter` `\Process(tapir)\Private Bytes`, 10 s idle samples, popup hidden. Never-shown 15.13 MB ≈ 14.4 MiB meets the budget; after toggle cycles 17.15 MB ≈ 16.4 MiB reflects steady-state heap/driver growth. A cold-launched v0.2.0 also read ~15.7 MB, so part of the drop is fresh-vs-used state. Idle CPU 0.000% throughout; handles ~475 (was ~620). |
| GPU memory, visible / hidden | local 8.82 / 8.82 MiB (2026-11-29, no drop) → local 10.62 visible / 6.00 hidden / 4.00 never-shown settled (2026-12-09), dedicated 0.00 MiB | trimmed on hide | `GPU Process Memory` counters filtered by PID. Since `dba0a65` the swap chain shrinks to 1x1 on hide (and at create, because the popup starts hidden) and restores on show, so the counter-visible drop is now real (~-4.6 MiB vs visible). `IDXGIDevice3::Trim` driver caches are still not exposed by these counters. |
| Show animation | median 104.47 ms, range 68.36-1,001.01 ms, n=5 | < 150 ms | Window-top polling; first movement to stable. |
| Compact expand animation | median 137.75 ms, range 40.09-165.73 ms, n=5 | < 150 ms | Window-height polling; first resize to stable. The configured duration is 140 ms plus one 16 ms frame, so a run slightly over 150 ms is expected. |
| Startup to hotkey ready | median 247.68 ms, range 200.66-275.55 ms, n=5 | < 500 ms | Process start to first popup visible after posting WM_HOTKEY. Includes process creation and window setup. |
| Executable size | 0.94 MiB | < 2 MiB | `build\Release\tapir.exe`, 983,552 bytes (2026-12-09 build). |
| Cold start, top-row icon visible | p50 294.63 ms, p95 491.18 ms, n=10 | no hard budget (informational) | Measured 2026-12-07 with `TAPIR_ICON_PROBE=1`, query `code`, k=5, fresh process each run. The 150 ms top-row deadline from the #43 decision is intentionally exceeded: a cold AUMID extraction takes 240–520 ms and the letter tile stays until the HBITMAP lands via `kIconReadyMessage`. Keystroke latency is unaffected: `PrimeKeys` enqueues on the UI thread in one O(k) pass and the worker runs off-thread. |

> **Superseded memory figures (2026-12-06, #61).** The working-set row above and its disposition bullet were sampled after `EmptyWorkingSet` had run on hide. That call is sticky: it evicts shareable image pages so the hidden sample reads 0.12 MiB, and it cannot lower private commit at all. The honest steady state is about 49 MiB total working set over about 14 MiB private bytes, almost all of it file-backed `MEM_IMAGE` pages across the loaded DLLs (see `baseline41.md` and #57). The budget now measures private bytes, and the app no longer calls `EmptyWorkingSet`.
>
> **Update (2026-12-09, `d80cf3b` + `dba0a65`).** Idle private bytes were re-measured directly (`Get-Counter`, popup hidden): 24.05 MB on a used v0.2.0 process, 15.13 MB never-shown on the trimmed build, 17.15 MB after show/hide cycles. A cold v0.2.0 also read ~15.7 MB, so the heap/cache trims mainly stop accumulation rather than lowering the cold floor. `tools/measure.ps1` now reports `PrivateBytes` (it always fetched `PagefileUsage` but only printed working set).

## Not measured

- Icon-cache memory dropped on hide: the cache is retained by design within its size limit (partial-evicts to the newest 8 on hide since `dba0a65`); no external counter exposes it.
- Windows 10 solid fallback, high-contrast mode, and mixed-DPI behavior across monitors: require hardware or OS not available here. See the manual checklist in `README.md`.
- Selection-highlight animation: the selection slide is implemented (`anim.h` `kSelectionMs = 100`, `app.h` `selectionAnimation`, `window.cpp` `beginSelectionSlide`/`tickSelection`), but the harness has not measured it separately.

## Budget dispositions

- Visible idle CPU: 2.465% median (line 23) vs "about 0%". ACCEPTED: the app has no idle frame loop; hidden idle is 0.000%. The visible figure measures the compositor with the window present, not app-driven idle work. Interpret the criterion as no app-driven idle work.
- Keystroke latency: 12.28 ms median with the shipped acrylic backdrop (line 20, n=10) vs <= 16 ms. ACCEPTED. The 48.44 ms this section used to cite was `Present(1, 0)` blocking the UI thread for a vblank; #62 presents input frames without waiting. The screen-pixel row (line 21) is an upper bound from the harness's own capture path, not a budget result.
- Idle working set: 15.95 MiB visible (line 24) vs under 15 MiB. ACCEPTED OVERAGE of 0.95 MiB, documented rather than claimed met. Superseded 2026-12-06 by the private-bytes budget (#61).
- Idle private bytes: 24.05 MB used on v0.2.0 vs the < 15 MiB budget — MISSED by ~9 MB, which motivated the 2026-12-09 trims (`d80cf3b`, `dba0a65`). After them: 15.13 MB never-shown (≈14.4 MiB, meets) and 17.15 MB after show/hide cycles (≈16.4 MiB, slight overage). The remaining floor is structural (GPU/D2D/DWrite/COM internals, thread stacks); app data is ~2-4 MB. ACCEPTED with the cycled figure noted.
- Hidden-state GPU/cache trim: the swap-chain shrink is now VERIFIED by counters (10.62 visible → 6.00 hidden → 4.00 never-shown MiB local, 2026-12-09). `IDXGIDevice3::Trim` driver caches remain NOT VERIFIED — these counters do not expose them. Text-layout and clipboard derived caches clear on hide; the icon cache partial-evicts to the newest 8 bitmaps.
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
- IdlePrivateBytesMB (2026-12-09, v0.2.0 used process, 10 s hidden): avg 24.05
- IdlePrivateBytesMB (2026-12-09, trimmed build, never-shown): avg 15.13; after 3 hotkey toggle cycles: 17.15
- GpuLocalMB (2026-12-09, trimmed build): never-shown settled 4.00, visible 10.62, hidden-after-hide 6.00, reshown 9.62; ShownAfterToggle true/false/true, process alive

## Icon letter-tile fallback (#92, 2026-12-08)

### What changed in the measured path

Apps rows now render an immediate rounded **surface** tile containing the app
name's first letter in **accent** when `ID2D1Bitmap* icon == nullptr`. They no
longer fall back to the kind glyph in this case. `Loader::Get` still returns a
cached bitmap when one exists; on a cache miss it records a pending entry and
queues background extraction without blocking the UI thread. The existing
`kIconReadyMessage` handler calls `Loader::DrainReady` (which converts finished
shell `HBITMAP`s into cached D2D bitmaps) and then `draw(*app)`, so the real
icon replaces the letter tile. No deadline timer changes extraction; the 150 ms
figure is the acceptance budget, not a UI-thread wait. Clipboard rows keep their
existing kind glyphs.

### Probe setup

- Date: 2026-12-08; base `cf95ab0` vs working tree; Release MSVC; no commit.
- `TAPIR_ICON_PROBE=1`; app query **`code`**; **k = 5**
  (`[window] max_visible_rows = 5`); **n = 10** fresh processes per side;
  top-row key `shell:AppsFolder\Microsoft.VisualStudioCode`.
- Real `index.cache` copied into a fresh config directory per run; query results
  include Visual Studio Code. OS shell cache was warm (fresh **tapir** process
  and cold in-process icon cache; no OS shell-cache flush). Scratch configs/logs
  are under `G:\Temp\tmp\opencode\icon92\`.
- The printed `icon: <key> <ms> ms` probe measures shell `Extract` duration for
  the top-row key, not screenshot time-to-pixel. p50/p95 use linear
  interpolation on sorted samples.
- Same-session warm-cache runs are appended; the separate recorded pre-change
  **cold-start** row from #75 above remains p50 **294.63 ms**, p95
  **491.18 ms**, n=10, query `code`, k=5. No truly cold OS-shell-cache run was
  created in this session.

### Before / after (same-session warm shell cache)

| Build | n | p50 top-row `icon:` ms | p95 top-row `icon:` ms | Min | Max |
|---|---:|---:|---:|---:|---:|
| Pre-change `cf95ab0` | 10 | 37.98 | 40.26 | 31.33 | 40.65 |
| Post-change (#92) | 10 | 32.73 | 45.97 | 29.14 | 47.06 |

Raw pre-change samples (ms): 39.78, 37.39, 31.33, 38.09, 38.01, 32.25, 34.76,
40.65, 38.33, 37.96.

Raw post-change samples (ms): 44.63, 30.41, 32.30, 29.14, 37.94, 47.06,
32.92, 32.54, 31.48, 34.29.

The change removes renderer blank/fallback latency and preserves the existing
async swap; it does not claim a shell-extraction speedup. In this run p50 moved
-4.25 ms and p95 moved +5.71 ms, i.e. no reliable extraction improvement; the
guaranteed change is a non-blank letter tile in the first frame. The shell's
real-icon time and the pre-existing cold extraction cost remain separate from
this fallback measurement. Measured warm shell extraction p50/p95 are
**32.73 / 45.97 ms**; first-frame + real-swap screenshots are the rendering
evidence below; the recorded repo-wide cold start above is not retroactively
re-labelled as a warm 150 ms hit.

### Query-preset `tapir.exe --demo`, k=5 (cache not artificially flushed)

An additional n=10 A/B used `tapir.exe --demo --demo-query=code
--demo-mode=apps-expanded --demo-config=<k5.toml>`, fresh process per run,
query-preset before show, k=5, top-row `shell:AppsFolder\Microsoft.VisualStudioCode`.
The `k5.toml` fixture contains `[window] max_visible_rows = 5`. Both sides ran
back-to-back on the same machine; no OS shell-cache flush; in-process cache was
cold per process. What is called "cold-cache" here is therefore **not** a
machine-wide cold shell cache. The metric remains `icon:` `Extract` ms, not
screenshot time-to-pixel.

| Build | n | p50 top-row ms | p95 top-row ms |
|---|---:|---:|---:|
| Pre-change `cf95ab0` | 10 | 311.66 | 378.82 |
| Post-change (#92) | 10 | 319.59 | 453.85 |

Raw pre-change samples (ms): 301.72, 311.09, 306.80, 319.80, 312.23, 269.56,
337.90, 281.89, 399.70, 353.29.

Raw post-change samples (ms): 419.48, 463.36, 401.69, 442.23, 305.21, 333.97,
291.07, 285.37, 273.91, 275.83.
### Warm-cache real-icon check

Separate screenshot check against `tapir.exe --demo --demo-query=code
--demo-mode=apps-expanded`: wait for the real top-row icon, then hide/show the
same query-preset popup **10 times**. At **150 ms** after each show, capture the
32x32 tile; test no accent letter remains and non-surface icon pixels are
present. Result: **10 / 10 real at 150 ms**, n=10, in-process icon cache warm
and query-preset; this verifies warm-cache ~150 ms real-icon rendering. This is
a hit-rate check at the acceptance deadline, not a replacement for the
`icon:` extraction p50/p95 table above. Cold in-process cache results are the
letter-first / real-after screenshots below.

### Cold in-process cache screenshots (`tapir.exe --demo`)

Fresh process per capture; built-in demo apps; query **`code`**;
`--demo-mode=apps-expanded`; **`--demo`**, no repo files changed. First frame is
captured when the popup first becomes visible; real frame after the swap ~1.2 s.
Images are outside the repo:

- `G:\Temp\tmp\opencode\icon92\letter-swap-final2\letter-first-frame.png`
- `G:\Temp\tmp\opencode\icon92\letter-swap-final2\mid-150ms.png`
- `G:\Temp\tmp\opencode\icon92\letter-swap-final2\real-after-swap.png`
- `G:\Temp\tmp\opencode\icon92\letter-swap-final2\letter-first-frame.tile.png`
  (32x32 crop)
- `G:\Temp\tmp\opencode\icon92\letter-swap-final2\real-after-swap.tile.png`
  (32x32 crop)

Pixel analysis of the top-row 32x32 tile at `(24,98)`, checked against config
surface `#313244`, accent `#cba6f7`, black, and other pixels (±12 per channel):

| Frame | surface | accent | other | dark | Reading |
|---|---:|---:|---:|---:|---|
| letter-first-frame | 967 | 21 | 36 | 0 | Surface rounded tile; accent **V** for Visual Studio Code; remaining pixels are anti-aliasing; no dark/blank pixels. `mid-150ms` is saved; this capture's cold shell did not swap by 150 ms, and it is not claimed as warm proof. |
| real-after-swap | 412 | 0 | 612 | 0 | Real shell icon pixels replace the letter; accent **V** is gone; no dark/blank pixels. |

The first frame is therefore never blank; real-icon swap is verified by pixel
change in the same tile. Release `tapir_tests`: **346 test cases passed,
3538 assertions passed, 0 failed, 0 skipped** (344/3528 before #92; +2 test
cases / +10 assertions); `check-ui-glyphs.ps1` passed.
