#pragma once

#include "config.h"
#include "config_writer.h"

#include <windows.h>

#include <cstddef>
#include <vector>

namespace tapir::settings {

struct Result {
    bool ok = false;
    std::vector<config_writer::Value> values;
};

// Read-only facts captured once when the dialog opens. Clipboard text is never
// part of this; only the entry count is read.
struct Counts {
    std::size_t indexedApps = 0;
    std::size_t clipboardEntries = 0;
};

using DoneCallback = void (*)(const Result& result);

bool open(HWND parent, const Settings& current, const Counts& counts, DoneCallback done);
void close();

} // namespace tapir::settings
