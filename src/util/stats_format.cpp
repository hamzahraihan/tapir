#include "util/stats_format.h"

#include <array>

namespace tapir::util::stats {
namespace {

constexpr wchar_t kSeparator[] = L" \u00b7 ";

} // namespace

std::wstring FormatBytes(std::uint64_t bytes) {
    if (bytes < 1024) return std::to_wstring(bytes) + L" B";

    constexpr std::array<const wchar_t*, 6> kUnits{L"KB", L"MB", L"GB",
                                                    L"TB", L"PB", L"EB"};
    double value = static_cast<double>(bytes);
    std::size_t divisions = 0;
    while (value >= 1024.0 && divisions < kUnits.size()) {
        value /= 1024.0;
        ++divisions;
    }
    std::size_t unit = divisions - 1;

    // Format one decimal without std::swprintf so the result does not depend on
    // the process locale. Round first, then carry into the next unit when the
    // rounded value reaches 1024.0 (for example 1048575 bytes -> 1.0 MB).
    std::uint64_t tenths = static_cast<std::uint64_t>(value * 10.0 + 0.5);
    if (tenths >= 10240 && unit + 1 < kUnits.size()) {
        value /= 1024.0;
        ++unit;
        tenths = static_cast<std::uint64_t>(value * 10.0 + 0.5);
    }
    return std::to_wstring(tenths / 10) + L"." + std::to_wstring(tenths % 10) +
           L" " + kUnits[unit];
}

std::wstring FormatCounts(std::size_t appCount, std::size_t clipboardCount) {
    return L"Indexed apps " + std::to_wstring(appCount) + kSeparator +
           L"Clipboard entries " + std::to_wstring(clipboardCount);
}

std::wstring FormatFiles(std::wstring_view configName, std::wstring_view configSize,
                         std::wstring_view historyName, std::wstring_view historySize) {
    return std::wstring(configName) + L": " + std::wstring(configSize) + kSeparator +
           std::wstring(historyName) + L": " + std::wstring(historySize);
}

} // namespace tapir::util::stats
