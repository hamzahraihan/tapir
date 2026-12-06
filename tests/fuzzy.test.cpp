#include <doctest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "fuzzy.h"
#include "index.h"
#include "util/casefold.h"

namespace {

using tapir::fuzzy::Entry;
using tapir::fuzzy::Result;
using tapir::util::CaseFold;

// Folds a raw query for use with the pre-folded fuzzy::Score / fuzzy::Rank API.
// All existing tests pass raw (mixed-case) queries; this adapts them without
// changing the expected scores, which are defined for case-insensitive matching.
std::wstring Fq(std::wstring_view raw) {
  std::wstring out;
  CaseFold(raw, out);
  return out;
}

template <std::size_t N>
std::size_t ScoreAll(std::array<Entry, N>& entries, std::wstring_view rawQuery,
                     std::array<Result, N>& out) {
  const std::wstring foldedQuery = Fq(rawQuery);
  return tapir::fuzzy::Rank(entries, foldedQuery, out);
}

Result ScoreOne(std::wstring_view name, std::wstring_view folded,
                 std::wstring_view rawQuery, std::uint32_t launches = 0) {
  Result result;
  const std::wstring foldedQuery = Fq(rawQuery);
  const Entry entry{name, folded, {}, launches};
  REQUIRE(tapir::fuzzy::Score(entry, foldedQuery, result));
  return result;
}

}  // namespace

TEST_CASE("fuzzy: start and word-start bonuses with a gap penalty") {
  const Result r = ScoreOne(L"Visual Studio Code", L"visual studio code", L"vs");
  CHECK_EQ(r.score, 73);  // 2*10 + 40 start + 25 word start - 6*2 gap
  REQUIRE_EQ(r.matchedCount, 2);
  CHECK_EQ(r.matched[0], 0);
  CHECK_EQ(r.matched[1], 7);
}

TEST_CASE("fuzzy: camelCase boundary rewards a word start") {
  const Result r = ScoreOne(L"VisualStudioCode", L"visualstudiocode", L"vc");
  CHECK_EQ(r.score, 65);  // 2*10 + 40 start + 25 camel boundary - 20 capped gap
}

TEST_CASE("fuzzy: exact and prefix bonuses stack with ordinary components") {
  CHECK_EQ(ScoreOne(L"code", L"code", L"code").score, 325);   // +200 exact
  CHECK_EQ(ScoreOne(L"codex", L"codex", L"code").score, 225); // +100 prefix
}

TEST_CASE("fuzzy: leading and gap penalties are capped") {
  CHECK_EQ(ScoreOne(L"aaaaaaaaaaaaaaaaaaaaab", L"aaaaaaaaaaaaaaaaaaaaab", L"ab").score, 40);
  CHECK_EQ(ScoreOne(L"aaaaaaaaaaaaaaaaaaaab", L"aaaaaaaaaaaaaaaaaaaab", L"b").score, -5);
}

TEST_CASE("fuzzy: matching is case-insensitive") {
  CHECK_EQ(ScoreOne(L"Visual Studio Code", L"visual studio code", L"VSC").score,
           ScoreOne(L"Visual Studio Code", L"visual studio code", L"vsc").score);
}

TEST_CASE("fuzzy: folds non-ASCII uppercase by code unit") {
  const Result upper = ScoreOne(L"Caf\x00C9", L"caf\x00e9", L"caf\x00e9");
  const Result lower = ScoreOne(L"Caf\x00E9", L"caf\x00e9", L"caf\x00e9");
  CHECK_EQ(upper.score, lower.score);
}

TEST_CASE("fuzzy: a missing subsequence is not a match") {
  Result result;
  const Entry entry{L"Visual Studio 2022", L"visual studio 2022", {}, 0};
  CHECK_FALSE(tapir::fuzzy::Score(entry, Fq(L"vsc"), result));
}

TEST_CASE("fuzzy: launch count gives a capped additive boost") {
  const Result once = ScoreOne(L"code", L"code", L"code", 1);
  const Result heavy = ScoreOne(L"code", L"code", L"code", 1000);
  CHECK_EQ(once.score, 355); // 325 + 30*log2(2): usage now outweighs exact-match bonuses
  CHECK_EQ(heavy.score, 595); // 325 + 270 (9 levels), still bounded by the 300 cap
}

