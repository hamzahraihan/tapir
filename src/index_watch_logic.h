#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace tapir::indexwatch {

enum class ChangeAction { Added, Removed, Modified, RenamedOld, RenamedNew, Other };

struct FileChange {
  ChangeAction action;
  std::wstring_view name;
};

inline constexpr std::uint32_t kIndexRebuildDebounceMs = 300;

// The shell:AppsFolder notification path needs a longer debounce than the
// Start-menu watcher: a re-enumeration costs about a second of background shell
// work and an install emits a burst (docs/research/appsfolder-notifications.md
// sections 4 and 6).
inline constexpr std::uint32_t kAppsFolderDebounceMs = 800;

// A burst may not delay the rebuild past this point, measured from the first
// notification of the burst, or a long install would restart the timer forever.
inline constexpr std::uint32_t kAppsFolderBurstCapMs = 2000;

// Delay to arm for a trigger arriving `sinceFirstTriggerMs` after the first
// trigger of the current burst. Returns 0 once the burst cap is reached, which
// tells the caller to let the pending rebuild run instead of restarting it.
std::uint32_t appsFolderDebounceDelayMs(std::uint64_t sinceFirstTriggerMs) noexcept;

// Packaged (MSIX) installs are not reliably reported by shell notifications
// (docs/research/appsfolder-notifications.md section 5), so opening the popup
// refreshes a snapshot older than this. A rebuild costs about a second, hence
// minutes rather than seconds.
inline constexpr std::uint32_t kSnapshotStaleAfterSeconds = 5 * 60;

// True when a snapshot `ageSeconds` old should be refreshed on show.
bool snapshotIsStale(std::uint64_t ageSeconds) noexcept;

bool isShortcutName(std::wstring_view name) noexcept;

bool isRelevantChange(const FileChange& change) noexcept;

bool needsRebuild(std::span<const FileChange> changes, bool bufferOverflow) noexcept;

// One line per completed rebuild, e.g.
// "index: rebuild (appsfolder) 412 apps 780 ms". `source` names what
// triggered the rebuild; `appCount` is the published index size; `elapsedMs`
// is the measured rebuild duration. No trailing newline.
std::string formatRebuildLine(std::string_view source, std::size_t appCount,
                              std::uint64_t elapsedMs);

}  // namespace tapir::indexwatch
