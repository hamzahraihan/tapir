#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace tapir::util {

// Stable 64-bit FNV-1a hash of a UTF-16 string: a cheap identity for cache
// keys that must compare large text (a 1 MB clipboard entry) without
// copying it. Not cryptographic and O(n) per call - callers combine it with
// the text length and layout width, and accept the astronomically small
// collision risk of a stale cache hit (documented at each use).
inline std::uint64_t textHash(std::wstring_view value) noexcept {
    // AL14: canonical FNV-1a 64-bit offset basis (the previous constant
    // dropped the final digit — verification only, hashing unchanged in
    // shape; cached layouts simply re-key once).
    std::uint64_t hash = 14695981039346656037ull;
    for (const wchar_t ch : value) {
        hash ^= static_cast<std::uint64_t>(static_cast<std::uint16_t>(ch));
        hash *= 1099511628211ull;
    }
    return hash;
}

// The one UTF-16 -> UTF-8 conversion point for text written to logs and for
// filesystem paths. Invalid sequences are replaced, never thrown.
inline std::string wideToUtf8(std::wstring_view value) {
    if (value.empty()) return {};
    const int size = static_cast<int>(value.size());
    const int length = WideCharToMultiByte(CP_UTF8, 0, value.data(), size, nullptr, 0,
                                           nullptr, nullptr);
    if (length <= 0) return {};
    std::string out(static_cast<std::size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(), size, out.data(), length, nullptr,
                        nullptr);
    return out;
}

} // namespace tapir::util
