#include <doctest.h>

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "clipboard.h"
#include "config.h"
#include "history_codec.h"
#include "popup_logic.h"

namespace {

using tapir::clipboard::ClipboardKind;
using tapir::clipboard::Classify;
using tapir::clipboard::Entry;
using tapir::clipboard::EvaluatePrivacy;
using tapir::clipboard::History;
using tapir::clipboard::IsIgnored;
using tapir::clipboard::KindLabel;
using tapir::clipboard::NormalizePreview;
using tapir::clipboard::Privacy;
using tapir::clipboard::PrivacyFacts;
using tapir::clipboard::RelativeTime;
using tapir::clipboard::UsesSimpleTailEllipsis;

tapir::Settings::History Limits(std::size_t maxEntries, std::size_t maxEntryBytes) {
  tapir::Settings::History limits;
  limits.maxEntries = static_cast<int>(maxEntries);
  limits.maxEntryBytes = static_cast<int>(maxEntryBytes);
  return limits;
}

std::wstring PreviewOf(const History& history, std::size_t index) {
  return std::wstring(history.PreviewAt(index));
}

}  // namespace

TEST_CASE("clipboard: X2 text/code titles ellipsize simply, link/path keep tail form") {
  CHECK(UsesSimpleTailEllipsis(ClipboardKind::Text));
  CHECK(UsesSimpleTailEllipsis(ClipboardKind::Code));
  CHECK_FALSE(UsesSimpleTailEllipsis(ClipboardKind::Link));
  CHECK_FALSE(UsesSimpleTailEllipsis(ClipboardKind::Path));
  CHECK_FALSE(UsesSimpleTailEllipsis(ClipboardKind::Image));
}

TEST_CASE("clipboard: privacy gate blocks when the exclude format is present") {
  PrivacyFacts facts;
  facts.excludePresent = true;
  CHECK(EvaluatePrivacy(facts) == Privacy::Block);

  // Even an explicit allow from CanIncludeInClipboardHistory cannot override it.
  facts.canIncludePresent = true;
  facts.canIncludeValueValid = true;
  facts.canIncludeValue = 1;
  CHECK(EvaluatePrivacy(facts) == Privacy::Block);
}

TEST_CASE("clipboard: privacy gate honours CanIncludeInClipboardHistory") {
  PrivacyFacts facts;
  facts.canIncludePresent = true;
  facts.canIncludeValueValid = true;
  facts.canIncludeValue = 0;
  CHECK(EvaluatePrivacy(facts) == Privacy::Block);

  facts.canIncludeValue = 1;
  CHECK(EvaluatePrivacy(facts) == Privacy::Allow);
}

TEST_CASE("clipboard: privacy gate fails closed on an unreadable history flag") {
  PrivacyFacts facts;
  facts.canIncludePresent = true;
  facts.canIncludeValueValid = false;  // could not read the DWORD
  facts.canIncludeValue = 1;           // value would allow, but it is invalid
  CHECK(EvaluatePrivacy(facts) == Privacy::Block);
}

TEST_CASE("clipboard: privacy gate fails closed on an unexpected history flag value") {
  PrivacyFacts facts;
  facts.canIncludePresent = true;
  facts.canIncludeValueValid = true;

  facts.canIncludeValue = 2;  // not a documented 0/1 value
  CHECK(EvaluatePrivacy(facts) == Privacy::Block);

  facts.canIncludeValue = 0xFFFFFFFFu;  // any other value must also block
  CHECK(EvaluatePrivacy(facts) == Privacy::Block);

  facts.canIncludeValue = 1;  // the only value that allows
  CHECK(EvaluatePrivacy(facts) == Privacy::Allow);
}

TEST_CASE("clipboard: privacy gate allows a plain payload with no special formats") {
  PrivacyFacts facts;  // nothing present
  CHECK(EvaluatePrivacy(facts) == Privacy::Allow);
}

TEST_CASE("clipboard: ignore list matches executable names case-insensitively") {
  const std::vector<std::wstring> ignore{L"KeePass.exe", L"1Password.exe"};
  CHECK(IsIgnored(L"keepass.exe", ignore));
  CHECK(IsIgnored(L"KEEPASS.EXE", ignore));
  CHECK(IsIgnored(L"1password.exe", ignore));
  CHECK_FALSE(IsIgnored(L"notepad.exe", ignore));
  CHECK_FALSE(IsIgnored(L"keepass.exe", {}));  // empty list ignores nothing
}

TEST_CASE("clipboard: a fresh copy is stored at the top") {
  History history(Limits(500, 1 << 20));
  REQUIRE(history.Push(L"first"));
  REQUIRE(history.Push(L"second"));
  REQUIRE_EQ(history.Count(), 2u);
  CHECK_EQ(PreviewOf(history, 0), L"second");
  CHECK_EQ(PreviewOf(history, 1), L"first");
}

