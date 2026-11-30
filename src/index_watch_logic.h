#pragma once

#include <cstdint>
#include <span>
#include <string_view>

namespace tapir::indexwatch {

enum class ChangeAction { Added, Removed, Modified, RenamedOld, RenamedNew, Other };

struct FileChange {
  ChangeAction action;
  std::wstring_view name;
};

inline constexpr std::uint32_t kIndexRebuildDebounceMs = 300;

bool isShortcutName(std::wstring_view name) noexcept;

bool isRelevantChange(const FileChange& change) noexcept;

bool needsRebuild(std::span<const FileChange> changes, bool bufferOverflow) noexcept;

}  // namespace tapir::indexwatch
