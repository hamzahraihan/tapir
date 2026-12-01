#pragma once

#include <windows.h>

#include <cstddef>
#include <string>
#include <string_view>

namespace tapir::util {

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