TEST_CASE("fuzzy: vsc ranks Visual Studio Code first") {
  std::array<Entry, 2> entries{{
      {L"Visual Studio Code", L"visual studio code", {}, 0},
      {L"Visual Studio 2022", L"visual studio 2022", {}, 0},
  }};
  std::array<Result, 2> out{};
  const std::size_t count = ScoreAll(entries, L"vsc", out);
  REQUIRE_EQ(count, 1);
  CHECK_EQ(entries[out[0].index].name, L"Visual Studio Code");
}

TEST_CASE("fuzzy: vs ranks Visual Studio Code above Visual Studio 2022") {
  std::array<Entry, 2> entries{{
      {L"Visual Studio Code", L"visual studio code", {}, 0},
      {L"Visual Studio 2022", L"visual studio 2022", {}, 0},
  }};
  std::array<Result, 2> out{};
  REQUIRE_EQ(ScoreAll(entries, L"vs", out), 2);
  CHECK_EQ(entries[out[0].index].name, L"Visual Studio Code");
  CHECK_EQ(entries[out[1].index].name, L"Visual Studio 2022");
}

TEST_CASE("fuzzy: ties resolve by launch count, then name length, then index") {
  std::array<Entry, 3> entries{{
      {L"zzzz", L"aa", {}, 0},
      {L"aa", L"aa", {}, 0},
      {L"bb", L"aa", {}, 3},
  }};
  std::array<Result, 3> out{};
  REQUIRE_EQ(ScoreAll(entries, L"aa", out), 3);
  CHECK_EQ(out[0].index, 2);
  CHECK_EQ(out[1].index, 1);
  CHECK_EQ(out[2].index, 0);
}

TEST_CASE("fuzzy: result indices address the entry array, not the output span") {
  std::vector<std::wstring> names;
  names.reserve(300);
  for (std::uint32_t i = 0; i < 300; ++i) names.push_back(L"app" + std::to_wstring(i));
  std::vector<Entry> entries;
  entries.reserve(names.size());
  for (std::uint32_t i = 0; i < names.size(); ++i) {
    entries.push_back(Entry{names[i], names[i], {}, i});
  }
  std::array<Result, 8> out{};
  REQUIRE_EQ(tapir::fuzzy::Rank(entries, Fq(L"app"), out), 8);
  CHECK_GE(out[0].index, out.size());
  CHECK_EQ(entries[out[0].index].launchCount, 299u);
  CHECK(std::all_of(out.begin(), out.end(), [&](const Result& result) {
    return result.index < entries.size();
  }));
}

TEST_CASE("fuzzy: an empty query ranks by launch count") {
  std::array<Entry, 3> entries{{
      {L"alpha", L"alpha", {}, 0},
      {L"beta", L"beta", {}, 5},
      {L"gamma", L"gamma", {}, 0},
  }};
  std::array<Result, 3> out{};
  REQUIRE_EQ(ScoreAll(entries, L"", out), 3);
  CHECK_EQ(out[0].index, 1);
}

TEST_CASE("fuzzy: an empty query groups launched apps ahead of the rest") {
  // The Apps screen splits the visible rows on this prefix to build the Frequent
  // section, so every launched app has to rank above every unlaunched one.
  std::array<Entry, 5> entries{{
      {L"Zulu", L"zulu", {}, 0},
      {L"Alpha", L"alpha", {}, 0},
      {L"Mike", L"mike", {}, 12},
      {L"Bravo", L"bravo", {}, 3},
      {L"Kilo", L"kilo", {}, 0},
  }};
  std::array<Result, 5> out{};
  REQUIRE_EQ(ScoreAll(entries, L"", out), 5);
  CHECK_EQ(entries[out[0].index].name, L"Mike");
  CHECK_EQ(entries[out[1].index].name, L"Bravo");
  // Unlaunched rows are a tie; they read alphabetically below the Frequent group.
  CHECK_EQ(entries[out[2].index].name, L"Alpha");
  CHECK_EQ(entries[out[3].index].name, L"Kilo");
  CHECK_EQ(entries[out[4].index].name, L"Zulu");
}