TEST_CASE("clipboard: a consecutive duplicate collapses without changing history") {
  History history(Limits(500, 1 << 20));
  REQUIRE(history.Push(L"same"));
  const std::uint64_t before = history.revision();
  CHECK_FALSE(history.Push(L"same"));
  REQUIRE_EQ(history.Count(), 1u);
  CHECK_EQ(history.revision(), before);  // no change reported to the UI
}

TEST_CASE("clipboard: repeating the newest copy refreshes its timestamp") {
  History history(Limits(10, 1 << 20));
  REQUIRE(history.Push(L"same", 100));
  const std::uint64_t revision = history.revision();

  REQUIRE(history.Push(L"same", 200));
  REQUIRE_EQ(history.Count(), 1u);
  REQUIRE(history.EntryAt(0) != nullptr);
  CHECK_EQ(history.EntryAt(0)->filetime, 200u);
  CHECK_GT(history.revision(), revision);
}

TEST_CASE("clipboard: a repeat copy moves to the top") {
  History history(Limits(500, 1 << 20));
  history.Push(L"a");
  history.Push(L"b");
  history.Push(L"c");
  REQUIRE_EQ(history.Count(), 3u);

  REQUIRE(history.Push(L"a"));  // previously oldest, now newest
  REQUIRE_EQ(history.Count(), 3u);
  CHECK_EQ(PreviewOf(history, 0), L"a");
  CHECK_EQ(PreviewOf(history, 1), L"c");
  CHECK_EQ(PreviewOf(history, 2), L"b");
}

TEST_CASE("clipboard: the entry cap drops the oldest copies") {
  History history(Limits(3, 1 << 20));
  history.Push(L"one");
  history.Push(L"two");
  history.Push(L"three");
  history.Push(L"four");  // should evict "one"
  REQUIRE_EQ(history.Count(), 3u);
  CHECK_EQ(PreviewOf(history, 0), L"four");
  CHECK_EQ(PreviewOf(history, 1), L"three");
  CHECK_EQ(PreviewOf(history, 2), L"two");
}

TEST_CASE("clipboard: an oversized copy is skipped") {
  History history(Limits(500, 8));  // 8-byte cap
  CHECK_FALSE(history.Push(L"123456789"));  // 9 wchar_t = 18 bytes, too big
  REQUIRE_EQ(history.Count(), 0u);
  CHECK(history.Push(L"1234"));  // 4 wchar_t = 8 bytes, fits
  REQUIRE_EQ(history.Count(), 1u);
}

TEST_CASE("clipboard AE13: oversized detection mirrors the Push cap") {
  History history(Limits(500, 8)); // 8-byte cap
  CHECK(history.IsOversized(L"123456789"));
  CHECK_FALSE(history.IsOversized(L"1234"));
  CHECK_FALSE(history.IsOversized(L""));
}

TEST_CASE("clipboard: absolute time adds the year outside the current year") {
  constexpr std::uint64_t tick = 10'000'000;
  constexpr std::uint64_t now = 1'000'000'000'000'000ull; // ~1604-03 (400d needs the headroom)
  const std::wstring olderYear =
      tapir::clipboard::AbsoluteTime(now - 400 * 24 * 60 * 60 * tick, now);
  CHECK(olderYear.find(L"1603") != std::wstring::npos);
  const std::wstring sameYear =
      tapir::clipboard::AbsoluteTime(now - 2 * 24 * 60 * 60 * tick, now);
  CHECK(sameYear.find(L"1604") == std::wstring::npos);
}

TEST_CASE("clipboard: an empty copy is not stored") {
  History history(Limits(500, 1 << 20));
  CHECK_FALSE(history.Push(L""));
  CHECK_EQ(history.Count(), 0u);
}

TEST_CASE("clipboard: an empty query ranks in recency order") {
  History history(Limits(500, 1 << 20));
  history.Push(L"a longer first entry");
  history.Push(L"x");  // shorter, but newer, so still on top
  history.Push(L"medium text");

  std::array<tapir::fuzzy::Result, 8> out{};
  const std::size_t count = history.Rank(L"", out);
  REQUIRE_EQ(count, 3u);
  CHECK_EQ(PreviewOf(history, out[0].index), L"medium text");
  CHECK_EQ(PreviewOf(history, out[1].index), L"x");
  CHECK_EQ(PreviewOf(history, out[2].index), L"a longer first entry");
}

TEST_CASE("clipboard: a query filters through the fuzzy scorer and reports matches") {
  History history(Limits(500, 1 << 20));
  history.Push(L"Visual Studio Code");
  history.Push(L"Visual Studio 2022");
  history.Push(L"Unrelated text");

  std::array<tapir::fuzzy::Result, 8> out{};
  const std::size_t count = history.Rank(L"vsc", out);  // "vsc" is already folded
  REQUIRE_EQ(count, 1u);
  const Entry* match = history.EntryAt(out[0].index);
  REQUIRE(match != nullptr);
  CHECK_EQ(std::wstring(history.PreviewAt(out[0].index)), L"Visual Studio Code");
  CHECK_GT(out[0].matchedCount, 0u);
}

