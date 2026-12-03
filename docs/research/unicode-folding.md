# Case folding for the fuzzy scorer: does `LCMapStringEx` satisfy the contract?

Source of truth: [issue #47 "Does LCMapStringEx folding satisfy the fuzzy contract, and what test vectors prove it?"](https://github.com/hamzahraihan/tapir/issues/47). Repository state `78361be`. Every measurement below was taken on this machine: Windows 11 Pro `10.0.26200`, `en-US`, x64, Unicode data `CaseFolding-18.0.0.txt`. The probe programs are reproduced inline so the numbers can be re-derived.

## Answer

**Yes for the contract as it should be written, no for the contract as it is currently written.**

`LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, …)` is a strict *subset* of Unicode 18.0 simple case folding over the BMP: it agrees on 63,252 of 63,488 BMP code points and is missing 236 mappings, **all of them special-case (non-lowercase) mappings**. It never over-folds, it never changes the number of UTF-16 code units, and it is idempotent.

`AGENTS.md:200` says "Unicode via UTF-16 **case folding**". `LCMAP_LOWERCASE` is **lowercase mapping**, not case folding. The two differ exactly on `ß`, `ς`, `İ`, `ı`, `µ`, the Greek symbol variants and the titlecase digraphs. So:

- it **does** fix the real defect — folding stops being a hand-rolled Latin/Greek/Cyrillic subset and becomes the platform's full cased-script table (Latin Extended-B, Greek Extended, Armenian, Georgian, Cherokee, fullwidth, Deseret, …);
- it **does not** deliver full case folding (`Straße` ≠ `STRASSE`), and **cannot**, because full folding expands one code unit into two (`00DF; F; 0073 0073`), which `Entry::folded`, `Result::matched[]` and `IsWordStart(entry.name, match)` all assume away;
- the CJK premise in the ticket is **wrong**: Han, Hiragana and Hangul are uncased in Unicode, so folding them changes nothing and "case-sensitive" is already correct. What CJK-script users actually hit is *width* (`ＡＢＣ` vs `abc`) and *kana* equivalence — neither is fixed by `LCMAP_LOWERCASE`, and both need `LCMAP_SORTKEY`-family flags (`NORM_IGNOREWIDTH`, `NORM_IGNOREKANATYPE`) that do not apply to string mapping.

## 1. What the current fold is

`src/fuzzy.cpp:145-157`:

```cpp
char16_t Fold(char16_t c) noexcept {
  if (c >= L'A' && c <= L'Z') return static_cast<char16_t>(c + (L'a' - L'A'));
  if (c < 128) return c;
  if ((c >= 0x00C0 && c <= 0x00D6) || (c >= 0x00D8 && c <= 0x00DE)) { ... }
  if (c >= 0x0100 && c <= 0x012E && (c & 1) == 0) return static_cast<char16_t>(c + 1);
  if ((c >= 0x0391 && c <= 0x03A1) || (c >= 0x03A3 && c <= 0x03AB)) { ... }
  if (c >= 0x0410 && c <= 0x042F) return static_cast<char16_t>(c + 32);
  return c;
}
```

`src/fuzzy.h:42-45` states the limit plainly: "Case folding is per UTF-16 code unit, with an ASCII fast path. Supplementary planes and special-case folds are out of scope for v1." The covered ranges are ASCII, Latin-1 (`00C0-00DE`), **even** code points of `0100-012E` only, Greek `0391-03A1`/`03A3-03AB`, Cyrillic `0410-042F`. Everything else — `Ž` (U+017D), `Ő` (U+0150), `Ϊ` (U+03AA is covered, `03AC-03CE` is not), Armenian, Georgian, Cherokee, fullwidth Latin, Deseret — is identity.

The fold is also re-applied **inside the scoring loop**, per entry and per query character (`src/fuzzy.cpp:56`, `:64`, `:72`, `:184`). That is the structural reason a `LCMapStringEx`-backed `Fold(char16_t)` is not an option: it would be a syscall per candidate character.

## 2. The call

```cpp
int LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE,
                  src.data(), static_cast<int>(src.size()),
                  out.data(), static_cast<int>(out.size()),
                  nullptr, nullptr, 0);
```

| Choice | Decision | Why |
|---|---|---|
| `LCMAP_LOWERCASE` vs `LCMAP_UPPERCASE` | **`LCMAP_LOWERCASE`** | Measured: both directions break the *same* 236 folding classes, because both leave the same characters unmapped. Lowercase wins on continuity: it is a strict superset of today's hand-rolled table on every range that table covers, so no existing index entry or golden score moves. It also matches the existing ASCII fast path (`c + 32`) and is what `AGENTS.md:200`'s "ASCII fast path" already assumes. |
| `LOCALE_NAME_INVARIANT` (`L""`) vs `LOCALE_NAME_USER_DEFAULT` | **invariant** | The folded index must not depend on Control Panel. With the user locale the mapping itself shifts per machine, and Microsoft explicitly warns that locale data "is not guaranteed to be the same from computer to computer or between runs of an application" (`LCMapStringEx` remarks). |
| `LCMAP_LINGUISTIC_CASING` | **never** | It requires a *specific* language to be meaningful, and with Turkish it is actively harmful: measured `tr-TR` + linguistic lowercases `I` to `ı`, so `"IntelliJ IDEA"` becomes `"ıntellıj ıdea"` and the query `intellij` stops matching. It also turns `İ` into `i`, collapsing two distinct Turkish letters. |
| `LCMAP_SORTKEY`, `NORM_IGNORECASE`, `NORM_IGNOREWIDTH`, `SORT_*` | **not applicable** | The doc is explicit that `NORM_*`/`LINGUISTIC_*`/`SORT_*` flags "cannot be combined with the other flags listed above" — they exist only for sort-key generation. Width/kana folding is therefore out of reach here (see §4). |
| `lpVersionInformation`, `lpReserved`, `sortHandle` | `nullptr, nullptr, 0` | Reserved. Sort handles are documented as discouraged. |

Documented behaviour that shapes the code:

- `lpSrcStr` "cannot have a size of 0" and `cchSrc` "cannot be set to 0"; measured `cchSrc = 0` → return 0, `ERROR_INVALID_PARAMETER` (87). **Empty strings and empty queries must short-circuit before the call.**
- `lpDestStr` may alias `lpSrcStr`, but this "is strongly discouraged, as some conditions may cause the returned cased string to be a different length". **The API does not contractually promise 1:1**, even though it measures as 1:1 today (§3).
- A too-small destination returns 0 with `ERROR_INSUFFICIENT_BUFFER` (122), so the resize-then-retry pattern below is safe.
- The terminating NUL "is considered to be unsortable and always maps to itself", and embedded NULs survive with an explicit `cchSrc` (measured). That makes a single-call fold of the whole index blob legal.
- An unrecognised locale name does **not** fail: `"xx-XX"` was accepted and mapped as if invariant. Do not rely on error checking to validate a locale.

## 3. Measured behaviour

### 3.1 Exhaustive BMP comparison against Unicode 18.0

For every BMP code point (surrogates excluded), compare `LCMapStringEx("", LCMAP_LOWERCASE, cp)` against the C+S mapping in `CaseFolding.txt`:

```
BMP code points compared (surrogates excluded): 63488
agree with Unicode C+S simple folding:            63252
Windows folds, Unicode simple folding does NOT:   0
Unicode simple folding folds, Windows does NOT:   236
BMP code points whose lowercase is not exactly 1 code unit: 0
```

And, as an equivalence-class check over the 1,209 single-character folding classes in the BMP (does each class collapse to one value?):

```
classes broken under LCMAP_LOWERCASE: 236
classes broken under LCMAP_UPPERCASE: 236
not idempotent: lowercase=0 uppercase=0
```

The 236 are the mapping pairs Windows does not implement at all — `µ`(00B5), `ſ`(017F), `ς`(03C2), the Greek symbol variants (`03D0`, `03D1`, `03D5`, `03D6`, `03F0`, `03F1`, `03F4`, `03F5`, `1FBE`), the titlecase digraphs (`01C5`, `01C8`, `01CB`, `01F2`), Cyrillic small variants (`1C80-1C88`), Georgian Mtavruli (`1C90-1CBF`), Cherokee small (`13F8-13FD`, `AB70-ABBF`), and `FB05`. All irrelevant to app names except **`ς`**.

### 3.2 The cases the ticket asks about

| Case | Input | `LOWERCASE` invariant | Verdict for the contract |
|---|---|---|---|
| Turkish dotted İ | `U+0130` | `U+0130` (unchanged) | Not folded. `İSTANBUL`→`İstanbul`; query `istanbul` does not match. Inherent to invariant mapping. |
| Turkish dotless ı | `U+0131` | `U+0131` (unchanged) | Not folded. `I`→`i` but `ı`→`ı`, so `ı` and `i`/`I` stay distinct. Unicode agrees: `0131; C; 0131`. |
| Turkish linguistic | `tr-TR` + `LCMAP_LINGUISTIC_CASING` | `I`→`U+0131`, `İ`→`i` | Rejected: breaks every English app name containing `I`. |
| German ß | `U+00DF` upper/lower | `U+00DF` (unchanged) | `Straße` ≠ `STRASSE`. Full folding (`0073 0073`) is out of scope by design — it is 1:2. |
| Capital ẞ | `U+1E9E` lower | `U+1E9E` (unchanged) | Windows tables predate `1E9E`; `ẞ` does not fold to `ß`. |
| Greek final sigma | `U+03C2` | `U+03C2` (unchanged) | **The one real-world gap.** Unicode simple folding does `03C2; C; 03C3`; Windows does not. A Greek keyboard emits final `ς` at word end, so `σοφος` typed normally does not match `ΣΟΦΟΣ` (which folds to `σοφος` with medial `σ`). Recommend one explicit post-map, `0x03C2 → 0x03C3`. |
| CJK | `東京`, `こん`, `한` | unchanged | Correct: these scripts are uncased. Folding cannot and should not change them. |
| Fullwidth | `ＦＦ２１` | `FF41` | Case folds; **width does not** (`Ａ` ≢ `a`). Width/kana equivalence needs `NORM_IGNOREWIDTH`/`NORM_IGNOREKANATA`, sort-key-only. Out of scope; do not claim it. |
| Non-BMP | `U+10400` (Deseret) | `U+10428` | Handled, and the surrogate pair is mapped **as a pair**. A per-`char16_t` fold cannot do this — decisive against keeping `Fold(char16_t)` as the seam. |
| Non-BMP, newer scripts | `U+104B0` (Osage), `U+1E921` (Adlam) | unchanged | OS tables lag Unicode; these scripts postdate the NLS data. Accept and document. |
| Lone surrogate | `D801` | `D801` | Passes through unchanged, no error, no crash. |
| Combining marks | `A`+`U+030A` vs `Å` | `a`+`U+030A` vs `å` | No normalisation (`LCMAP_LOWERCASE` does not NFC). `Å` ≠ `Å`. Out of scope; `LCMAP_FULLWIDTH` is the only flag that documents NFC, and it also changes width. |

Ranking impact of §3.2 in one line: **fold equivalence is now correct for every cased script, and explicitly not correct for diacritic, width, kana, ligature, sigma-final and Turkish-i equivalences.** Redefining the contract therefore belongs in `AGENTS.md`, not only in code.

## 4. Cost and allocation

Folding is precomputed per entry at index build, and once per keystroke for the query.

Measured (warm, no allocation in the loop, `dest` reused):

```
Ex, 27 ASCII chars   0.15 us/call     3000 names -> 0.45 ms
W,  27 ASCII chars   0.19 us/call
Ex, 1 ASCII char     0.08 us/call
one call over an 84,000-char blob of 3,000 NUL-separated names: 0.24 ms
```

Notes:

- `LCMapStringEx` (locale *name*) and `LCMapStringW` (LCID `0x007F`) measured within noise of each other. Use `Ex`; it is the documented preference for Vista+.
- 0.45 ms for a 3,000-entry index is negligible next to the shell enumeration and the disk read. If it ever matters, fold the whole `storage` blob in **one** call: NUL survives, output length is preserved, offsets stay valid. Do not bother until measured.
- Per keystroke: one call, ~0.05–0.15 µs. Keep a single reusable `std::wstring foldedQuery_` member and `resize()` it instead of `clear()`+`push_back`, so the steady state allocates nothing.
- One API call per string, not two: `resize(src.size())`, call; on 0 with `ERROR_INSUFFICIENT_BUFFER`, probe with `cchDest = 0`, `resize(needed)`, retry. The second path never runs on current builds (0 expansions measured) but is the only correct way to honour the documented "different length" possibility.
- Index storage is already correct under length change: `FinalizeSnapshot` sums `app.folded.size()` *after* folding (`src/index.cpp:290-291`) and reserves that total before appending, so offsets cannot shift. Nothing to change there.
- `index.cache` stores only `record.name` (`src/index_cache.cpp:65`) and re-folds on load (`src/index.cpp:616`), so changing the fold **does not require a cache-version bump**. `kVersion` is `2` (`src/index_cache.cpp:10`) if that ever changes.

## 5. The injection seam

The seam must be **string in, string out**, and the query must be folded **once per keystroke, before scoring** — not inside the scorer.

```
                     one call per keystroke                    pure, no Win32
  ┌───────────────────────────────────────────┐   ┌──────────────────────────────┐
  │ util::CaseFold(src, out)                  │   │ fuzzy::Rank(entries,          │
  │   LCMapStringEx("", LCMAP_LOWERCASE, …)   │   │             foldedQuery, out) │
  │   + post-map 03C2→03C3                    │   │   Score(entry, foldedQuery)  │
  └───────────────────────────────────────────┘   └──────────────────────────────┘
          ▲                    ▲                              ▲
          │ index build        │ once per keystroke           │ reads Entry::folded,
          │ (per name + alias) │ (into a reused buffer)       │ compares code units
```

`AGENTS.md:76` forbids Win32 inside `fuzzy`. Satisfy it by making `fuzzy` **unable** to fold, rather than merely unwilling:

```cpp
// src/fuzzy.h — no Fold, no callback, no Win32.
struct Entry {
  std::wstring_view name;
  std::wstring_view folded;   // produced by util::CaseFold at build time
  std::wstring_view alias;    // already folded, ASCII
  std::uint32_t launchCount = 0;
  bool aligned = true;        // folded.size() == name.size(); false disables highlights
};

bool Score(const Entry& entry, std::wstring_view foldedQuery, Result& out) noexcept;
std::size_t Rank(std::span<const Entry> entries, std::wstring_view foldedQuery,
                 std::span<Result> out, MatchMarks* marks = nullptr) noexcept;
```

Why not a `FoldFn` parameter threaded through `Rank`/`Score`: `Score` has to stop re-folding the query per character regardless (that is the actual defect at `src/fuzzy.cpp:56,64,72,184`), so its signature changes either way. Once it takes a folded query, a function pointer adds indirection and a lifetime/`noexcept` question for no benefit. Passing the folded string makes purity a type-level property, and tests stay deterministic without a fake Win32.

Consequences to plan for:

1. **Query length.** Scoring uses `query.size()` in three places (`kMatchedChar` per character at `:220`, the sparse penalty at `:225`, `letterPerWord` at `:228`). Pass the *folded* query and all three stay internally consistent. With 1:1 folding the value is identical to today for ASCII.
2. **`matched[]` are folded indices, and `Score` indexes `name` with them** — `IsWordStart(entry.name, match)` at `:211`, `CountUnmatchedWords(entry.name, out)` at `:227`. That is only sound while `folded.size() == name.size()`. It holds on current builds for the whole BMP, but it is **not** contractually guaranteed. Guard it at build time: set `Entry::aligned = (folded.size() == name.size())`, and when `!aligned`, zero `matchedCount` (no highlights, no word-start bonus) instead of reading past the name. One comparison per entry, no allocation, and a test can pin the degraded path by constructing a deliberately shifted `folded`.
3. **Three other consumers must use the same fold**, or the UI disagrees with the ranking:
   - `src/index.h:47` `AliasFor` compares a raw name against an ASCII folded literal. Alias keys are a closed ASCII set (`src/index.h:28-35`), so an inline `detail::AsciiLower` is exactly right and keeps that header Win32-free. Do not call the OS per character.
   - `src/popup_logic.cpp:34` and `:129` fold the query per item for the More-actions filter and the ghost/highlight pass. Change them to take an already-folded query; both are pure and already `noexcept`.
   - `src/clipboard.cpp:366-370` folds executable names to dedupe history — build-time frequency, call `util::CaseFold` directly.
4. **Existing tests survive.** `tests/fuzzy.test.cpp:24-30` funnels everything through `ScoreOne(name, folded, query)`, so the mechanical change is folding `query` inside that helper. All ~50 ranking assertions keep their current numbers because ASCII folds identically to today.
5. **`AGENTS.md:76` needs one clause**: `fuzzy` may *consume* a folded query, and `util` owns the fold. Otherwise a future reader deletes the seam as a layering violation.

## 6. Test vectors to add

### 6.1 Fold parity (pure, no OS — table-driven, run against the injected fold and against the real one)

| Vector | Expected | Proves |
|---|---|---|
| `VSC` / `vsc` | equal | ASCII fast path agrees with the OS |
| `Café` / `CAFÉ` | equal | Latin-1 (existing behaviour, must not regress) |
| `Žlutý` / `ŽLUTÝ` (U+017D) | equal | Latin Extended-A **beyond** today's `0100-012E` cutoff |
| `Ő` / `ő` (U+0150) | equal | same, even-position letter |
| `Привет` / `ПРИВЕТ` | equal | Cyrillic (existing behaviour) |
| `ΣΟΦΟΣ` / `σοφος` | equal | Greek, medial sigma |
| `ΣΟΦΟΣ` / `σοφος` with U+03C2 | equal | final sigma — **fails without the `03C2→03C3` post-map** |
| `Ａ` (U+FF21) / `ａ` | equal | fullwidth cased letter |
| `𐐀` (U+10400) / `𐐨` (U+10428) | equal | non-BMP; a `char16_t` fold cannot pass this |
| `東京` | unchanged, equal to itself | uncased script is not corrupted |
| `İSTANBUL` / `İstanbul` | equal | non-trivial fold keeps prefixes comparable |
| `istanbul` vs `İstanbul` | **not** equal | pins the documented Turkish limitation |
| `STRASSE` vs `Straße` | **not** equal | pins the documented full-folding limitation |
| `Å` vs `A`+U+030A | **not** equal | pins "no normalisation" |
| `""` | `""`, and the API is never called | `cchSrc = 0` returns `ERROR_INVALID_PARAMETER` |

Two structural assertions, cheaper and more durable than any single vector:

- **Length invariant**: for every entry in a built `Snapshot`, `entry.folded.size() == entry.name.size()`. Assert it once in `FinalizeSnapshot` and once as a unit test over a corpus. This is the invariant `matched[]` depends on.
- **Idempotence**: `fold(fold(x)) == fold(x)` for every vector above (measured true for all 63,488 BMP code points).

### 6.2 Ranking (end-to-end, assert *order* and *bonuses*, not raw scores where avoidable)

| Vector | Expected | Proves |
|---|---|---|
| `vsc` → Visual Studio Code first | existing test unchanged | the fold swap did not move ASCII scores |
| `VSC` and `vsc` produce the same ranking | equal result arrays | case-insensitivity end-to-end, not just per-character |
| `vscode` → Visual Studio Code first via alias | existing test unchanged | alias path still folded consistently |
| `Žlu` vs `Žlutý pekáč` | exact prefix bonus (`kPrefix`), `matched[] == {0,1,2}` | non-ASCII prefix bonus **and** folded-index/name-index alignment |
| `İstanbul` vs name `İSTANBUL` | exact bonus (`kExact`) | the bonus path works when fold is not identity |
| `σοφος` (U+03C2) vs `ΣΟΦΟΣ` | matches with the same score as `σοφος` (U+03C3) | the sigma post-map is actually wired into ranking |
| `東京` → `東京タワー` | matches | uncased text still matches by subsequence |
| `istanbul` vs `İstanbul` | no match | documented limitation, pinned so a future "fix" is deliberate |
| shifted-`folded` entry (test-only fixture) | matches, `matchedCount == 0`, no out-of-bounds read | the `Entry::aligned == false` degradation path |

Keep the existing numeric assertions untouched (`73`, `65`, `325`/`225`, `40`, `-5` in `tests/fuzzy.test.cpp:34-55`): they are the regression proof that ASCII ranking stays byte-identical.

## 7. Smart-case

Nothing changes. There is no smart-case code and no config key today (`rg -i "smart.?case"` finds only `AGENTS.md:200`), and `AGENTS.md:200` calls it optional. This change neither implements it nor alters any all-lowercase query's ranking.

If it is added later, the fold makes it cheap and script-neutral: **"the query is smart-case-sensitive" ⇔ `fold(query) != query`**, i.e. the query is not already folded. That needs no `iswupper`, no locale, no extra table, and works for Greek and Cyrillic. It is a scoring-only change (skip the fold when comparing), not a matching change, and it must not be conflated with this ticket.

## 8. Risks

- **OS-version dependence.** The mapping comes from NLS tables that ship with Windows: `U+1E9E` and Osage are already missing on 26200. Pinning exotic code points in tests can break on an OS update. Mitigation: pin ASCII/Latin-1/Greek/Cyrillic/fullwidth/Deseret only, prefer the structural assertions in §6.1, and mark the exotic rows as observations.
- **The 1:1 property is measured, not promised.** Microsoft reserves the right to return a different length. `Entry::aligned` turns that from a memory-safety bug into a cosmetic degradation.
- **Fold and rendered text can disagree** if any consumer keeps calling a local fold. §5.3 lists all four call sites; grep for `Fold(` after the change should find none outside `util`.
- **Scope creep into normalisation or width folding.** `Å` vs `Å` and `Ａ` vs `a` will be reported as bugs by users. They are separate features (`NORM_IGNOREWIDTH` is sort-key-only; NFC would need `NormalizeString`). Decide them explicitly; do not let them leak into this change.

## 9. References

- [`LCMapStringEx` (Microsoft Learn)](https://learn.microsoft.com/en-us/windows/win32/api/winnls/nf-winnls-lcmapstringex) — flags table, `cchSrc`/`cchDest` rules, the "different length" warning, `ERROR_INSUFFICIENT_BUFFER`, and the custom-locale stability warning.
- [`LOCALE_NAME*` constants](https://learn.microsoft.com/en-us/windows/win32/intl/locale-name-constants) — `LOCALE_NAME_INVARIANT` is the invariant locale; `LOCALE_NAME_USER_DEFAULT` follows Control Panel.
- [Unicode `CaseFolding.txt` 18.0.0](https://www.unicode.org/Public/UCD/latest/ucd/CaseFolding.txt) — status codes `C`/`F`/`S`/`T`; "simple case foldings (where string lengths don't change)" vs "full case folding (where string lengths may grow)"; `00DF; F; 0073 0073`; `03C2; C; 03C3`; `0130; F; 0069 0307`; `0049; T; 0131`.
- [`CaseFolding.txt` `T` status](https://www.unicode.org/Public/UCD/latest/ucd/CaseFolding.txt) — Turkic mappings are opt-in and "do not maintain canonical equivalence without additional processing", which is why invariant folding is the right default.
- Reproduction: two PowerShell probes, `LCMapStringEx` called through `DllImport("kernel32.dll", CharSet = CharSet.Unicode)`, sweeping `0..0xFFFF` excluding `0xD800-0xDFFF` and diffing against the `C`+`S` mapping parsed from `CaseFolding.txt`. Full call:

```csharp
[DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
static extern int LCMapStringEx(string locale, uint flags, string src, int cchSrc,
    [Out] char[] dest, int cchDest, IntPtr v, IntPtr r, IntPtr h);
// flags: LCMAP_LOWERCASE = 0x100, LCMAP_UPPERCASE = 0x200, LCMAP_LINGUISTIC_CASING = 0x1000000
```

## 10. Open questions this raises

1. Does the contract include **width** (`ＡＢＣ` vs `abc`) and **kana** (ヒラガナ vs カタカナ) equivalence? If yes it cannot be `LCMAP_LOWERCASE` and must be a normalised comparison — a much larger change.
2. Does the contract include **diacritic insensitivity** (`cafe` finding `Café`)? If yes, folding is the wrong tool; it is a scorer feature (`NORM_IGNORENONSPACE` is sort-key-only).
3. Should the two realistic gaps (`ς`, and optionally `µ`) be closed by an explicit post-map, accepting that tapir's fold is then "Windows lowercase + 2 entries" rather than exactly the OS result? Recommendation: yes for `ς`, optional for `µ`.
4. Should `AGENTS.md:200` be amended to say "UTF-16 lowercase mapping at the boundary; full case folding and normalisation are out of scope" so the code and the spec stop disagreeing?
5. Is `Entry::aligned` acceptable, or should a future expansion fall back to NFC/length-mapped folds? (Only relevant if Windows ever ships full case mapping.)