TEST_CASE("fuzzy: a heavily launched app overtakes a modestly better match") {
  // "xabcd" has a 15-point consecutive-match advantage over "xacbd", but the
  // log-scaled launch boost (30 per level, capped at 300) moves the frequent entry ahead.
  const Result frequent = ScoreOne(L"xacbd", L"xacbd", L"ab", 1000);
  const Result structural = ScoreOne(L"xabcd", L"xabcd", L"ab", 0);
  CHECK_EQ(frequent.score, 287); // 17 base + 270 (9 levels): usage now beats structure
  CHECK_EQ(structural.score, 34);
  CHECK_EQ(ScoreOne(L"xacbd", L"xacbd", L"ab", 1).score, 47); // 17 + 30
  CHECK_EQ(ScoreOne(L"xacbd", L"xacbd", L"ab", UINT32_MAX).score, 317); // 17 + capped 300

  std::array<Entry, 2> entries{{
      {L"xabcd", L"xabcd", {}, 0},
      {L"xacbd", L"xacbd", {}, 1000},
  }};
  std::array<Result, 2> out{};
  REQUIRE_EQ(ScoreAll(entries, L"ab", out), 2);
  CHECK_EQ(entries[out[0].index].name, L"xacbd");
  CHECK_EQ(entries[out[1].index].name, L"xabcd");
}

TEST_CASE("fuzzy: heavy usage overtakes a clearly superior exact match") {
  const Result exact = ScoreOne(L"ab", L"ab", L"ab", 0);
  const Result frequent = ScoreOne(L"xacbd", L"xacbd", L"ab", UINT32_MAX);
  CHECK_EQ(exact.score, 275);
  CHECK_EQ(frequent.score, 317); // 17 base + capped 300: usage now beats +200 exact

  std::array<Entry, 2> entries{{
      {L"xacbd", L"xacbd", {}, UINT32_MAX},
      {L"ab", L"ab", {}, 0},
  }};
  std::array<Result, 2> out{};
  REQUIRE_EQ(ScoreAll(entries, L"ab", out), 2);
  CHECK_EQ(entries[out[0].index].name, L"xacbd"); // usage-first policy flips the exact match
  CHECK_EQ(entries[out[1].index].name, L"ab");
}

TEST_CASE("fuzzy: a heavily launched passing match outranks a rare exact match") {
  std::array<Entry, 2> entries{{
      {L"xacbd", L"xacbd", {}, 1000},
      {L"ab", L"ab", {}, 0},
  }};
  std::array<Result, 2> out{};
  REQUIRE_EQ(ScoreAll(entries, L"ab", out), 2);
  CHECK_EQ(entries[out[0].index].name, L"xacbd"); // 287 vs 275: usage beats exact
  CHECK_EQ(entries[out[1].index].name, L"ab");
}

TEST_CASE("fuzzy: launch count overtakes a better structural match") {
  std::array<Entry, 2> entries{{
      {L"xa b", L"xa b", {}, 0},
      {L"xab", L"xab", {}, 7},
  }};
  std::array<Result, 2> out{};
  REQUIRE_EQ(ScoreAll(entries, L"ab", out), 2);
  CHECK_EQ(entries[out[0].index].name, L"xab");
  CHECK_EQ(entries[out[1].index].name, L"xa b");
  CHECK_EQ(out[0].score - out[1].score, 82); // 124 (34 + 90) vs 42: usage now dominates structure
}

TEST_CASE("fuzzy: vscode ranks Visual Studio Code above scattered matches") {
  std::array<Entry, 4> entries{{
      {L"VLC media player - reset preferences and cache files",
       L"vlc media player - reset preferences and cache files", {}, 0},
      {L"V S C O D E", L"v s c o d e", {}, 0},
      {L"Visual Studio Code", L"visual studio code", L"vscode", 0},
      {L"VLC media player - reset preferences and cache folder",
       L"vlc media player - reset preferences and cache folder", {}, 0},
  }};
  std::array<Result, 4> out{};
  const std::size_t count = ScoreAll(entries, L"vscode", out);
  REQUIRE_EQ(count, 2);
  CHECK_EQ(entries[out[0].index].name, L"Visual Studio Code");
  CHECK_EQ(entries[out[1].index].name, L"V S C O D E");
}