TEST_CASE("clipboard: a preview collapses control characters to single spaces") {
  History history(Limits(500, 1 << 20));
  history.Push(L"line one\r\nline\ttwo");
  CHECK_EQ(PreviewOf(history, 0), L"line one line two");
}

TEST_CASE("clipboard: previews re-derive after ReleaseDerived and Rank still works") {
  History history(Limits(500, 1 << 20));
  history.Push(L"hello\r\nworld");
  CHECK_EQ(PreviewOf(history, 0), L"hello world");

  history.ReleaseDerived();
  CHECK_EQ(PreviewOf(history, 0), L"hello world");

  std::array<tapir::fuzzy::Result, 4> out{};
  CHECK_EQ(history.Rank(L"hello", out), 1u);  // query already folded
  CHECK_EQ(out[0].nameLength, std::wstring(L"hello world").size());
}

TEST_CASE("clipboard: ApplyLimits re-caps existing history on reload") {
  History history(Limits(5, 1024));
  history.Push(L"one");
  history.Push(L"two");
  history.Push(L"three");
  REQUIRE_EQ(history.Count(), 3u);

  history.ApplyLimits(Limits(2, 1024));
  CHECK_EQ(history.Count(), 2u);
  CHECK_EQ(PreviewOf(history, 0), L"three");

  const std::uint64_t revision = history.revision();
  history.ApplyLimits(Limits(2, 1024));
  CHECK_EQ(history.revision(), revision);

  history.ApplyLimits(Limits(2, 4));
  CHECK_EQ(history.Count(), 0u);
}

TEST_CASE("clipboard: pinned entries are exempt from the count cap") {
  History history(Limits(2, 1 << 20));
  history.Push(L"one");
  history.Push(L"two");
  REQUIRE(history.SetPinned(1, true));
  history.Push(L"three");
  history.Push(L"four");

  REQUIRE_EQ(history.Count(), 3u);
  CHECK_EQ(PreviewOf(history, 0), L"four");
  CHECK_EQ(PreviewOf(history, 1), L"three");
  CHECK_EQ(PreviewOf(history, 2), L"one");
  REQUIRE(history.EntryAt(2) != nullptr);
  CHECK(history.EntryAt(2)->pinned);
}

TEST_CASE("clipboard: clearing removes only unpinned entries") {
  History history(Limits(10, 1 << 20));
  history.Push(L"first");
  history.Push(L"keep me");
  history.Push(L"last");
  REQUIRE(history.SetPinned(1, true));

  REQUIRE(history.ClearUnpinned());
  REQUIRE_EQ(history.Count(), 1u);
  CHECK_EQ(PreviewOf(history, 0), L"keep me");
  CHECK_FALSE(history.ClearUnpinned());
}

TEST_CASE("clipboard: delete removes the selected entry and reports the change") {
  History history(Limits(10, 1 << 20));
  history.Push(L"first");
  history.Push(L"second");
  history.Push(L"third");
  const std::uint64_t before = history.revision();

  REQUIRE(history.Remove(1));
  REQUIRE_EQ(history.Count(), 2u);
  CHECK_EQ(PreviewOf(history, 0), L"third");
  CHECK_EQ(PreviewOf(history, 1), L"first");
  CHECK_GT(history.revision(), before);
  CHECK_FALSE(history.Remove(5));
}

TEST_CASE("clipboard: undo restores a deleted entry at its original index, once") {
  History history(Limits(10, 1 << 20));
  history.Push(L"first");
  history.Push(L"second");
  history.Push(L"third");
  REQUIRE(history.SetPinned(1, true));

  REQUIRE(history.Remove(1));
  std::size_t restored = 0;
  std::size_t firstIndex = 99;
  REQUIRE_EQ(history.UndoRemove(restored, firstIndex), 1u);
  CHECK_EQ(restored, 1u);
  CHECK_EQ(firstIndex, 1u);
  REQUIRE_EQ(history.Count(), 3u);
  CHECK_EQ(PreviewOf(history, 1), L"second");
  REQUIRE(history.EntryAt(1) != nullptr);
  CHECK(history.EntryAt(1)->pinned);

  // The snapshot is consumed by the undo.
  CHECK_EQ(history.UndoRemove(restored, firstIndex), 0u);
}

TEST_CASE("clipboard: undo restores a clear-all around the pinned entries") {
  History history(Limits(10, 1 << 20));
  history.Push(L"first");
  history.Push(L"keep me");
  history.Push(L"last");
  REQUIRE(history.SetPinned(1, true));

  REQUIRE(history.ClearUnpinned());
  REQUIRE_EQ(history.Count(), 1u);

  std::size_t restored = 0;
  std::size_t firstIndex = 99;
  REQUIRE_EQ(history.UndoRemove(restored, firstIndex), 2u);
  CHECK_EQ(restored, 2u);
  CHECK_EQ(firstIndex, 0u);
  REQUIRE_EQ(history.Count(), 3u);
  CHECK_EQ(PreviewOf(history, 0), L"last");
  CHECK_EQ(PreviewOf(history, 1), L"keep me");
  CHECK_EQ(PreviewOf(history, 2), L"first");
}

