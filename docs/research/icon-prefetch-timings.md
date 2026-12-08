# Icon prefetch timings (v0.2 decision input)

Companion to wayfinder ticket #43 "How fast do visible-row icons resolve, and
what prefetch budget is safe?" on map #39.

> History note: the `--probe` plumbing referenced below was removed in #79.
> The measurements stand; the parked code lives on `prototype/latency-probe`.

## Method

- Probe: `tapir.exe --demo --probe --demo-query=<q> --demo-mode=apps-expanded`
  with `TAPIR_ICON_PROBE=1` and `TAPIR_PROBE_KEYS=<k>` set. The show path in
  `window.cpp` calls `index::Index::RankedIconKeys(snapshot, query, k)` and
  then `icons::Loader::PrimeForProbe(keys, dpi)`, enqueuing shell extraction
  for exactly the first k ranked rows before the first `Present`.
- The icon worker times each `Extract` call with `std::chrono::steady_clock`
  and appends `icon: <key> <label> <ms> ms` to `tapir.log` when
  `TAPIR_ICON_PROBE` is set.
- Real index: demo branch prefers `index.cache` from `TAPIR_CONFIG_DIR` over
  the curated demo apps (`Index::LoadCachedOrDemo`), so the probe runs over
  the ~50-entry Start-menu index.
- Cold vs warm: "cold" = first `Extract` for a given key in a fresh process
  (the OS shell icon cache is empty for that key); "warm" = a subsequent
  `Extract` for the same key in the same or a later process. The probe logs
  every extraction, so cold and warm lines interleave in one log.

## Environment

- Windows 11 25H2 build 26200, Per-Monitor-V2 DPI awareness, 96 DPI base.
- `build\Release\tapir.exe` from `C:\cpp-projects\tapir\build` (MSVC 14.51,
  Release, `/MT`).
- Real `index.cache` copied to `C:\cpp-projects\tapir\build\ab\probe` (~50
  entries, 171,086 bytes) so each probe run re-reads a fresh copy of the real
  Start-menu index.

## Per-row cold extraction (query `code`, single run, 2026-12-03)

| rank | key | ms |
|------|-----|----|
| 1 | `shell:AppsFolder\Microsoft.VisualStudioCode` | 304.59 |
| 2 | `shell:AppsFolder\{1AC14E77-…}\psr.exe` | 18.20 |
| 3 | `shell:AppsFolder\Microsoft.CommandPalette_8wekyb3d8bbwe!App` | 173.26 |
| 4 | `C:\ProgramData\…\RecoveryDrive.lnk` | 25.67 |
| 5 | `shell:AppsFolder\{1AC14E77-…}\RecoveryDrive.exe` | 2.63 |

Warm re-extraction of the same top key a few seconds later in the same
process: **7.76 ms** (a ~39× speedup over the 304.59 ms cold read).

## Cumulative cold time by k (query `code`, single run)

Because the worker is sequential, the cumulative time for k rows is the sum
of the first k cold extractions.

| k | cumulative cold ms | rows in range |
|---|-------------------|---------------|
| 1 | 304.59 | top row only |
| 3 | 496.05 | + `psr.exe` (18.20) + `CommandPalette` (173.26) |
| 5 | 524.35 | + `RecoveryDrive.lnk` (25.67) + `RecoveryDrive.exe` (2.63) |
| 7, 10 | 524.35 | query `code` has only 5 ranked rows; k > 5 is a no-op |

So the cumulative cold cost saturates at ~524 ms for this query: k buys no
additional cost past the result count. The 120 ms show-animation window is
exceeded by k = 1 already; the cost of a single-row prefetch is dominated by
the one cold AUMID resolution.

## Variance across 3 runs (query `code`, top-row cold ms)

| run | top-row (VS Code) | CommandPalette | k=5 cumulative |
|-----|-------------------|----------------|----------------|
| 1 | 304.59 | 173.26 | 524.35 |
| 2 | 242.57 | 108.68 | 462.68 |
| 3 | 268.31 | 161.69 | 499.46 |

Top-row cold AUMID resolution ranges **242–305 ms** (variance ~63 ms,
~±11% around the median). The `.lnk` / plain-`.exe` rows are stable within a
few ms across runs (2.5–29 ms).

## Other queries (single runs, k = 5)

| query | rows logged | top-row cold ms | notes |
|-------|-------------|-----------------|-------|
| `code` | 5 cold + 1 warm | 242–305 | the sweep above |
| `vsc` | 2 cold + 1 warm | 249.55 (VS Code) | alias hit; 2nd row `shell:AppsFolder\C:\javascript-projects` 64.82 ms |
| `chrome` | 1 cold + 1 warm | 283.52 (`shell:AppsFolder\Chrome`) | single ranked row |
| `term` | 7 cold + 1 warm | 522.31 (`WindowsTerminal_8wekyb3d8bbwe!App`) | longest cold AUMID measured; 2nd row `wezterm` 81.08 ms |

## What the numbers say

