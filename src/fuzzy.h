#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "util/latency_probe.h"

namespace tapir::fuzzy {

// Matched code-unit positions are returned in a fixed array so ranking never
// allocates. Queries longer than this keep the first kMaxMatched positions.
inline constexpr std::size_t kMaxMatched = 64;

struct Entry {
  std::wstring_view name;
  std::wstring_view folded;
  // Case-folded alias (for example "vscode" for Visual Studio Code), or an
  // empty view when the entry has none. Scored with the same
  // case-insensitive exact/prefix rules as the name.
  std::wstring_view alias;
  std::uint32_t launchCount = 0;
};

struct Result {
  // Index into the caller's Entry array, not into the output span passed to Rank.
  std::size_t index = 0;
  int score = 0;
  std::uint32_t launchCount = 0;
  std::size_t nameLength = 0;
  std::size_t matchedCount = 0;
  std::uint32_t matched[kMaxMatched]{};
  // True when the alias exact/prefix bonus contributed more than every
  // name-based component combined. The query matched the alias, not the
  // displayed name, so matchedCount is set to 0 and matched[] must be ignored:
  // the renderer draws a plain title instead of misleading name highlights.
  bool viaAlias = false;
};

// Case folding is per UTF-16 code unit, with an ASCII fast path. Supplementary
// planes and special-case folds are out of scope for v1.
char16_t Fold(char16_t c) noexcept;
void FoldInto(std::wstring_view text, std::wstring& out);

// Returns false when query is not a subsequence of entry.folded.
bool Score(const Entry& entry, std::wstring_view query, Result& out) noexcept;

// Writes at most out.size() results, best first, and returns the count written.
std::size_t Rank(std::span<const Entry> entries, std::wstring_view query,
                 std::span<Result> out, MatchMarks* marks = nullptr) noexcept;

}  // namespace tapir::fuzzy