TEST_CASE("clipboard: a new capture invalidates the undo snapshot") {
  History history(Limits(10, 1 << 20));
  history.Push(L"first");
  history.Push(L"second");

  REQUIRE(history.Remove(0));
  REQUIRE(history.Push(L"fresh copy"));

  std::size_t restored = 0;
  std::size_t firstIndex = 99;
  CHECK_EQ(history.UndoRemove(restored, firstIndex), 0u);
  REQUIRE_EQ(history.Count(), 2u);
  CHECK_EQ(PreviewOf(history, 0), L"fresh copy");
  CHECK_EQ(PreviewOf(history, 1), L"first");
}

TEST_CASE("clipboard: a new removal replaces the undo snapshot") {
  History history(Limits(10, 1 << 20));
  history.Push(L"first");
  history.Push(L"second");
  history.Push(L"third");

  REQUIRE(history.Remove(0));
  REQUIRE(history.Remove(0));

  std::size_t restored = 0;
  std::size_t firstIndex = 99;
  REQUIRE_EQ(history.UndoRemove(restored, firstIndex), 1u);
  REQUIRE_EQ(history.Count(), 2u);
  CHECK_EQ(PreviewOf(history, 0), L"second");
  CHECK_EQ(PreviewOf(history, 1), L"first");
}

TEST_CASE("clipboard: a repeat copy refreshes FILETIME and keeps the pin") {
  History history(Limits(10, 1 << 20));
  history.Push(L"a", 100);
  history.Push(L"b", 200);
  REQUIRE(history.SetPinned(1, true));

  REQUIRE(history.Push(L"a", 300));
  REQUIRE_EQ(history.Count(), 2u);
  REQUIRE(history.EntryAt(0) != nullptr);
  CHECK_EQ(history.EntryAt(0)->text, L"a");
  CHECK_EQ(history.EntryAt(0)->filetime, 300u);
  CHECK(history.EntryAt(0)->pinned);
}

TEST_CASE("clipboard: loading applies current caps including to pinned text") {
  // ADR-0005: the per-entry cap now applies to pinned entries too, so the
  // oversize pinned record is evicted on load.
  History history(Limits(2, 16));
  history.Load({
      {L"newest", 11, false},
      {L"pinned text", 22, true},
      {L"third", 33, false},
      {L"too long for cap", 44, false},
  });

  REQUIRE_EQ(history.Count(), 2u);
  CHECK_EQ(PreviewOf(history, 0), L"newest");
  CHECK_EQ(PreviewOf(history, 1), L"third");
  CHECK_FALSE(history.EntryAt(1)->pinned);
}

TEST_CASE("clipboard: pinning beyond the pinned-bytes budget is refused") {
  // Budget is maxEntries * maxEntryBytes = 2 * 16 = 32 bytes (ADR-0005).
  History history(Limits(2, 16));
  history.Push(L"aaaaaaaa");
  REQUIRE(history.SetPinned(0, true));
  history.Push(L"bbbbbbbb");
  REQUIRE(history.SetPinned(0, true));

  history.Push(L"cccccccc");
  CHECK_FALSE(history.SetPinned(0, true));
  REQUIRE_EQ(history.Count(), 3u);
  CHECK_FALSE(history.EntryAt(0)->pinned);
  CHECK(history.EntryAt(1)->pinned);
  CHECK(history.EntryAt(2)->pinned);
}

TEST_CASE("clipboard: loading evicts oldest pinned entries over the pinned-bytes budget") {
  History history(Limits(2, 16));
  history.Load({
      {L"newpin12", 11, true},
      {L"midpin34", 22, true},
      {L"oldpin56", 33, true},
      {L"fresh", 44, false},
  });

  REQUIRE_EQ(history.Count(), 3u);
  CHECK_EQ(PreviewOf(history, 0), L"newpin12");
  CHECK_EQ(PreviewOf(history, 1), L"midpin34");
  CHECK_EQ(PreviewOf(history, 2), L"fresh");
}

TEST_CASE("clipboard: recording round-trips through Load") {
  History history(Limits(10, 1 << 20));
  history.Push(L"plain", 1);
  history.Push(L"starred", 2);
  REQUIRE(history.SetPinned(1, true));

  const tapir::history::Records records = history.ToRecords();
  REQUIRE_EQ(records.size(), 2u);
  CHECK_EQ(records[0].text, L"starred");
  CHECK_EQ(records[1].text, L"plain");
  CHECK(records[1].pinned);
  CHECK_EQ(records[1].filetime, 1u);

  History restored(Limits(10, 1 << 20));
  restored.Load(records);
  REQUIRE_EQ(restored.Count(), 2u);
  CHECK_EQ(PreviewOf(restored, 0), L"starred");
  CHECK_EQ(PreviewOf(restored, 1), L"plain");
  CHECK(restored.EntryAt(1)->pinned);
}

