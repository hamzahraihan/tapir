#pragma once

#include <string>
#include <string_view>

// Whole-string case folding for the fuzzy scorer and the index.
//
// `CaseFold` wraps `LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, ...)`.
// The invariant locale is used so the result does not depend on the user's
// regional settings. Input that is entirely ASCII is folded by a plain A–Z
// table with no API call. Empty input produces an empty `out`.
//
// The common case is 1:1 in code units, so `out.size() == text.size()` and the
// folded buffer lines up with the original for match highlighting. A few
// characters are not 1:1 (the German `ß` maps to `ss`, `İ U+0130` maps to
// `i` plus a combining dot). Callers that map positions back into the original
// string must check `out.size() == text.size()`; `fuzzy::Entry::aligned`
// records exactly that.
namespace tapir::util {

// Folds `text` into `out`, resizing `out` as needed. `text` must not alias
// `out`. May allocate.
void CaseFold(std::wstring_view text, std::wstring& out);

}  // namespace tapir::util
