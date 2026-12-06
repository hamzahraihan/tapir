#include <doctest.h>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

#include "fuzzy.h"
#include "util/casefold.h"

namespace {

using tapir::fuzzy::Entry;
using tapir::fuzzy::Result;
using tapir::util::CaseFold;

std::wstring Folded(std::wstring_view raw) {
  std::wstring out;
  CaseFold(raw, out);
  return out;
}

// Mirrors what index.cpp / clipboard.cpp do when they build a fuzzy::Entry:
// the folded copy plus the alignment flag that says whether match positions
// map back into the raw name.
Result ScoreOne(std::wstring_view name, std::wstring_view rawQuery,
                std::uint32_t launches = 0) {
  const std::wstring folded = Folded(name);
  const Entry entry{name, folded, {}, launches,
                    folded.size() == name.size()};
  Result result;
  tapir::fuzzy::Score(entry, Folded(rawQuery), result);
  return result;
}

}  // namespace

// ── CaseFold structural behaviour ──────────────────────────────────────

// Every assertion below must hold for *any* fold implementation — including
// a hypothetical no-op fold on this machine — so the parity vectors pin the
// fold contract, not machine NLS behaviour.
TEST_CASE("CaseFold: fold(fold(x)) == fold(x)") {
  const std::wstring_view samples[] = {
      L"VSC", L"Caf\u00E9", L"\u017Dlut\u00FD", L"\u0398\u039C",
      L"\u0410\u0411\u0412", L"\u00D8pen Office", L"stra\u00DFe",
      L"\U00010400", L"\U00010428", L"Visual Studio Code"};
  for (const std::wstring_view raw : samples) {
    const std::wstring once = Folded(raw);
    CHECK_EQ(Folded(once), once);
  }
}

TEST_CASE("CaseFold: BMP folding never grows or shrinks code units") {
  // #47 coverage measurement: LCMAP_LOWERCASE over the invariant locale
  // changes no UTF-16 length in the BMP. Surrogate pairs are one code point
  // each and map 1:1 as well.
  const std::wstring_view samples[] = {
      L"Caf\u00E9", L"\u017Dlut\u00FD pek\u00E1rna", L"\u00D8pen Office",
      L"\u0398\u039C", L"\u0410\u0411", L"stra\u00DFe", L"Istanbul",
      L"\U00010400", L"\U00010428", L"\u0041"};
  for (const std::wstring_view raw : samples) {
    CHECK_EQ(Folded(raw).size(), raw.size());
  }
}

TEST_CASE("CaseFold: both cases fold to the same string") {
  CHECK_EQ(Folded(L"VSC"), Folded(L"vsc"));
  CHECK_EQ(Folded(L"caf\u00E9"), Folded(L"CAF\u00C9"));
  CHECK_EQ(Folded(L"\u017DLUT\u00FD"), Folded(L"\u017Dlut\u00FD"));
  CHECK_EQ(Folded(L"\u00D8pen Office"), Folded(L"\u00F8pen office"));
  CHECK_EQ(Folded(L"\u03A3\u039F\u03A6\u039F\u03A3"),
            Folded(L"\u03C3\u03BF\u03C6\u03BF\u03C3"));
  CHECK_EQ(Folded(L"\u041F\u0440\u0438\u0432\u0435\u0442"),
            Folded(L"\u043F\u0440\u0438\u0432\u0435\u0442"));
  CHECK_EQ(Folded(L"Istanbul"), Folded(L"istanbul"));
  // Surrogate pair: DESERET CAPITAL LONG I and SMALL LONG I fold to one form.
  CHECK_EQ(Folded(L"\U00010400"), Folded(L"\U00010428"));
  CHECK_EQ(Folded(L"\U00010428"), Folded(L"\U00010400"));
}

// ── Fuzzy scorer with the folded query contract ────────────────────────

