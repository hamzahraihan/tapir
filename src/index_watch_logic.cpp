#include "index_watch_logic.h"

namespace tapir::indexwatch {
namespace {

constexpr wchar_t AsciiLower(wchar_t c) noexcept {
  return (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c - L'A' + L'a') : c;
}

}  // namespace

bool isShortcutName(std::wstring_view name) noexcept {
  if (name.size() < 4) return false;
  const std::wstring_view ext = name.substr(name.size() - 4);
  return AsciiLower(ext[0]) == L'.' && AsciiLower(ext[1]) == L'l' &&
         AsciiLower(ext[2]) == L'n' && AsciiLower(ext[3]) == L'k';
}

bool isRelevantChange(const FileChange& change) noexcept {
  switch (change.action) {
    case ChangeAction::Added:
    case ChangeAction::Removed:
    case ChangeAction::Modified:
    case ChangeAction::RenamedOld:
    case ChangeAction::RenamedNew:
      return isShortcutName(change.name);
    case ChangeAction::Other:
      return false;
  }
  return false;
}

bool needsRebuild(std::span<const FileChange> changes, bool bufferOverflow) noexcept {
  if (bufferOverflow) return true;
  for (const FileChange& change : changes) {
    if (isRelevantChange(change)) return true;
  }
  return false;
}

std::uint32_t appsFolderDebounceDelayMs(std::uint64_t sinceFirstTriggerMs) noexcept {
  if (sinceFirstTriggerMs >= kAppsFolderBurstCapMs) return 0;
  const std::uint64_t remaining = kAppsFolderBurstCapMs - sinceFirstTriggerMs;
  return remaining < kAppsFolderDebounceMs
             ? static_cast<std::uint32_t>(remaining)
             : kAppsFolderDebounceMs;
}

bool snapshotIsStale(std::uint64_t ageSeconds) noexcept {
  return ageSeconds >= kSnapshotStaleAfterSeconds;
}

std::string formatRebuildLine(std::string_view source, std::size_t appCount,
                              std::uint64_t elapsedMs) {
  std::string line = "index: rebuild (";
  line.append(source);
  line.append(") ");
  line.append(std::to_string(appCount));
  line.append(" apps ");
  line.append(std::to_string(elapsedMs));
  line.append(" ms");
  return line;
}

}  // namespace tapir::indexwatch