TEST_CASE("clipboard: classification separates links, code, paths and plain text") {
  CHECK(Classify(L"https://example.com/a?b=1") == ClipboardKind::Link);
  CHECK(Classify(L"http://example.com") == ClipboardKind::Link);
  CHECK(Classify(L"www.example.com/path") == ClipboardKind::Link);

  CHECK(Classify(L"{\"name\": \"tapir\", \"n\": 1}") == ClipboardKind::Code);
  CHECK(Classify(L"[{\"a\": 1}]") == ClipboardKind::Code);
  CHECK(Classify(L"const int answer = 42;") == ClipboardKind::Code);
  CHECK(Classify(L"function hello() { return 1; }") == ClipboardKind::Code);

  CHECK(Classify(L"C:\\Users\\asep\\file.txt") == ClipboardKind::Path);
  CHECK(Classify(L"\\\\server\\share\\file.txt") == ClipboardKind::Path);

  CHECK(Classify(L"just some ordinary text") == ClipboardKind::Text);
  CHECK(Classify(L"") == ClipboardKind::Text);
  // Trimmed-start semantics: a URL mid-sentence is not a Link, and
  // leading whitespace does not defeat classification.
  CHECK(Classify(L"curl https://example.com") == ClipboardKind::Text);
  CHECK(Classify(L"  https://example.com") == ClipboardKind::Link);
  CHECK(Classify(L"\n\thttps://example.com") == ClipboardKind::Link);
  CHECK(Classify(L"  {\"a\": 1}") == ClipboardKind::Code);
  CHECK(Classify(L"  C:\\Users\\asep\\file.txt") == ClipboardKind::Path);

  CHECK(ClipboardKind::Image != ClipboardKind::Text);
  CHECK(Classify(L"a picture of a cat") == ClipboardKind::Text);
}

TEST_CASE("clipboard: kind labels are the plain words the details footer uses") {
  CHECK_EQ(KindLabel(ClipboardKind::Text), L"Text");
  CHECK_EQ(KindLabel(ClipboardKind::Link), L"Link");
  CHECK_EQ(KindLabel(ClipboardKind::Code), L"Code");
  CHECK_EQ(KindLabel(ClipboardKind::Path), L"Path");
  CHECK_EQ(KindLabel(ClipboardKind::Image), L"Image");
}

TEST_CASE("clipboard: entries carry a classification kind through Push, Load and Rebuild") {
  History history(Limits(10, 1 << 20));
  history.Push(L"https://example.com");
  history.Push(L"C:\\temp\\x.txt");
  history.Push(L"plain words");
  REQUIRE(history.EntryAt(0) != nullptr);
  CHECK(history.EntryAt(0)->kind == ClipboardKind::Text);
  CHECK(history.EntryAt(1)->kind == ClipboardKind::Path);
  CHECK(history.EntryAt(2)->kind == ClipboardKind::Link);

  REQUIRE(history.Remove(0));
  REQUIRE(history.EntryAt(0) != nullptr);
  CHECK(history.EntryAt(0)->kind == ClipboardKind::Path);

  History restored(Limits(10, 1 << 20));
  restored.Load({{L"{\"a\": 1}", 1, false}, {L"hello", 2, false}});
  REQUIRE(restored.EntryAt(0) != nullptr);
  CHECK(restored.EntryAt(0)->kind == ClipboardKind::Code);
  CHECK(restored.EntryAt(1)->kind == ClipboardKind::Text);
}

TEST_CASE("clipboard: preview normalization collapses Unicode whitespace and keeps raw text") {
  CHECK(NormalizePreview(L"a\u00A0\u00A0b") == L"a b");
  CHECK(NormalizePreview(L"\u2003hello\u2003world\u2003") == L"hello world");
  CHECK(NormalizePreview(L"  \r\n line\t\tone \u00A0 two  ") == L"line one two");
  CHECK(NormalizePreview(L"a\u3000\u2028b") == L"a b");

  History history(Limits(500, 1 << 20));
  const std::wstring raw = L"left\u00A0\u2003right";
  REQUIRE(history.Push(raw));
  REQUIRE(history.EntryAt(0) != nullptr);
  CHECK_EQ(history.EntryAt(0)->text, raw);
  CHECK_EQ(std::wstring(history.PreviewAt(0)), L"left right");
}