TEST_CASE("fuzzy: VSC matches Visual Studio Code, ranked first") {
  const Result vsc = ScoreOne(L"Visual Studio Code", L"VSC");
  const Result vs22 = ScoreOne(L"Visual Studio 2022", L"VSC");
  CHECK_GT(vsc.score, vs22.score);
  CHECK_EQ(vsc.matchedCount, 3u);
}

TEST_CASE("fuzzy: Zlu matches Zlutý pekárna with positions 0,1,2") {
  const Result r = ScoreOne(L"\u017Dlut\u00FD pek\u00E1rna", L"\u017Dlu");
  REQUIRE_EQ(r.matchedCount, 3u);
  CHECK_EQ(r.matched[0], 0u);
  CHECK_EQ(r.matched[1], 1u);
  CHECK_EQ(r.matched[2], 2u);
}

TEST_CASE("fuzzy: case does not change the score") {
  const Result upper = ScoreOne(L"Caf\u00E9", L"CAF\u00C9");
  const Result lower = ScoreOne(L"Caf\u00E9", L"caf\u00E9");
  CHECK_EQ(upper.score, lower.score);
  CHECK_EQ(upper.matchedCount, lower.matchedCount);
}

TEST_CASE("fuzzy: a space in the query must exist in the name") {
  // "ista nbul" is not a subsequence of "istanbul".
  const Result r = ScoreOne(L"Istanbul", L"ista nbul");
  CHECK_EQ(r.matchedCount, 0u);
  CHECK_EQ(r.score, 0);
}

TEST_CASE("fuzzy: full case folding is out of scope: STRASSE vs Straße") {
  // #47 decision: LCMAP_LOWERCASE only, no post-map. "Straße" folds to
  // lowercase but ß does not become "ss", so the two stay distinct and a
  // full-casing query does not match the eszett spelling.
  CHECK(Folded(L"Stra\u00DFe") != Folded(L"STRASSE"));
  const Result r = ScoreOne(L"Stra\u00DFe", L"STRASSE");
  CHECK_EQ(r.matchedCount, 0u);
  CHECK_EQ(r.score, 0);
}

TEST_CASE("fuzzy: ASCII Istanbul query is case-insensitive") {
  const Result upper = ScoreOne(L"Istanbul", L"ISTANBUL");
  const Result lower = ScoreOne(L"Istanbul", L"istanbul");
  CHECK_EQ(upper.score, lower.score);
  CHECK_EQ(upper.matchedCount, 8u);
}

TEST_CASE("fuzzy: empty query never matches") {
  const Result r = ScoreOne(L"Visual Studio Code", L"");
  CHECK_EQ(r.matchedCount, 0u);
  CHECK_EQ(r.score, 0);
}

// ── Alignment guard ────────────────────────────────────────────────────

TEST_CASE("fuzzy: aligned entry reports positions into the raw name") {
  const std::wstring name = L"Visual Studio Code";
  const std::wstring folded = Folded(name);
  REQUIRE_EQ(folded.size(), name.size());
  const Entry entry{name, folded, {}, 0, true};
  Result result;
  REQUIRE(tapir::fuzzy::Score(entry, Folded(L"vs"), result));
  REQUIRE_EQ(result.matchedCount, 2u);
  CHECK_EQ(result.matched[0], 0u);  // 'V'
  CHECK_EQ(result.matched[1], 7u);  // 'S'
}

TEST_CASE("fuzzy: unaligned entry zeroes matchedCount") {
  // Synthetic: a folded buffer shorter than the raw name, as would happen if
  // the fold ever expanded a character. Positions are meaningless, so Score
  // must not publish them.
  const std::wstring name = L"Stra\u00DFe";
  const std::wstring folded = L"strasse";  // 7 vs 6 code units
  const Entry entry{name, folded, {}, 0, false};
  Result result;
  REQUIRE(tapir::fuzzy::Score(entry, Folded(L"stras"), result));
  CHECK_EQ(result.matchedCount, 0u);
  CHECK(result.score > 0);
}
