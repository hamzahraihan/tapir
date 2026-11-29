#include <doctest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "fuzzy.h"
#include "index.h"

namespace {

using tapir::fuzzy::Entry;
using tapir::fuzzy::Result;

template <std::size_t N>
std::size_t ScoreAll(std::array<Entry, N>& entries, std::wstring_view query,
                     std::array<Result, N>& out) {
  return tapir::fuzzy::Rank(entries, query, out);
}

Result ScoreOne(std::wstring_view name, std::wstring_view folded,
                 std::wstring_view query, std::uint32_t launches = 0) {
  Result result;
  const Entry entry{name, folded, {}, launches};
  REQUIRE(tapir::fuzzy::Score(entry, query, result));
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
  CHECK_FALSE(tapir::fuzzy::Score(entry, L"vsc", result));
}

TEST_CASE("fuzzy: launch count gives a capped additive boost") {
  const Result once = ScoreOne(L"code", L"code", L"code", 1);
  const Result heavy = ScoreOne(L"code", L"code", L"code", 1000);
  CHECK_EQ(once.score, 329); // 325 + 4*log2(2)
  CHECK_EQ(heavy.score, 345); // 325 + capped 20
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
  REQUIRE_EQ(tapir::fuzzy::Rank(entries, L"app", out), 8);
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

TEST_CASE("fuzzy: a heavily launched app overtakes a modestly better match") {
  // "xabcd" has a 15-point consecutive-match advantage over "xacbd", but the
  // capped launch boost (20) lets the frequently launched entry move ahead.
  const Result frequent = ScoreOne(L"xacbd", L"xacbd", L"ab", 1000);
  const Result structural = ScoreOne(L"xabcd", L"xabcd", L"ab", 0);
  CHECK_EQ(frequent.score, 37);
  CHECK_EQ(structural.score, 34);
  CHECK_EQ(ScoreOne(L"xacbd", L"xacbd", L"ab", 1).score, 21);
  CHECK_EQ(ScoreOne(L"xacbd", L"xacbd", L"ab", UINT32_MAX).score, 37);

  std::array<Entry, 2> entries{{
      {L"xabcd", L"xabcd", {}, 0},
      {L"xacbd", L"xacbd", {}, 1000},
  }};
  std::array<Result, 2> out{};
  REQUIRE_EQ(ScoreAll(entries, L"ab", out), 2);
  CHECK_EQ(entries[out[0].index].name, L"xacbd");
  CHECK_EQ(entries[out[1].index].name, L"xabcd");
}

TEST_CASE("fuzzy: launch boost cannot overtake a clearly superior exact match") {
  const Result exact = ScoreOne(L"ab", L"ab", L"ab", 0);
  const Result frequent = ScoreOne(L"xacbd", L"xacbd", L"ab", UINT32_MAX);
  CHECK_EQ(exact.score, 275);
  CHECK_EQ(frequent.score, 37);

  std::array<Entry, 2> entries{{
      {L"xacbd", L"xacbd", {}, UINT32_MAX},
      {L"ab", L"ab", {}, 0},
  }};
  std::array<Result, 2> out{};
  REQUIRE_EQ(ScoreAll(entries, L"ab", out), 2);
  CHECK_EQ(entries[out[0].index].name, L"ab");
  CHECK_EQ(entries[out[1].index].name, L"xacbd");
}

TEST_CASE("fuzzy: launch count modestly overtakes a better structural match") {
  std::array<Entry, 2> entries{{
      {L"xa b", L"xa b", {}, 0},
      {L"xab", L"xab", {}, 7},
  }};
  std::array<Result, 2> out{};
  REQUIRE_EQ(ScoreAll(entries, L"ab", out), 2);
  CHECK_EQ(entries[out[0].index].name, L"xab");
  CHECK_EQ(entries[out[1].index].name, L"xa b");
  CHECK_EQ(out[0].score - out[1].score, 4);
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
  REQUIRE(tapir::fuzzy::Score(plain, L"vscode", withPlain));
  REQUIRE(tapir::fuzzy::Score(aliased, L"vscode", withAliased));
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
  REQUIRE(tapir::fuzzy::Score(plain, L"vscode", baseExact));
  REQUIRE(tapir::fuzzy::Score(aliased, L"vscode", aliasedExact));
  REQUIRE(tapir::fuzzy::Score(plain, L"vsc", basePrefix));
  REQUIRE(tapir::fuzzy::Score(aliased, L"vsc", aliasedPrefix));
  CHECK_EQ(aliasedExact.score, baseExact.score + 150);
  CHECK_EQ(aliasedPrefix.score, basePrefix.score + 70);
  // An alias that is a scattered subsequence of the query gives no bonus.
  const Entry reversed{name, folded, L"ecodsv", 0};
  Result baseScattered, aliasedScattered;
  REQUIRE(tapir::fuzzy::Score(plain, L"vscode", baseScattered));
  REQUIRE(tapir::fuzzy::Score(reversed, L"vscode", aliasedScattered));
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