- **Cold shell extraction of a single `AppsFolder` AUMID is 240–520 ms on a
  fresh process.** The tail is dominated by the first
  `IShellItemImageFactory::GetImage` call after the shell's per-process icon
  cache is cold; the variance is in the shell's own caching, not in tapir.
- **Warm re-extraction of the same key is ~5–100 ms** (typically ~10 ms for
  the top row, up to 103 ms for a heavier AUMID like `WindowsTerminal`), a
  3–50× speedup. Once the OS cache is warm, additional rows are cheap.
- **`.lnk` targets and plain `.exe` paths resolve in ~3–28 ms cold** (no
  AUMID round-trip), so non-AUMID rows are effectively free.
- **The cumulative cost saturates at the result count:** for a 5-row query,
  k = 3 and k = 5 cost the same (~524 ms) because there are only 5 rows to
  extract. The k value matters only when the query returns more than k
  results, and even then the marginal cost of row k+1 is just that row's own
  extraction time.
- **A single-row (k = 1) cold prefetch already exceeds the 120 ms
  show-animation window** on every query measured. The deadline decision is
  therefore not about "how many rows to prefetch" — it is about "how long to
  wait for the first (top-ranked) row before falling back to the letter tile."

## Recommended (k, deadline) — input to the HITL decision on the map

The prefetch runs on the icon worker, off the UI path; `PrimeForProbe` only
enqueues. The UI draws letter tiles until `DrainReady` converts a finished
HBITMAP. The decision is the **deadline** for the first visible row, not k:

- **k = max visible rows** (today the default is 10, configurable via
  `max_visible_rows`): enqueue every row the popup could show in the current
  layout. Cost is zero on the UI path; the worker just runs sequentially.
- **Deadline for the top row: ~150 ms** (one show-animation cycle, 120 ms,
  plus headroom). If the top row's cold AUMID extraction (measured 240–520
  ms) does not finish within the deadline, the letter tile stays and the
  worker continues in the background; subsequent rows arrive via
  `kIconReadyMessage` as they complete. A 150 ms deadline means the first
  frame shows a letter tile for the top row on a cold shell, and the real
  icon appears a few hundred ms later without a redraw being triggered by
  the deadline itself (only by `DrainReady`).
- **No per-row deadline for rows 2..k**: they are cheap once the OS cache is
  warm (5–100 ms) and arrive as the worker finishes them. The letter tile is
  the fallback for any row still pending when its `DrainReady` batch lands.

These numbers are the input to the HITL decision recorded on map #39.

### Implemented in #92

The recommendation's rendering half is shipped; the conclusion that k should be
max visible rows and the top-row acceptance deadline ~150 ms is unchanged.
`render::drawResultRow` draws a rounded `surface` letter tile (app name's first
letter in `accent`) immediately whenever an apps row has no cached icon.
`icons::Loader::Get` returns a cached bitmap or records a pending empty entry,
queues background extraction and returns without blocking; `PrimeKeys` remains
the batch prefetch. When the worker finishes, it posts `kIconReadyMessage`;
the UI handler calls `DrainReady` (convert and cache ready `HBITMAP`s) and then
`draw`, swapping in the real icon. There is no UI-thread extraction wait and no
new per-row timer.

Same-session query `code`, k=5, n=10 probes and first-frame / after-swap pixel
checks are appended to `docs/budget-report.md`. The rendering fallback changes;
it does not speed up cold shell extraction. Warm shell-extraction probe p50/p95
for the top row was 32.73 / 45.97 ms after vs 37.98 / 40.26 ms before. A
separate query-preset screenshot check hid/showed the popup 10 times with the
top-row icon already cached; the real icon was present in **10/10** captures at
150 ms. Cold in-process cache captures show letter-first then real-after-swap.

## Probe plumbing (prototype branch, not merged)

The probe code is not in `main`. It lives on `prototype/icon-prefetch`
(`89ab4da`, branched from `3c03cee`) so these numbers can be reproduced;
`main` keeps only this record. The flags and variables below exist on that
branch, not in a release build.

- `src/icons.h`: `Loader::PrimeForProbe(const std::vector<std::wstring>&,
  unsigned)` (enqueues without touching the cache; worker logs completions
  when `TAPIR_ICON_PROBE` is set).
- `src/index.cpp` / `src/index.h`: `Index::RankedIconKeys(snapshot, query,
  limit)` (pure; same `fuzzy::Rank` the UI uses, 512-slot buffer);
  `Index::Start` gated on `TAPIR_TIMED_BUILD` logs build time;
  `ProbeConfigDir` / `ProbeLog` in the open `tapir::index` namespace,
  declared in `index.h`.
- `src/main.cpp`: `--probe` demo arg; sets `TAPIR_ICON_PROBE=1` and
  defaults `TAPIR_PROBE_KEYS` to 5.
- `src/window.cpp` `show()`: reads `TAPIR_PROBE_KEYS` before the first
  `draw`; primes the loader with the ranked keys. No I/O on the UI path.
- `src/util/config_path.h`: public `environmentValue(const wchar_t*)`
  helper.
- `tools/probe-icons.ps1`: one-shot runner (`-Key`, `-K`, `-Cold`,
  `-ConfigDir`).