TEST_CASE("fuzzy: word-start bonus is capped so a long name cannot farm it") {
  const Result farmed = ScoreOne(L"V S C O D E", L"v s c o d e", L"vscode");
  CHECK_EQ(farmed.score, 120);
}

TEST_CASE("fuzzy: sparse penalty grows with the matched span") {
  const Result tight = ScoreOne(L"xvscodex", L"xvscodex", L"vscode");
  const Result spread =
      ScoreOne(L"xvscxxxxxxxxxxxxxxxxxode", L"xvscxxxxxxxxxxxxxxxxxode", L"vscode");
  CHECK_EQ(tight.score, 104);
  CHECK_EQ(spread.score, 16);
  CHECK_EQ(tight.score - spread.score, 88);
}

TEST_CASE("fuzzy: Rank drops weak scattered matches but an empty query keeps them") {
  const std::wstring scattered =
      L"zzzzzzzzzzzzzzzzzvzzzzzzzzzzzzzzzzzszzzzzzzzzzzzzzzzzc";
  std::array<Entry, 2> entries{{
      {L"vsc", L"vsc", {}, 0},
      {scattered, scattered, {}, 0},
  }};
  std::array<Result, 2> out{};
  REQUIRE_EQ(ScoreAll(entries, L"vsc", out), 1);
  CHECK_EQ(entries[out[0].index].name, L"vsc");

  REQUIRE_EQ(ScoreAll(entries, L"", out), 2);
}

TEST_CASE("fuzzy: a contiguous prefix still outranks a scattered match") {
  std::array<Entry, 2> entries{{
      {L"V S C O D E X", L"v s c o d e x", {}, 0},
      {L"vscodex", L"vscodex", {}, 0},
  }};
  std::array<Result, 2> out{};
  REQUIRE_EQ(ScoreAll(entries, L"vscode", out), 2);
  CHECK_EQ(entries[out[0].index].name, L"vscodex");
  CHECK_EQ(entries[out[1].index].name, L"V S C O D E X");
}

TEST_CASE("fuzzy: a sparse vscode match falls below the minimum score") {
  std::array<Entry, 2> entries{{
      {L"V____________________S____________________C____________________O____________________D____________________E",
       L"v____________________s____________________c____________________o____________________d____________________e", {}, 0},
      {L"Visual Studio Code", L"visual studio code", L"vscode", 0},
  }};
  std::array<Result, 2> out{};
  REQUIRE_EQ(ScoreAll(entries, L"vscode", out), 1);
  CHECK_EQ(entries[out[0].index].name, L"Visual Studio Code");
}

TEST_CASE("fuzzy: an empty query still returns entries after the ranking fix") {
  std::array<Entry, 3> entries{{
      {L"VLC media player - reset preferences and cache files",
       L"vlc media player - reset preferences and cache files", {}, 0},
      {L"V S C O D E", L"v s c o d e", {}, 0},
      {L"Visual Studio Code", L"visual studio code", L"vscode", 0},
  }};
  std::array<Result, 3> out{};
  REQUIRE_EQ(ScoreAll(entries, L"", out), 3);
}

TEST_CASE("fuzzy: an empty alias changes nothing") {
  const std::wstring name = L"Visual Studio Code";
  const std::wstring folded = L"visual studio code";
  const Entry plain{name, folded, {}, 0};
  const Entry aliased{name, folded, {}, 0};
  Result withPlain, withAliased;
  REQUIRE(tapir::fuzzy::Score(plain, Fq(L"vscode"), withPlain));
  REQUIRE(tapir::fuzzy::Score(aliased, Fq(L"vscode"), withAliased));
  CHECK_EQ(withPlain.score, withAliased.score);

  // Identical entries with and without an empty alias rank identically and
  // keep their index order on the tie.
  std::array<Entry, 2> entries{plain, aliased};
  std::array<Result, 2> out{};
  const std::size_t count = ScoreAll(entries, L"vscode", out);
  REQUIRE_EQ(count, 2);
  CHECK_EQ(out[0].index, 0);
  CHECK_EQ(out[1].index, 1);
  CHECK_EQ(out[0].score, out[1].score);
}

