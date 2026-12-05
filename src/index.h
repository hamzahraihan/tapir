#pragma once

#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "config.h"
#include "fuzzy.h"
#include "launches.h"

#ifndef _WINDEF_
struct HWND__;
using HWND = HWND__*;
#endif

namespace tapir::index {

// Probe-only logging helpers, used by the TAPIR_TIMED_BUILD /
// TAPIR_ICON_PROBE env-gated paths in index.cpp and by tapir::icons in the
// same translation unit. Not part of the shipped API; they read only
// TAPIR_CONFIG_DIR and append to tapir.log when the dir is resolvable.
std::wstring ProbeConfigDir();
void ProbeLog(std::wstring_view line);


namespace detail {
struct AliasRow {
  const wchar_t* foldedName;
  const wchar_t* alias;
};
inline constexpr AliasRow kAliasRows[] = {
    {L"visual studio code", L"vscode"},
    {L"google chrome", L"chr"},
    {L"powershell 7", L"powershell"},
    {L"windows powershell", L"powershell"},
    {L"windows terminal", L"terminal"},
    {L"file explorer", L"explorer"},
};
}  // namespace detail

// Pure lookup: returns the alias for a well-known app display name
// (case-insensitive), or an empty view when the name has none. No I/O, no
// allocation, so it is safe on the per-keystroke path.
inline std::wstring_view AliasFor(std::wstring_view name) noexcept {
  for (const detail::AliasRow& row : detail::kAliasRows) {
    const std::wstring_view foldedName = row.foldedName;
    if (name.size() != foldedName.size()) continue;
    bool match = true;
    for (std::size_t i = 0; i < name.size(); ++i) {
      if (fuzzy::Fold(name[i]) != foldedName[i]) {
        match = false;
        break;
      }
    }
    if (match) return row.alias;
  }
  return {};
}

// The exact Start Menu folders the index enumerates. Resolves both the
// per-user and all-users Programs folders, drops empty paths and duplicates.
std::vector<std::wstring> StartMenuDirectories();

struct App {
  std::wstring name;
  std::wstring key;
  std::wstring folded;
  std::wstring target;
  std::wstring iconKey;
  std::wstring shortLabel;
  std::wstring arguments;
  std::wstring workingDirectory;
  std::wstring aumid;
  std::uint32_t launchCount = 0;
};

struct Snapshot {
  std::wstring storage;
  std::vector<fuzzy::Entry> entries;
  std::vector<App> apps;
};

class Index {
 public:
  Index();
  ~Index();
  Index(const Index&) = delete;
  Index& operator=(const Index&) = delete;
  void Start(const tapir::Settings& settings, HWND notifyWindow,
             unsigned int notifyMessage);
  void Restart(const tapir::Settings& settings, HWND notifyWindow,
               unsigned int notifyMessage);
  void Refresh(const tapir::Settings& settings, HWND notifyWindow,
               unsigned int notifyMessage, bool feedback = false);
  void LoadCached();
  void LoadDemo();
  // Probe-only convenience for the icon-timing demo: load the cached index
  // from TAPIR_CONFIG_DIR when a valid one is present, otherwise fall back
  // to the curated demo apps. Returns true when the real cache was used.
  bool LoadCachedOrDemo();
  bool Ready() const;
  std::shared_ptr<const Snapshot> Current() const;
  static bool Launch(const App& app, HWND owner);
  void RecordLaunch(const App& app);

  // Pure: the curated demo app list. No I/O.
  static std::vector<App> DemoApps();

  // Pure: the ranked icon keys for a query over the given snapshot, in display
  // order. Uses the same fuzzy::Rank as the UI so the probe can prime the
  // exact rows the popup will show. Returns up to `limit` keys.
  static std::vector<std::wstring> RankedIconKeys(
      const Snapshot& snapshot, std::wstring_view query, std::size_t limit);

 private:
   std::thread worker_;
   std::thread restartThread_;
   mutable std::mutex mutex_;
  std::mutex persistMutex_; // serializes cache writes without holding mutex_
  std::shared_ptr<const Snapshot> snapshot_;
    // A newer Start/Restart/Refresh supersedes any in-flight build, so a slow
    // older worker cannot publish results over a newer one.
    std::uint64_t generation_ = 0;
    bool Publish(std::shared_ptr<const Snapshot> built, std::uint64_t generation);
   tapir::launches::Table launchTable_;
   std::wstring launchesPath_;
   std::vector<std::wstring> sources_;
  std::wstring ConfigDir() const;
  std::wstring LaunchesPath() const;
  void LoadLaunches();
  void PersistLaunches();

  std::thread refreshWorker_;
  std::mutex refreshMutex_;
  std::condition_variable refreshCv_;
  bool refreshPending_ = false;
  bool refreshStop_ = false;
  std::uint64_t refreshGeneration_ = 0;
  tapir::Settings refreshSettings_;
  HWND refreshNotifyWindow_ = nullptr;
  unsigned int refreshNotifyMessage_ = 0;
  bool refreshFeedback_ = false;
  void RefreshWorker();
};

}  // namespace tapir::index
