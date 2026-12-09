# ADR-0005: Pinned clipboard entries get a size bound

- **Status:** Accepted (implemented 2026-12-09)
- **Date:** 2026-12-09
- **Origin:** Idle-memory audit (`d80cf3b`, `dba0a65`); `docs/budget-report.md`

## Context

`History::ApplyCaps` (`src/clipboard.cpp`) enforces the two history caps from
`config.toml` (`history.max_entries`, default 500; `history.max_entry_bytes`,
default 1 MiB) on unpinned entries only. A pinned entry is exempt from both:
the per-entry size erase skips it (line 335), and the count walk never
decrements the unpinned budget for it (lines 341-351). Pinned entries are
also exempt from clearing (`ClearUnpinned`).

That exemption was reasonable when pinning was rare and entries were small,
but it is the only unbounded structure left in the app:

- Pinning an oversize capture makes it permanently exempt from the per-entry
  cap, so a single pinned entry can exceed 1 MiB without limit.
- There is no bound on how many entries a user can pin, so pinned storage on
  disk (`history.dat`) and in memory grows without limit. At the defaults the
  unpinned history is bounded at 500 MiB worst case; pinned storage is not
  bounded at all.
- The 2026-12-09 audit found this while trimming idle memory: the refactor in
  `dba0a65` dropped the persistent 3x per-entry storage (text + preview +
  folded), leaving one copy of the text per entry, but the pinned exemption
  still allows unbounded total pinned bytes.

`AGENTS.md` §7 currently says "Support **pinned** entries that are exempt
from the cap and from clearing." This ADR proposes narrowing "the cap" so
pinned entries stay exempt from the *count* cap and from clearing, but not
from size bounds.

## Decision (proposed)

1. **Per-entry size cap applies to every entry at capture and pin time.**
   No entry — pinned or not — may exceed `history.max_entry_bytes`. Pinning
   an entry that is over the cap is refused (or the pin succeeds only after
   the entry is within the cap; since capture already rejects oversize
   unpinned entries, this mostly closes the load-from-disk path).

2. **Pinned entries remain exempt from the count cap.**
   `history.max_entries` continues to bound unpinned entries only, and
   pinned entries are never evicted by the count walk or by Clear history.

3. **Aggregate pinned bytes are bounded by the existing keys.**
   Total pinned text bytes may not exceed
   `max_entries * max_entry_bytes` (500 MiB at defaults). `SetPinned`
   refuses to pin when the result would exceed the budget. No new config key
   is introduced; both factors already exist and are validated.

Rejected alternatives:

- **Status quo.** Leaves `history.dat` and memory unbounded for a user who
  pins a lot. The audit's idle-memory work is undermined in the worst case.
- **Apply both caps to pinned entries.** Evicting pinned entries by count
  breaks the core promise of pinning ("exempt from clearing") and would
  silently delete user-curated entries.
- **A separate `pinned_max_bytes` config key.** More knobs than the problem
  needs; the derived product of the two existing caps already expresses
  "as much pinned history as unpinned history at most."

## Consequences

- Worst-case `history.dat` payload becomes bounded: unpinned
  `max_entries * max_entry_bytes` plus the same again for pinned, i.e. at
  most 2x the current unpinned worst case, instead of unbounded.
- `History::ApplyCaps` keeps its count walk unchanged; the per-entry erase
  drops the `!pinned` condition, and a pinned-bytes total is folded into the
  same pass. `SetPinned` gains a budget check and returns `false` when the
  pin would exceed it (the UI already handles a failed pin as a no-op).
- Entries already on disk that exceed the new bounds are handled at load:
  oversize pinned entries are evicted by `ApplyCaps` on load (with the
  existing `_heapmin()` call), so the bound holds from the first run after
  this change. Nothing is written back until the next save.
- `AGENTS.md` §7 wording changes from "exempt from the cap" to "exempt from
  the count cap and from clearing, but bounded in total size (ADR-0005)".
- Tests: extend `tests/clipboard.test.cpp` with pin-refusal-over-budget and
  oversize-pinned-eviction cases alongside the existing `ApplyCaps` tests.

If accepted, this ADR supersedes the pinned sentence in `AGENTS.md` §7; the
§7 text is updated in the same change that implements it.