TEST_CASE("fuzzy: alias exact and prefix bonuses use case-insensitive rules") {
  const std::wstring name = L"Visual Studio Code";
  const std::wstring folded = L"visual studio code";
  const Entry plain{name, folded, {}, 0};
  const Entry aliased{name, folded, L"vscode", 0};
  Result baseExact, aliasedExact, basePrefix, aliasedPrefix;
  REQUIRE(tapir::fuzzy::Score(plain, Fq(L"vscode"), baseExact));
  REQUIRE(tapir::fuzzy::Score(aliased, Fq(L"vscode"), aliasedExact));
  REQUIRE(tapir::fuzzy::Score(plain, Fq(L"vsc"), basePrefix));
  REQUIRE(tapir::fuzzy::Score(aliased, Fq(L"vsc"), aliasedPrefix));
  CHECK_EQ(aliasedExact.score, baseExact.score + 150);
  CHECK_EQ(aliasedPrefix.score, basePrefix.score + 70);
  // An alias that is a scattered subsequence of the query gives no bonus.
  const Entry reversed{name, folded, L"ecodsv", 0};
  Result baseScattered, aliasedScattered;
  REQUIRE(tapir::fuzzy::Score(plain, Fq(L"vscode"), baseScattered));
  REQUIRE(tapir::fuzzy::Score(reversed, Fq(L"vscode"), aliasedScattered));
  CHECK_EQ(aliasedScattered.score, baseScattered.score);
}

TEST_CASE("fuzzy: vscode ranks Visual Studio Code above scattered matches via alias") {
  std::array<Entry, 4> entries{{
      {L"vscodex", L"vscodex", {}, 0},
      {L"V S C O D E", L"v s c o d e", {}, 0},
      {L"Visual Studio Code", L"visual studio code", {}, 0},
      {L"VLC media player - reset preferences and cache files",
       L"vlc media player - reset preferences and cache files", {}, 0},
  }};
  // "vscodex" (245) outranks the aliased-less "Visual Studio Code" (127) on
  // name structure alone; the exact alias bonus (277) flips the order.
  entries[2].alias = L"vscode";
  std::array<Result, 4> out{};
  const std::size_t count = ScoreAll(entries, L"vscode", out);
  REQUIRE_EQ(count, 3);  // the VLC row carries no "o" and drops out
  CHECK_EQ(entries[out[0].index].name, L"Visual Studio Code");
  CHECK_EQ(entries[out[1].index].name, L"vscodex");
}

TEST_CASE("fuzzy: chr ranks Google Chrome first via alias") {
  std::array<Entry, 2> entries{{
      {L"Chromium", L"chromium", {}, 0},
      {L"Google Chrome", L"google chrome", {}, 0},
  }};
  // "Chromium" (200) outranks "google chrome" (78) on name structure alone;
  // the exact alias bonus (228) flips the order.
  entries[1].alias = L"chr";
  std::array<Result, 2> out{};
  const std::size_t count = ScoreAll(entries, L"chr", out);
  REQUIRE_EQ(count, 2);
  CHECK_EQ(entries[out[0].index].name, L"Google Chrome");
  CHECK_EQ(entries[out[1].index].name, L"Chromium");
}

TEST_CASE("fuzzy: empty alias does not regress existing ranking") {
  std::array<Entry, 2> entries{{
      {L"Visual Studio Code", L"visual studio code", L"", 0},
      {L"V S C O D E", L"v s c o d e", L"", 0},
  }};
  std::array<Result, 2> out{};
  REQUIRE_EQ(ScoreAll(entries, L"vscode", out), 2);
  CHECK_EQ(entries[out[0].index].name, L"Visual Studio Code");
  CHECK_EQ(entries[out[1].index].name, L"V S C O D E");
}

