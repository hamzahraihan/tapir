# ADR-0001: Design-critique deviations from the settled spec

- **Status:** Accepted
- **Date:** 2026-11-29
- **Supersedes:** three settled values in GitHub issue #16 (score boost, search-row height, result-row labels)

## Context

The user explicitly requested a design critique of the shipped launcher. The critique asked for three changes: usage should matter more than raw string score, the search input should have more breathing room, and the right-aligned type label on result rows was redundant and should be removed. These changes were implemented and are now the shipped behavior. Issue #16 declares `AGENTS.md` the source of truth and requires an explicit decision record for a spec change, so this ADR records the deviations instead of reverting them.

## Decision

| Area | Issue #16 baseline | Current code | Code reference |
|---|---|---|---|
| Launch boost | `min(20, 4*log2(n+1))` | `min(300, 30*floor(log2(n+1)))` | `src/fuzzy.cpp:24` (`kLaunchCap = 300`), `src/fuzzy.cpp:47-51` (`LaunchBoost`: `std::bit_width(n + 1) - 1` levels, `std::min(kLaunchCap, 30 * levels)`), applied at `src/fuzzy.cpp:216` |
| Search row height | 56 DIP | 62 DIP | `src/render.h:19` (`inline constexpr float kSearchRowHeightDip = 62.0f;`) |
| Result-row type label | small right-aligned type label (`App`, `Clipboard`) on every result row | none; on clipboard rows the right slot is occupied by `timestampLabel` | `src/render.cpp:499-547` (`drawResultRow`: title at 525, timestamp at 528-535, subtitle at 537-546; no type-label draw) |

## Consequences

- `tests/fuzzy.test.cpp` pins the new scores: `fuzzy: launch count gives a capped additive boost` (lines 74-79), `fuzzy: a heavily launched app overtakes a modestly better match` (145-163), `fuzzy: heavy usage overtakes a clearly superior exact match` (165-179), and `fuzzy: a heavily launched passing match outranks a rare exact match` (181-190). A heavily used app can now outrank a better raw-string or exact match.
- Window height math uses `kSearchRowHeightDip` from `src/render.h:19`, so popup and compact-mode sizing already account for 62 DIP.
- Result rows no longer show a type label; the mode pills in the search row and the clipboard timestamp convey the same context.
- Reverting any of these deviations requires updating this ADR, the code, and the tests together, and restoring the matching value in `AGENTS.md`.