TEST_CASE("clipboard: relative time labels are stable for known tick deltas") {
  constexpr std::uint64_t tick = 10'000'000;
  constexpr std::uint64_t now = 100'000'000'000'000ull;

  CHECK(RelativeTime(now, now) == L"just now");
  CHECK(RelativeTime(now - 5 * tick, now) == L"just now");
  CHECK(RelativeTime(now - 3 * 60 * tick, now) == L"3 minutes ago");
  CHECK(RelativeTime(now - 1 * 60 * tick, now) == L"1 minute ago");
  CHECK(RelativeTime(now - 2 * 60 * 60 * tick, now) == L"2 hours ago");
  CHECK(RelativeTime(now - 1 * 60 * 60 * tick, now) == L"1 hour ago");
  CHECK(RelativeTime(now - 3 * 24 * 60 * 60 * tick, now) == L"3 days ago");
  CHECK(RelativeTime(now - 1 * 24 * 60 * 60 * tick, now) == L"1 day ago");
  // AV8: one rule for a missing stamp on both surfaces - the row's relative
  // label and the footer's absolute label agree.
  CHECK(tapir::clipboard::AbsoluteTime(0, now) == L"just now");
  CHECK(tapir::clipboard::AbsoluteTime(0, now) == RelativeTime(0, now));
  // Same instant formats as local 12-hour time with AM/PM (AA7.11),
  // whatever the machine timezone.
  const std::wstring sameDay = tapir::clipboard::AbsoluteTime(now, now);
  CHECK(sameDay.size() >= 7U);
  CHECK(sameDay.find(L':') != std::wstring::npos);
  const bool sameMeridiem = sameDay.ends_with(L" AM") || sameDay.ends_with(L" PM");
  CHECK(sameMeridiem);
  // Two days earlier carries the short date prefix ("D Mon h:MM AM/PM").
  const std::wstring older = tapir::clipboard::AbsoluteTime(now - 2 * 24 * 60 * 60 * tick, now);
  CHECK_GE(older.size(), 13U);
  CHECK(older.find(L':') != std::wstring::npos);
  const bool olderMeridiem = older.ends_with(L" AM") || older.ends_with(L" PM");
  CHECK(olderMeridiem);
  CHECK(RelativeTime(now + tick, now) == L"just now");
  // Z8.8: months/years past the day band instead of "400d ago". (A large
  // `now` base: 400 days of ticks exceeds this test's 1e14 base epoch.)
  constexpr std::uint64_t nowLarge = 1'000'000'000'000'000ull;
  CHECK(RelativeTime(nowLarge - 29 * 24 * 60 * 60 * tick, nowLarge) == L"29 days ago");
  CHECK(RelativeTime(nowLarge - 30 * 24 * 60 * 60 * tick, nowLarge) == L"1 month ago");
  CHECK(RelativeTime(nowLarge - 95 * 24 * 60 * 60 * tick, nowLarge) == L"3 months ago");
  CHECK(RelativeTime(nowLarge - 400 * 24 * 60 * 60 * tick, nowLarge) == L"1 year ago");
  CHECK(RelativeTime(nowLarge - 800 * 24 * 60 * 60 * tick, nowLarge) == L"2 years ago");
}

TEST_CASE("clipboard Z8.9: classification uses raw text, not the flattened preview") {
  // Line-start keyword evidence survives only in the RAW text: flattening
  // to the one-line preview buries `def` mid-line with no strong density.
  const std::wstring raw = L"some prose here\ndef f(x):\n    return x";
  CHECK(Classify(raw) == ClipboardKind::Code);
  CHECK(Classify(NormalizePreview(raw)) == ClipboardKind::Text);
  History history(Limits(10, 1 << 20));
  REQUIRE(history.Push(raw, 100));
  REQUIRE(history.EntryAt(0) != nullptr);
  CHECK(history.EntryAt(0)->kind == ClipboardKind::Code);
  // Trailing whitespace/newlines must not defeat single-token path evidence.
  CHECK(Classify(L"src\\main.cpp\n") == ClipboardKind::Path);
}

TEST_CASE("clipboard Z6: capture-follow by entry-text key across Push+Rank (integration)") {
  using tapir::popup::selectionFollowingEntryKey;
  History history(Limits(10, 1 << 20));
  REQUIRE(history.Push(L"alpha entry", 100));
  REQUIRE(history.Push(L"bravo entry", 200));
  REQUIRE(history.Push(L"charlie entry", 300));
  std::array<tapir::fuzzy::Result, 16> results{};
  const auto keysOf = [&]() {
    const std::size_t count = history.Rank(L"", results);
    std::vector<std::wstring_view> keys;
    keys.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
      const Entry* e = history.EntryAt(results[i].index);
      keys.push_back(e != nullptr ? std::wstring_view(e->text) : std::wstring_view{});
    }
    return keys;
  };
  // Entries newest-first: [charlie, bravo, alpha]; bravo selected (pos 1).
  std::vector<std::wstring_view> keys = keysOf();
  REQUIRE_EQ(keys.size(), 3u);
  const std::wstring keyBravo(keys[1]);
  const std::wstring keyCharlieBefore(keys[0]);
  // Capture inserts delta at the front: [delta, charlie, bravo, alpha].
  // Positional follow of index 1 would now land on charlie (the Z6 defect);
  // the text key lands back on bravo at 2.
  REQUIRE(history.Push(L"delta entry", 400));
  keys = keysOf();
  REQUIRE_EQ(keys.size(), 4u);
  CHECK_EQ(selectionFollowingEntryKey(keys, true, keyBravo), 2u);
  CHECK_EQ(selectionFollowingEntryKey(keys, true, keyCharlieBefore), 1u);
  // Dedupe re-copy of bravo moves it to the front (filetime refreshes, text
  // key stays stable): [bravo, delta, charlie, alpha].
  const std::wstring keyDelta(keys[0]);
  REQUIRE(history.Push(L"bravo entry", 500));
  keys = keysOf();
  REQUIRE_EQ(keys.size(), 4u);
  CHECK_EQ(selectionFollowingEntryKey(keys, true, keyDelta), 1u);
  CHECK_EQ(selectionFollowingEntryKey(keys, true, keyBravo), 0u);
  // Gone/fallback behaviour.
  CHECK_EQ(selectionFollowingEntryKey(keys, true, L"not present"), 0u);
  CHECK_EQ(selectionFollowingEntryKey(keys, false, keyBravo), 0u);
}