TEST_CASE("fuzzy: alias exact match dominates scattered matches") {
  std::array<Entry, 4> entries{{
      {L"VLC media player - reset preferences and cache files",
       L"vlc media player - reset preferences and cache files",
       L"", 0},
      {L"V S C O D E", L"v s c o d e", L"", 0},
      {L"Visual Studio Code", L"visual studio code", L"vscode", 0},
      {L"VLC media player - reset preferences and cache folder",
       L"vlc media player - reset preferences and cache folder",
       L"", 0},
  }};
  std::array<Result, 4> out{};
  const std::size_t count = ScoreAll(entries, L"vscode", out);
  REQUIRE_EQ(count, 2);
  CHECK_EQ(entries[out[0].index].name, L"Visual Studio Code");
  CHECK_EQ(entries[out[1].index].name, L"V S C O D E");
}

TEST_CASE("fuzzy: alias prefix match beats scattered matches") {
  std::array<Entry, 3> entries{{
      {L"Chrome Cleanup Tool", L"chrome cleanup tool", L"", 0},
      {L"Google Chrome", L"google chrome", L"chr", 0},
      {L"C h r o m e C a c h e C l e a n u p", L"chrome cache cleanup", L"", 0},
  }};
  std::array<Result, 3> out{};
  const std::size_t count = ScoreAll(entries, L"chr", out);
  REQUIRE_EQ(count, 3);
  CHECK_EQ(entries[out[0].index].name, L"Google Chrome");
}

TEST_CASE("fuzzy: vsc ranks a natural multi-word name above spaced initials") {
  std::array<Entry, 2> entries{{
      {L"V S C O D E", L"v s c o d e", {}, 0},
      {L"Visual Studio Code", L"visual studio code", {}, 0},
  }};
  std::array<Result, 2> out{};
  REQUIRE_EQ(ScoreAll(entries, L"vsc", out), 2);
  CHECK_EQ(entries[out[0].index].name, L"Visual Studio Code");
  CHECK_EQ(entries[out[1].index].name, L"V S C O D E");
  CHECK_GT(out[0].score, out[1].score);
  // Spaced initials pay for three unmatched words; the natural name matches all three.
  CHECK_EQ(out[0].score, 52);
  CHECK_EQ(out[1].score, 48);
}

TEST_CASE("fuzzy: vsc still filters the long VLC cache entry") {
  std::array<Entry, 2> entries{{
      {L"VLC media player - reset preferences and cache files",
       L"vlc media player - reset preferences and cache files", {}, 0},
      {L"Visual Studio Code", L"visual studio code", {}, 0},
  }};
  std::array<Result, 2> out{};
  REQUIRE_EQ(ScoreAll(entries, L"vsc", out), 1);
  CHECK_EQ(entries[out[0].index].name, L"Visual Studio Code");
}

TEST_CASE("fuzzy: a dominant alias match suppresses name highlights") {
  const Entry entry{L"Google Chrome", L"google chrome", L"chr", 0};
  Result result;
  REQUIRE(tapir::fuzzy::Score(entry, Fq(L"chr"), result));
  CHECK(result.viaAlias);
  CHECK_EQ(result.matchedCount, 0);

  const Entry plain{L"Google Chrome", L"google chrome", {}, 0};
  Result plainResult;
  REQUIRE(tapir::fuzzy::Score(plain, Fq(L"chr"), plainResult));
  CHECK_FALSE(plainResult.viaAlias);
  REQUIRE_EQ(plainResult.matchedCount, 3);
  CHECK_EQ(plainResult.matched[0], 7);
  CHECK_EQ(plainResult.matched[1], 8);
  CHECK_EQ(plainResult.matched[2], 9);
}

TEST_CASE("fuzzy: a name match keeps its highlight positions") {
  const Result r = ScoreOne(L"Visual Studio Code", L"visual studio code", L"vsc");
  CHECK_FALSE(r.viaAlias);
  REQUIRE_EQ(r.matchedCount, 3);
  CHECK_EQ(r.matched[0], 0);
  CHECK_EQ(r.matched[1], 7);
  CHECK_EQ(r.matched[2], 14);
}

TEST_CASE("fuzzy: a non-dominant alias bonus keeps name highlights") {
  const Entry entry{L"chr", L"chr", L"chrome", 0};
  Result result;
  REQUIRE(tapir::fuzzy::Score(entry, Fq(L"chr"), result));
  CHECK_FALSE(result.viaAlias);
  CHECK_EQ(result.matchedCount, 3);
}
