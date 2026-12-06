#include "fuzzy.h"

#include <algorithm>
#include <bit>
#include <string_view>

#include "util/casefold.h"

namespace tapir::fuzzy {
namespace {

// Settled scoring table from issue #8 / spec issue #16.
constexpr int kMatchedChar = 10;
constexpr int kStart = 40;
constexpr int kWordStart = 25;
constexpr int kConsecutive = 15;
constexpr int kConsecutiveCap = 45;
constexpr int kGapPenalty = -2;
constexpr int kGapCap = -20;
constexpr int kLeadingPenalty = -1;
constexpr int kLeadingCap = -15;
constexpr int kExact = 200;
constexpr int kPrefix = 100;
constexpr int kAliasExact = 150;
constexpr int kAliasPrefix = 70;
constexpr int kLaunchCap = 300;
constexpr int kMinScore = 30;
constexpr int kSparsePenaltyPerChar = -4;
constexpr int kMaxWordStartTotal = 50;
constexpr int kUnmatchedWordPenalty = -20;
constexpr int kMaxUnmatchedWordPenalty = -60;

bool IsSeparator(char16_t c) noexcept {
  return c == L' ' || c == L'-' || c == L'_' || c == L'.';
}

bool IsDigit(char16_t c) noexcept { return c >= L'0' && c <= L'9'; }
bool IsUpper(char16_t c) noexcept { return c >= L'A' && c <= L'Z'; }
bool IsLower(char16_t c) noexcept { return c >= L'a' && c <= L'z'; }

bool IsWordStart(std::wstring_view name, std::size_t i) noexcept {
  if (i == 0) return false;
  const char16_t current = name[i];
  if (IsDigit(current) || IsSeparator(current)) return false;
  const char16_t previous = name[i - 1];
  return IsSeparator(previous) || (IsUpper(current) && IsLower(previous));
}

int LaunchBoost(std::uint32_t launchCount) noexcept {
  if (launchCount == 0) return 0;
  const auto levels = std::bit_width(static_cast<std::uint64_t>(launchCount) + 1) - 1;
  return std::min(kLaunchCap, static_cast<int>(30 * levels));
}

// `foldedQuery` is already case-folded; these compare it character-by-
// character against `folded` (or `entry.alias`) with no further folding.
bool EqualsFolded(std::wstring_view folded, std::wstring_view foldedQuery) noexcept {
  if (folded.size() != foldedQuery.size()) return false;
  for (std::size_t i = 0; i < folded.size(); ++i) {
    if (folded[i] != foldedQuery[i]) return false;
  }
  return true;
}

bool StartsWithFolded(std::wstring_view folded, std::wstring_view foldedQuery) noexcept {
  if (folded.size() <= foldedQuery.size()) return false;
  for (std::size_t i = 0; i < foldedQuery.size(); ++i) {
    if (folded[i] != foldedQuery[i]) return false;
  }
  return true;
}

bool CanMatchRest(std::wstring_view folded, std::wstring_view foldedQuery,
                  std::size_t queryIndex, std::size_t from) noexcept {
  for (std::size_t i = from; i < folded.size() && queryIndex < foldedQuery.size(); ++i) {
    if (folded[i] == foldedQuery[queryIndex]) ++queryIndex;
  }
  return queryIndex == foldedQuery.size();
}

int CountUnmatchedWords(std::wstring_view name, const Result& out,
                        int& wordCount) noexcept {
  wordCount = 0;
  int unmatched = 0;
  bool inWord = false;
  bool hasMatch = false;
  std::size_t next = 0;
  for (std::size_t i = 0; i < name.size(); ++i) {
    bool matchedHere = false;
    if (next < out.matchedCount && out.matched[next] == i) {
      matchedHere = true;
      ++next;
    }
    if (IsSeparator(name[i])) {
      if (inWord) {
        ++wordCount;
        if (!hasMatch) ++unmatched;
        inWord = false;
        hasMatch = false;
      }
      continue;
    }
    inWord = true;
    if (matchedHere) hasMatch = true;
  }
  if (inWord) {
    ++wordCount;
    if (!hasMatch) ++unmatched;
  }
  return unmatched;
}

bool Better(const Result& a, const Result& b) noexcept {
  if (a.score != b.score) return a.score > b.score;
  if (a.launchCount != b.launchCount) return a.launchCount > b.launchCount;
  if (a.nameLength != b.nameLength) return a.nameLength < b.nameLength;
  return a.index < b.index;
}

bool NameLess(std::wstring_view a, std::wstring_view b) noexcept {
  const std::size_t common = std::min(a.size(), b.size());
  for (std::size_t i = 0; i < common; ++i) {
    const char16_t left = Fold(a[i]);
    const char16_t right = Fold(b[i]);
    if (left != right) return left < right;
  }
  return a.size() < b.size();
}

// An empty query scores only by launch count, so every unlaunched entry is a
// tie. Rank still has to put some order on that tail; name order makes browsing
// the whole list below the Frequent group read predictably.
void SortUnlaunchedTail(std::span<const Entry> entries,
                        std::span<Result> results) noexcept {
  std::size_t first = 0;
  while (first < results.size() && results[first].launchCount != 0) ++first;
  std::sort(results.begin() + static_cast<std::ptrdiff_t>(first), results.end(),
            [entries](const Result& a, const Result& b) {
              const std::wstring_view left = entries[a.index].name;
              const std::wstring_view right = entries[b.index].name;
              if (NameLess(left, right)) return true;
              if (NameLess(right, left)) return false;
              return a.index < b.index;
            });
}

}  // namespace

char16_t Fold(char16_t c) noexcept {
  if (c >= L'A' && c <= L'Z') return static_cast<char16_t>(c + (L'a' - L'A'));
  if (c < 128) return c;
  if ((c >= 0x00C0 && c <= 0x00D6) || (c >= 0x00D8 && c <= 0x00DE)) {
    return static_cast<char16_t>(c + 32);
  }
  if (c >= 0x0100 && c <= 0x012E && (c & 1) == 0) return static_cast<char16_t>(c + 1);
  if ((c >= 0x0391 && c <= 0x03A1) || (c >= 0x03A3 && c <= 0x03AB)) {
    return static_cast<char16_t>(c + 32);
  }
  if (c >= 0x0410 && c <= 0x042F) return static_cast<char16_t>(c + 32);
  return c;
}

void FoldInto(std::wstring_view text, std::wstring& out) {
  util::CaseFold(text, out);
}

bool Score(const Entry& entry, std::wstring_view query, Result& out) noexcept {
  out.score = 0;
  out.launchCount = entry.launchCount;
  out.nameLength = entry.name.size();
  out.matchedCount = 0;
  out.viaAlias = false;

  const std::wstring_view folded = entry.folded;
  std::size_t firstMatch = folded.size();
  std::size_t previousMatch = 0;
  std::size_t searchFrom = 0;
  int gapTotal = 0;
  int consecutiveTotal = 0;
  int wordStartTotal = 0;

  // `query` is pre-folded: no per-char Fold call here.
  // When the entry is not index-aligned (folded.size() != name.size()),
  // matched positions would point into the folded buffer, not into `name`,
  // so zero the matched count and treat the result as alias-like (plain title).
  const bool canRecordPositions = entry.aligned;

  for (std::size_t queryIndex = 0; queryIndex < query.size(); ++queryIndex) {
    std::size_t fallback = folded.size();
    std::size_t wordStart = folded.size();
    for (std::size_t i = searchFrom; i < folded.size(); ++i) {
      if (folded[i] != query[queryIndex]) continue;
      if (!CanMatchRest(folded, query, queryIndex + 1, i + 1)) continue;
      if (fallback == folded.size()) fallback = i;
      if (IsWordStart(entry.name, i)) {
        wordStart = i;
        break;
      }
    }
    const std::size_t match = wordStart != folded.size() ? wordStart : fallback;
    if (match == folded.size()) {
      out.matchedCount = 0;
      return false;
    }

    if (canRecordPositions && out.matchedCount < kMaxMatched) {
      out.matched[out.matchedCount] = static_cast<std::uint32_t>(match);
      ++out.matchedCount;
    }

    if (queryIndex == 0) {
      firstMatch = match;
    } else {
      gapTotal += static_cast<int>(match - previousMatch - 1);
      if (match == previousMatch + 1) {
        consecutiveTotal = std::min(kConsecutiveCap, consecutiveTotal + kConsecutive);
      }
    }
    if (IsWordStart(entry.name, match)) {
      wordStartTotal = std::min(kMaxWordStartTotal, wordStartTotal + kWordStart);
    }
    previousMatch = match;
    searchFrom = match + 1;
  }

  if (firstMatch == 0) out.score += kStart;
  out.score += wordStartTotal;
  out.score += static_cast<int>(query.size()) * kMatchedChar;
  out.score += consecutiveTotal;
  out.score += std::max(kGapCap, static_cast<int>(std::min(0, gapTotal * kGapPenalty)));
  if (canRecordPositions && query.size() >= 3 && out.matchedCount != 0) {
    const std::size_t span = previousMatch - firstMatch + 1;
    out.score += kSparsePenaltyPerChar * static_cast<int>(span - query.size());
    int wordCount = 0;
    const int unmatched = CountUnmatchedWords(entry.name, out, wordCount);
    const bool letterPerWord = wordCount > static_cast<int>(query.size());
    if (letterPerWord) {
      out.score += std::max(kMaxUnmatchedWordPenalty, kUnmatchedWordPenalty * unmatched);
    }
  }
  if (firstMatch != folded.size()) {
    out.score += std::max(kLeadingCap, static_cast<int>(firstMatch) * kLeadingPenalty);
  }
  if (query.empty()) {
    // No ordinary components; exact/prefix bonuses do not apply to an empty query.
  } else if (EqualsFolded(folded, query)) {
    out.score += kExact;
  } else if (StartsWithFolded(folded, query)) {
    out.score += kPrefix;
  }
  out.score += LaunchBoost(entry.launchCount);
  int aliasBonus = 0;
  if (!entry.alias.empty() && !query.empty()) {
    if (EqualsFolded(entry.alias, query)) aliasBonus = kAliasExact;
    else if (StartsWithFolded(entry.alias, query)) aliasBonus = kAliasPrefix;
  }
  if (aliasBonus != 0) {
    const bool dominant = aliasBonus > out.score;
    out.score += aliasBonus;
    if (dominant) {
      out.viaAlias = true;
      out.matchedCount = 0;
    }
  }
  if (!canRecordPositions) out.matchedCount = 0;
  return true;
}

std::size_t Rank(std::span<const Entry> entries, std::wstring_view query,
                 std::span<Result> out, MatchMarks* marks) noexcept {
  if (out.empty()) return 0;

  long long scoreNs = 0;
  long long selectNs = 0;
  std::size_t count = 0;
  for (std::size_t i = 0; i < entries.size(); ++i) {
    Result candidate;
    const auto scoreStart = marks != nullptr
        ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    const bool matched = Score(entries[i], query, candidate);
    if (marks != nullptr) {
      scoreNs += std::chrono::duration_cast<std::chrono::nanoseconds>(
                     std::chrono::steady_clock::now() - scoreStart).count();
    }
    if (!matched) continue;
    if (!query.empty() && candidate.score < kMinScore) continue;
    candidate.index = i;

    const auto selectStart = marks != nullptr
        ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    if (count == out.size() && !Better(candidate, out[count - 1])) continue;
    std::size_t position = std::min(count, out.size() - 1);
    while (position > 0 && Better(candidate, out[position - 1])) {
      out[position] = out[position - 1];
      --position;
    }
    out[position] = candidate;
    if (count < out.size()) ++count;
    if (marks != nullptr) {
      selectNs += std::chrono::duration_cast<std::chrono::nanoseconds>(
                      std::chrono::steady_clock::now() - selectStart).count();
    }
  }
  if (query.empty() && count > 1) {
    SortUnlaunchedTail(entries, out.first(count));
  }
  if (marks != nullptr) {
    marks->scoreUs += scoreNs / 1000;
    marks->selectUs += selectNs / 1000;
  }
  return count;
}

}  // namespace tapir::fuzzy