TEST_CASE("clipboard AA5: hidden multi-capture keeps the first derived key") {
  // While hidden, refreshResults does not run between captures, so
  // results[] indices go stale after the first Push. The follow key is
  // derived ONCE (before the first Push); later captures must not
  // re-derive it from the stale ranking.
  History history(Limits(10, 1 << 20));
  REQUIRE(history.Push(L"alpha entry", 100));
  REQUIRE(history.Push(L"bravo entry", 200));
  REQUIRE(history.Push(L"charlie entry", 300));
  std::array<tapir::fuzzy::Result, 16> results{};
  REQUIRE_EQ(history.Rank(L"", results), 3u);
  // Selected = bravo (result position 1) before going hidden.
  const Entry* bravo = history.EntryAt(results[1].index);
  REQUIRE(bravo != nullptr);
  bool pending = false;
  std::wstring key;
  const auto maybeDerive = [&](std::wstring_view selectedText) {
    if (tapir::popup::captureFollowKeyNeedsDerivation(pending, true,
                                                      selectedText)) {
      key = std::wstring(selectedText);
      pending = true;
    }
  };
  maybeDerive(bravo->text);
  REQUIRE(pending);
  REQUIRE(history.Push(L"delta entry", 400)); // hidden capture 1 (no rank)
  // A stale re-derive would read results[1] = the OLD bravo index, which
  // after the insert names a different entry (simulated here); the
  // pending guard refuses it, keeping the pre-Push key.
  maybeDerive(L"charlie entry");
  REQUIRE(history.Push(L"echo entry", 500)); // hidden capture 2 (no rank)
  maybeDerive(L"delta entry");
  CHECK_EQ(key, L"bravo entry");
  // On show, the consumed-once key lands back on bravo.
  const std::size_t count = history.Rank(L"", results);
  std::vector<std::wstring_view> keys;
  for (std::size_t i = 0; i < count; ++i) {
    const Entry* e = history.EntryAt(results[i].index);
    keys.push_back(e != nullptr ? std::wstring_view(e->text) : std::wstring_view{});
  }
  // [echo, delta, charlie, bravo, alpha]
  CHECK_EQ(tapir::popup::selectionFollowingEntryKey(keys, true, key), 3u);
}

TEST_CASE("clipboard: URLs classify as Link") {
  CHECK(Classify(L"https://example.com/path?q=1") == ClipboardKind::Link);
  CHECK(Classify(L"http://example.com") == ClipboardKind::Link);
  CHECK(Classify(L"www.example.com") == ClipboardKind::Link);
  CHECK(Classify(L"HTTPS://EXAMPLE.COM") == ClipboardKind::Link);
}

TEST_CASE("clipboard: JSON and code-looking text classify as Code") {
  CHECK(Classify(L"{\"name\": \"tapir\", \"ok\": true}") == ClipboardKind::Code);
  CHECK(Classify(L"const answer = 42;") == ClipboardKind::Code);
  CHECK(Classify(L"function greet() { return 1; }") == ClipboardKind::Code);
  CHECK(Classify(L"#include <vector>") == ClipboardKind::Code);
}

TEST_CASE("clipboard: drive and UNC paths classify as Path") {
  CHECK(Classify(L"C:\\Users\\Asep\\file.txt") == ClipboardKind::Path);
  CHECK(Classify(L"D:/build/output") == ClipboardKind::Path);
  CHECK(Classify(L"\\\\server\\share\\folder") == ClipboardKind::Path);
}

TEST_CASE("clipboard Y6: prose mentioning code keywords is not Code") {
  // Bare keyword presence anywhere no longer suffices: line-start keyword
  // with a syntax signal, or strong syntax density, is required.
  CHECK(Classify(L"select the return class, then press enter") == ClipboardKind::Text);
  CHECK(Classify(L"please return the selected item") == ClipboardKind::Text);
  CHECK(Classify(L"select a file and press return") == ClipboardKind::Text);
  CHECK(Classify(L"just some ordinary text") == ClipboardKind::Text);
  // Real-code fixtures stay Code.
  CHECK(Classify(L"const int answer = 42;") == ClipboardKind::Code);
  CHECK(Classify(L"function hello() { return 1; }") == ClipboardKind::Code);
  CHECK(Classify(L"#include <vector>") == ClipboardKind::Code);
  CHECK(Classify(L"{\"a\": 1}") == ClipboardKind::Code);
}

