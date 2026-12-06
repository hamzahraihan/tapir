#include "util/casefold.h"

#include <windows.h>

namespace tapir::util {

namespace {

// ASCII fast path: fold A-Z in place, leave every other code unit untouched.
void FoldAscii(std::wstring_view text, std::wstring& out) {
  out.resize(text.size());
  wchar_t* dest = out.data();
  for (std::size_t i = 0; i < text.size(); ++i) {
    const wchar_t c = text[i];
    dest[i] = (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c + (L'a' - L'A'))
                                       : c;
  }
}

bool IsAllAscii(std::wstring_view text) noexcept {
  for (const wchar_t c : text) {
    if (c > 127) return false;  // unsigned on MSVC, so surrogates included
  }
  return true;
}

// One LCMapStringEx call with the invariant locale. `dest` may be null with
// `destCapacity == 0` to query the required length.
int MapLower(std::wstring_view text, wchar_t* dest, int destCapacity) noexcept {
  return ::LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, text.data(),
                         static_cast<int>(text.size()), dest, destCapacity,
                         nullptr, nullptr, 0);
}

// The API failed for an unexpected reason. Keep the scorer usable by returning
// the input unchanged rather than throwing or truncating.
void CopyUnchanged(std::wstring_view text, std::wstring& out) {
  out.assign(text.data(), text.size());
}

}  // namespace

void CaseFold(std::wstring_view text, std::wstring& out) {
  if (text.empty()) {
    out.clear();
    return;
  }

  if (IsAllAscii(text)) {
    FoldAscii(text, out);
    return;
  }

  // Query the folded length first: `ß` expands to two code units.
  const int needed = MapLower(text, nullptr, 0);
  if (needed <= 0) {
    CopyUnchanged(text, out);
    return;
  }

  out.resize(static_cast<std::size_t>(needed));
  const int written = MapLower(text, out.data(), needed);
  if (written <= 0) {
    CopyUnchanged(text, out);
    return;
  }
  if (static_cast<std::size_t>(written) != out.size()) {
    out.resize(static_cast<std::size_t>(written));
  }
}

}  // namespace tapir::util
