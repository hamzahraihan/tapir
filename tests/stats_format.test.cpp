#include <doctest.h>

#include "util/stats_format.h"

using tapir::util::stats::FormatBytes;
using tapir::util::stats::FormatCounts;
using tapir::util::stats::FormatFiles;
using tapir::util::stats::kMissingFile;

TEST_CASE("FormatBytes uses binary units and one decimal place") {
    CHECK(FormatBytes(0) == L"0 B");
    CHECK(FormatBytes(999) == L"999 B");
    CHECK(FormatBytes(1023) == L"1023 B");
    CHECK(FormatBytes(1024) == L"1.0 KB");
    CHECK(FormatBytes(1536) == L"1.5 KB");
    CHECK(FormatBytes(12 * 1024 + 300) == L"12.3 KB");
    CHECK(FormatBytes(1024 * 1024) == L"1.0 MB");
    CHECK(FormatBytes(5 * 1024 * 1024 + 512 * 1024) == L"5.5 MB");
}

TEST_CASE("FormatCounts reports both counts") {
    CHECK(FormatCounts(42, 15) == L"Indexed apps 42 \u00b7 Clipboard entries 15");
    CHECK(FormatCounts(0, 0) == L"Indexed apps 0 \u00b7 Clipboard entries 0");
}

TEST_CASE("FormatFiles keeps the missing placeholder") {
    CHECK(FormatFiles(L"config.toml", L"12.3 KB", L"history.dat", kMissingFile) ==
          L"config.toml: 12.3 KB \u00b7 history.dat: not created");
}
