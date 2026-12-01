#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace tapir::util::stats {

// Placeholder for a file that is absent or unreadable. Never create a file to
// measure it.
inline constexpr wchar_t kMissingFile[] = L"not created";

// Pure: human-readable byte size with binary units and one decimal place.
// Examples: 0 B, 512 B, 1.0 KB, 12.3 KB, 1.5 MB.
std::wstring FormatBytes(std::uint64_t bytes);

// Pure: one line of counts, e.g. "Indexed apps 42 · Clipboard entries 15".
std::wstring FormatCounts(std::size_t appCount, std::size_t clipboardCount);

// Pure: one line of file sizes, e.g.
// "config.toml: 12.3 KB · history.dat: not created".
std::wstring FormatFiles(std::wstring_view configName, std::wstring_view configSize,
                         std::wstring_view historyName, std::wstring_view historySize);

} // namespace tapir::util::stats