TEST_CASE("clipboard Y7.9: relative paths classify as Path without stealing prose") {
  CHECK(Classify(L"src\\main.cpp") == ClipboardKind::Path);
  CHECK(Classify(L"docs/ui-spec.md") == ClipboardKind::Path);
  CHECK(Classify(L".\\build\\out.exe") == ClipboardKind::Path);
  CHECK(Classify(L"../readme.md") == ClipboardKind::Path);
  CHECK(Classify(L"and/or") == ClipboardKind::Text);
  CHECK(Classify(L"just some ordinary text") == ClipboardKind::Text);
  CHECK(Classify(L"curl https://example.com") == ClipboardKind::Text);
}

TEST_CASE("clipboard: ordinary text classifies as Text and never as Image") {
  CHECK(Classify(L"just some notes about the meeting") == ClipboardKind::Text);
  CHECK(Classify(L"hello world") == ClipboardKind::Text);
  CHECK(Classify(L"") == ClipboardKind::Text);
  CHECK(Classify(L"anything at all") != ClipboardKind::Image);
  CHECK(static_cast<int>(ClipboardKind::Image) == 4);
}

TEST_CASE("clipboard: NormalizePreview collapses Unicode whitespace and trims") {
  CHECK(NormalizePreview(L"a\u00A0\u00A0b\u2003c") == L"a b c");
  CHECK(NormalizePreview(L"\u00A0hello\u2003") == L"hello");
  CHECK(NormalizePreview(L"line one\r\nline\ttwo") == L"line one line two");
  CHECK(NormalizePreview(L"  spaced   out  ") == L"spaced out");
}

TEST_CASE("clipboard: Push keeps raw text while normalizing the preview and setting kind") {
  History history(Limits(10, 1 << 20));
  const std::wstring raw = L"\u00A0https://example.com\u2003path";
  REQUIRE(history.Push(raw, 100));
  const Entry* entry = history.EntryAt(0);
  REQUIRE(entry != nullptr);
  CHECK_EQ(entry->text, raw);
  CHECK_EQ(std::wstring(history.PreviewAt(0)), L"https://example.com path");
  CHECK(entry->kind == ClipboardKind::Link);
}

TEST_CASE("clipboard: Load reclassifies records without changing the persisted format") {
  History history(Limits(10, 1 << 20));
  history.Load({{L"C:\\temp\\file.txt", 1, false}, {L"plain note", 2, true}});
  REQUIRE_EQ(history.Count(), 2u);
  REQUIRE(history.EntryAt(0) != nullptr);
  REQUIRE(history.EntryAt(1) != nullptr);
  CHECK(history.EntryAt(0)->kind == ClipboardKind::Path);
  CHECK(history.EntryAt(1)->kind == ClipboardKind::Text);
  CHECK(history.EntryAt(1)->pinned);

  const tapir::history::Records records = history.ToRecords();
  REQUIRE_EQ(records.size(), 2u);
  CHECK_EQ(records[0].text, L"C:\\temp\\file.txt");
}

TEST_CASE("clipboard: RelativeTime returns stable labels for known tick deltas") {
  constexpr std::uint64_t ticksPerSecond = 10'000'000ull;
  constexpr std::uint64_t now = 100'000'000'000'000ull;

  CHECK(RelativeTime(0, now) == L"just now");
  CHECK(RelativeTime(now + ticksPerSecond, now) == L"just now");
  CHECK(RelativeTime(now - 30 * ticksPerSecond, now) == L"just now");
  CHECK(RelativeTime(now - 3 * 60 * ticksPerSecond, now) == L"3 minutes ago");
  CHECK(RelativeTime(now - 2 * 60 * 60 * ticksPerSecond, now) == L"2 hours ago");
  CHECK(RelativeTime(now - 3 * 24 * 60 * 60 * ticksPerSecond, now) == L"3 days ago");
}

TEST_CASE("clipboard: AG8b minute-granular stamps arm the tick timer") {
  using tapir::clipboard::RelativeTimeMsToNextChange;
  constexpr std::uint64_t ticksPerSecond = 10'000'000ull;
  constexpr std::uint64_t now = 100'000'000'000'000ull;
  // "just now" (unknown/future stamps too) flips at the next full minute.
  CHECK_EQ(RelativeTimeMsToNextChange(0, now), 60'000U);
  CHECK_EQ(RelativeTimeMsToNextChange(now + ticksPerSecond, now), 60'000U);
  CHECK_EQ(RelativeTimeMsToNextChange(now - 2 * ticksPerSecond, now), 58'000U);
  // Age-aligned: a 59.5 s old entry flips in half a second, not at the
  // next wall-clock boundary.
  CHECK_EQ(RelativeTimeMsToNextChange(now - 595 * ticksPerSecond / 10, now), 500U);
  CHECK_EQ(RelativeTimeMsToNextChange(now - 61 * ticksPerSecond, now), 59'000U);
  // Hours/days/months/years only change on coarser boundaries.
  CHECK_EQ(RelativeTimeMsToNextChange(now - 60 * 60 * ticksPerSecond, now), 0U);
  CHECK_EQ(RelativeTimeMsToNextChange(now - 3 * 24 * 60 * 60 * ticksPerSecond, now), 0U);
}
