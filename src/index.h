#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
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
               unsigned int notifyMessage, bool feedback = false,
               std::string_view source = "refresh");
  void LoadCached();
  void LoadDemo();
  bool Ready() const;
  std::shared_ptr<const Snapshot> Current() const;
  // AH verifier: the empty-state inputs read under ONE lock (three separate
  // calls could disagree by a frame). buildAge is present only while a build
  // is in flight - a cached-but-empty snapshot does not end the loading story.
  struct LoadStatus {
    bool ready = false;
    std::size_t appCount = 0;
    std::optional<std::chrono::steady_clock::duration> buildAge;
  };
  LoadStatus CurrentLoadStatus() const;
  // Time since the last successful publish, or nullopt when nothing has been
  // published yet. Used for the stale-on-show refresh: packaged (MSIX) installs
  // are not reliably reported by shell notifications.
  std::optional<std::chrono::steady_clock::duration> SnapshotAge() const;
  // AG6: how long the first build has been running without publishing a
  // snapshot (nullopt once Ready or before any Start). Lets the empty-state
  // wording say "still loading" vs "could not load" instead of showing
  // `Loading apps...` forever on a failed build.
  std::optional<std::chrono::steady_clock::duration> BuildAge() const;
  // Why a launch failed: `reason` is empty when the target went away, or
  // holds the Win32 error / HRESULT text when the shell refused.
  struct LaunchResult {
    bool ok = false;
    std::wstring reason;
    // Win32 error / HRESULT behind a refusal (0 on success), so callers can
    // tell a gone target from a refused launch without parsing `reason`.
    std::uint32_t errorCode = 0;
  };
  static LaunchResult Launch(const App& app, HWND owner);
  void RecordLaunch(const App& app);

  // Pure: the curated demo app list. No I/O.
  static std::vector<App> DemoApps();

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
  // True while the worker is building, so a trigger that lands mid-build sets
  // refreshPending_ and runs again after the current build publishes instead of
  // bumping the generation and throwing the in-flight build away.
  bool refreshBuilding_ = false;
  bool refreshStop_ = false;
  std::uint64_t refreshGeneration_ = 0;
  tapir::Settings refreshSettings_;
  HWND refreshNotifyWindow_ = nullptr;
  unsigned int refreshNotifyMessage_ = 0;
  bool refreshFeedback_ = false;
  // Triggering source for the pending/in-flight rebuild, reported in the
  // per-rebuild log line. Set by Refresh; read at build start.
  std::string refreshSource_ = "refresh";
  // Stamped by Publish() under mutex_ so the stale-on-show check is race-free.
  std::optional<std::chrono::steady_clock::time_point> lastPublish_;
  // AG6: when the current build started (set by Start under mutex_);
  // BuildAge reports from here until a snapshot is published.
  std::optional<std::chrono::steady_clock::time_point> buildStarted_;
  // AH verifier: a build is running. A cached snapshot can mark the index
  // ready before the first real build publishes; this keeps BuildAge honest.
  bool buildInFlight_ = false;
  void RefreshWorker();
};

}  // namespace tapir::index
