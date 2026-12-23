#include "index.h"

#include "diagnostics.h"
#include "icons.h"
#include "index_cache.h"
#include "index_watch_logic.h"
#include "util/config_path.h"
#include "util/text.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <objbase.h>
#include <propsys.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <wrl/client.h>

#define INITGUID
#include <propkeydef.h>
#undef INITGUID

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <malloc.h>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <windows.h>

#include "config.h"

using Microsoft::WRL::ComPtr;

DEFINE_PROPERTYKEY(kTapirAppUserModelId, 0x9F4C2855, 0x9F79, 0x4B39, 0xA8, 0xD0,
                   0xE1, 0xD4, 0x2D, 0xE1, 0xD5, 0xF3, 5);

namespace tapir::index {
namespace {

class ComInitializer {
 public:
  ComInitializer() {
    const HRESULT hr = ::CoInitializeEx(
        nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    owns_ = hr == S_OK;
  }
  ~ComInitializer() {
    if (owns_) ::CoUninitialize();
  }
  ComInitializer(const ComInitializer&) = delete;
  ComInitializer& operator=(const ComInitializer&) = delete;

 private:
  bool owns_ = false;
};

// Shell PIDL pointer typedefs carry __unaligned; preserve it in the owner.
using PidlItem = std::remove_pointer_t<PIDLIST_ABSOLUTE>;
struct PidlDeleter {
  void operator()(PidlItem* pidl) const noexcept {
    if (pidl != nullptr) ::ILFree(pidl);
  }
};
using Pidl = std::unique_ptr<PidlItem, PidlDeleter>;

struct CoTaskDeleter {
  void operator()(void* memory) const noexcept { ::CoTaskMemFree(memory); }
};
using CoTaskString = std::unique_ptr<wchar_t, CoTaskDeleter>;

struct FindCloser {
  void operator()(void* handle) const noexcept {
    if (handle != nullptr && handle != INVALID_HANDLE_VALUE) ::FindClose(handle);
  }
};
using FindHandle = std::unique_ptr<void, FindCloser>;

std::wstring Lower(std::wstring_view text) {
  std::wstring result;
  fuzzy::FoldInto(text, result);
  return result;
}

std::wstring AumidDedupeKey(std::wstring_view aumid) {
  return L"aumid:" + Lower(aumid);
}

std::wstring PathDedupeKey(std::wstring_view path, std::wstring_view arguments) {
  return L"path:" + Lower(path) + L"|" + Lower(arguments);
}

bool SourceEnabled(const tapir::Settings& settings, std::wstring_view source) {
  const std::wstring wanted = Lower(source);
  for (const std::wstring& configured : settings.index.sources) {
    if (Lower(configured) == wanted) return true;
  }
  return false;
}

bool HasLnkExtension(std::wstring_view name) {
  if (name.size() < 4) return false;
  return Lower(name.substr(name.size() - 4)) == L".lnk";
}

std::wstring ShortcutName(std::wstring_view path) {
  const std::size_t separator = path.find_last_of(L"\\/");
  const std::size_t begin =
      separator == std::wstring_view::npos ? 0 : separator + 1;
  std::wstring name(path.substr(begin));
  const std::size_t dot = name.find_last_of(L'.');
  if (dot != std::wstring::npos) name.resize(dot);
  return name;
}

std::wstring DisplayName(IShellFolder* folder, PCUITEMID_CHILD child) {
  STRRET description{};
  if (FAILED(folder->GetDisplayNameOf(child, SHGDN_NORMAL, &description))) {
    return {};
  }
  wchar_t buffer[MAX_PATH]{};
  if (FAILED(::StrRetToBufW(&description, child, buffer,
                            static_cast<UINT>(MAX_PATH)))) {
    return {};
  }
  return std::wstring(buffer);
}

std::wstring ReadAumid(PCIDLIST_ABSOLUTE pidl) {
  ComPtr<IPropertyStore> store;
  if (FAILED(::SHGetPropertyStoreFromIDList(
          pidl, GPS_DEFAULT, IID_PPV_ARGS(store.GetAddressOf())))) {
    return {};
  }
  PROPVARIANT value{};
  std::wstring aumid;
  if (SUCCEEDED(store->GetValue(kTapirAppUserModelId, &value)) &&
      value.vt == VT_LPWSTR && value.pwszVal != nullptr) {
    aumid = value.pwszVal;
  }
  ::PropVariantClear(&value);
  return aumid;
}

void CollectAppsFolder(std::vector<App>& apps,
                       std::unordered_set<std::wstring>& seen,
                       std::unordered_set<std::wstring>& seenNames) {
  PIDLIST_ABSOLUTE rawRoot = nullptr;
  if (FAILED(::SHGetKnownFolderIDList(FOLDERID_AppsFolder, KF_FLAG_DEFAULT,
                                      nullptr, &rawRoot))) {
    return;
  }
  Pidl root(rawRoot);

  ComPtr<IShellFolder> desktop;
  if (FAILED(::SHGetDesktopFolder(desktop.GetAddressOf()))) return;
  ComPtr<IShellFolder> folder;
  if (FAILED(desktop->BindToObject(root.get(), nullptr,
                                   IID_PPV_ARGS(folder.GetAddressOf())))) {
    return;
  }
  ComPtr<IEnumIDList> children;
  if (folder->EnumObjects(nullptr, SHCONTF_NONFOLDERS,
                          children.GetAddressOf()) != S_OK) {
    return;
  }

  PITEMID_CHILD rawChild = nullptr;
  ULONG fetched = 0;
  while (children->Next(1, &rawChild, &fetched) == S_OK && fetched == 1 &&
         rawChild != nullptr) {
    Pidl child(rawChild);
    rawChild = nullptr;
    fetched = 0;

    Pidl absolute(::ILCombine(root.get(), child.get()));
    if (!absolute) continue;

    const std::wstring aumid = ReadAumid(absolute.get());
    if (aumid.empty()) continue;

    App app;
    app.aumid = aumid;
    app.target = L"shell:AppsFolder\\" + app.aumid;
    app.iconKey = app.target;
    app.shortLabel = L"AppsFolder";
    app.name = DisplayName(folder.Get(), child.get());
    if (app.name.empty()) app.name = app.aumid;
    const std::wstring dedupeKey = AumidDedupeKey(aumid);
    app.key = dedupeKey;
    if (!seen.insert(dedupeKey).second) continue;
    if (!seenNames.insert(Lower(app.name)).second) continue;
    apps.push_back(std::move(app));
  }
  if (rawChild != nullptr) ::ILFree(rawChild);
}

void FindLinks(const std::wstring& directory, std::vector<std::wstring>& links) {
  const std::wstring pattern = directory + L"\\*";
  WIN32_FIND_DATAW data{};
  HANDLE rawFind = ::FindFirstFileW(pattern.c_str(), &data);
  if (rawFind == INVALID_HANDLE_VALUE) return;
  FindHandle find(rawFind);

  do {
    const std::wstring_view entryName(data.cFileName);
    if (entryName == L"." || entryName == L"..") continue;
    const std::wstring full = directory + L"\\" + std::wstring(entryName);
    if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
      if ((data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0) {
        FindLinks(full, links);
      }
    } else if (HasLnkExtension(entryName)) {
      links.push_back(full);
    }
  } while (::FindNextFileW(find.get(), &data) != FALSE);
}

void AddShortcut(const std::wstring& path, std::vector<App>& apps,
                  std::unordered_set<std::wstring>& seen,
                  std::unordered_set<std::wstring>& seenNames) {
  ComPtr<IShellLinkW> link;
  if (FAILED(::CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(link.GetAddressOf())))) {
    return;
  }
  ComPtr<IPersistFile> file;
  if (FAILED(link.As(&file)) || FAILED(file->Load(path.c_str(), STGM_READ))) {
    return;
  }

  wchar_t rawTarget[MAX_PATH]{};
  if (FAILED(link->GetPath(rawTarget, MAX_PATH, nullptr, 0)) ||
      rawTarget[0] == L'\0') {
    return;
  }

  App app;
  app.name = ShortcutName(path);
  app.target = rawTarget;
  app.iconKey = path;
  app.shortLabel = L"Start Menu";

  wchar_t buffer[MAX_PATH]{};
  if (SUCCEEDED(link->GetArguments(buffer, MAX_PATH))) app.arguments = buffer;
  if (SUCCEEDED(link->GetWorkingDirectory(buffer, MAX_PATH))) {
    app.workingDirectory = buffer;
  }

  PIDLIST_ABSOLUTE rawTargetPidl = nullptr;
  if (SUCCEEDED(link->GetIDList(&rawTargetPidl)) && rawTargetPidl != nullptr) {
    Pidl targetPidl(rawTargetPidl);
    app.aumid = ReadAumid(targetPidl.get());
  }

  const std::wstring key = app.aumid.empty()
                               ? PathDedupeKey(app.target, app.arguments)
                               : AumidDedupeKey(app.aumid);
  app.key = key;
  if (!seen.insert(key).second) return;
  if (app.name.empty()) app.name = app.target;
  // Many Start Menu links carry no AUMID, so their target key cannot match the
  // AppsFolder entry for the same app; the display name is the fallback key.
  if (!seenNames.insert(Lower(app.name)).second) return;
  apps.push_back(std::move(app));
}

void CollectStartMenu(std::vector<App>& apps,
                       std::unordered_set<std::wstring>& seen,
                       std::unordered_set<std::wstring>& seenNames) {
  for (const std::wstring& directory : StartMenuDirectories()) {
    std::vector<std::wstring> links;
    FindLinks(directory, links);
    for (const std::wstring& link : links) AddShortcut(link, apps, seen, seenNames);
  }
}

void FinalizeSnapshot(Snapshot& snapshot) {
  constexpr std::size_t kNoAlias = std::size_t(-1);
  std::size_t total = 0;
  for (App& app : snapshot.apps) {
    fuzzy::FoldInto(app.name, app.folded);
    total += app.name.size() + app.folded.size() + AliasFor(app.name).size();
  }

  snapshot.storage.reserve(total);
  std::vector<std::size_t> nameOffsets;
  std::vector<std::size_t> foldedOffsets;
  std::vector<std::size_t> aliasOffsets;
  nameOffsets.reserve(snapshot.apps.size());
  foldedOffsets.reserve(snapshot.apps.size());
  aliasOffsets.reserve(snapshot.apps.size());
  for (const App& app : snapshot.apps) {
    nameOffsets.push_back(snapshot.storage.size());
    snapshot.storage.append(app.name);
    foldedOffsets.push_back(snapshot.storage.size());
    snapshot.storage.append(app.folded);
    // Store the folded alias in storage and point Entry::alias at it.
    const std::wstring_view alias = AliasFor(app.name);
    if (alias.empty()) {
      aliasOffsets.push_back(kNoAlias);
    } else {
      aliasOffsets.push_back(snapshot.storage.size());
      std::wstring foldedAlias;
      fuzzy::FoldInto(alias, foldedAlias);
      snapshot.storage.append(foldedAlias);
    }
  }

  // Views are created only after every append is complete: a growing wstring
  // can reallocate (and SSO storage moves with it), invalidating earlier views.
  snapshot.entries.reserve(snapshot.apps.size());
  for (std::size_t i = 0; i < snapshot.apps.size(); ++i) {
    const App& app = snapshot.apps[i];
    fuzzy::Entry entry{
        std::wstring_view(snapshot.storage.data() + nameOffsets[i],
                          app.name.size()),
        std::wstring_view(snapshot.storage.data() + foldedOffsets[i],
                          app.folded.size()),
        {},
        app.launchCount,
        app.folded.size() == app.name.size()};
    if (aliasOffsets[i] != kNoAlias) {
      entry.alias = std::wstring_view(snapshot.storage.data() + aliasOffsets[i],
                                      AliasFor(app.name).size());
    }
    snapshot.entries.push_back(std::move(entry));
  }

  // The folded copies now live in snapshot.storage behind the Entry views
  // above. App::folded is never read after this point (RebuildSnapshot
  // re-folds from name), so release it instead of retaining a second copy
  // of every app name for the lifetime of the snapshot.
  for (App& app : snapshot.apps) {
    std::wstring released;
    app.folded.swap(released);
  }
}

void ApplyCounts(Snapshot& snapshot, const tapir::launches::Table& table) {
  std::unordered_map<std::wstring, std::uint32_t> counts;
  counts.reserve(table.size());
  for (const auto& record : table) counts[record.key] = record.count;
  for (App& app : snapshot.apps) {
    const auto it = counts.find(app.key);
    app.launchCount = it == counts.end() ? 0 : it->second;
  }
}

std::shared_ptr<const Snapshot> BuildSnapshot(const tapir::Settings& settings,
                                             const tapir::launches::Table& table) {
  Snapshot snapshot;

  std::unordered_set<std::wstring> seen;
  std::unordered_set<std::wstring> seenNames;
  if (SourceEnabled(settings, L"appsfolder")) {
    CollectAppsFolder(snapshot.apps, seen, seenNames);
  }
  if (SourceEnabled(settings, L"startmenu")) {
    CollectStartMenu(snapshot.apps, seen, seenNames);
  }

  // Apply persisted launch counts by stable key.
  ApplyCounts(snapshot, table);

  FinalizeSnapshot(snapshot);
  return std::make_shared<Snapshot>(std::move(snapshot));
}

std::shared_ptr<const Snapshot> RebuildSnapshot(const Snapshot& base,
                                               const tapir::launches::Table& table) {
  Snapshot snapshot;
  snapshot.apps = base.apps;

  ApplyCounts(snapshot, table);

  FinalizeSnapshot(snapshot);
  return std::make_shared<Snapshot>(std::move(snapshot));
}

std::wstring CachePath() {
  return (std::filesystem::path(util::config::directory()) / L"index.cache").wstring();
}

void Persist(const Snapshot& snapshot) {
  std::vector<index_cache::Record> records;
  records.reserve(snapshot.apps.size());
  for (const App& app : snapshot.apps) {
    index_cache::Record record;
    record.name = app.name;
    record.key = app.key;
    record.target = app.target;
    record.shortLabel = app.shortLabel;
    record.arguments = app.arguments;
    record.workingDirectory = app.workingDirectory;
    record.aumid = app.aumid;
    record.iconKey = app.iconKey;
    record.launchCount = app.launchCount;
    records.push_back(std::move(record));
  }
  const std::string bytes = index_cache::Encode(records);
  const std::wstring path = CachePath();
  const std::wstring temp = path + L".tmp";
  {
    std::ofstream file(temp, std::ios::binary | std::ios::trunc);
    if (!file) {
      diagnostics::append(util::config::logPath(), "index cache write failed");
      return;
    }
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!file) {
      diagnostics::append(util::config::logPath(), "index cache write failed");
      return;
    }
  }
  if (MoveFileExW(temp.c_str(), path.c_str(),
                  MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == FALSE) {
    diagnostics::append(util::config::logPath(), "index cache replace failed");
  }
}

}  // namespace

std::vector<std::wstring> StartMenuDirectories() {
  const KNOWNFOLDERID* folders[] = {&FOLDERID_Programs,
                                    &FOLDERID_CommonPrograms};
  std::vector<std::wstring> directories;
  directories.reserve(2);
  std::unordered_set<std::wstring> seen;
  for (const KNOWNFOLDERID* folder : folders) {
    PWSTR rawPath = nullptr;
    if (FAILED(::SHGetKnownFolderPath(*folder, KF_FLAG_DEFAULT, nullptr,
                                      &rawPath))) {
      continue;
    }
    CoTaskString path(rawPath);
    if (path.get() == nullptr || path.get()[0] == L'\0') continue;
    const std::wstring directory(path.get());
    if (seen.insert(Lower(directory)).second) directories.push_back(directory);
  }
  return directories;
}

Index::Index() = default;

Index::~Index() {
  {
    std::lock_guard<std::mutex> lock(refreshMutex_);
    refreshStop_ = true;
  }
  refreshCv_.notify_all();
  if (restartThread_.joinable()) restartThread_.join();
  if (worker_.joinable()) worker_.join();
  if (refreshWorker_.joinable()) refreshWorker_.join();
}

void Index::LoadCached() {
  std::error_code error;
  const std::uintmax_t size = std::filesystem::file_size(CachePath(), error);
  if (error || size > 16u * 1024u * 1024u) return;
  std::ifstream file(CachePath(), std::ios::binary);
  if (!file) return;
  const std::string bytes{std::istreambuf_iterator<char>(file),
                          std::istreambuf_iterator<char>()};
  std::vector<index_cache::Record> records;
  if (!index_cache::Decode(bytes, records)) {
    diagnostics::append(util::config::logPath(), "index cache ignored");
    return;
  }
  Snapshot snapshot;
  snapshot.apps.reserve(records.size());
  for (const index_cache::Record& record : records) {
    App app;
    app.name = record.name;
    app.key = record.key;
    app.target = record.target;
    app.shortLabel = record.shortLabel;
    app.arguments = record.arguments;
    app.workingDirectory = record.workingDirectory;
    app.aumid = record.aumid;
    app.iconKey = record.iconKey;
    app.launchCount = record.launchCount;
    snapshot.apps.push_back(std::move(app));
  }
  FinalizeSnapshot(snapshot);
  std::lock_guard<std::mutex> lock(mutex_);
  snapshot_ = std::make_shared<Snapshot>(std::move(snapshot));
}

bool Index::Ready() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return snapshot_ != nullptr;
}

std::optional<std::chrono::steady_clock::duration> Index::SnapshotAge() const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!lastPublish_.has_value()) return std::nullopt;
  return std::chrono::steady_clock::now() - *lastPublish_;
}

std::optional<std::chrono::steady_clock::duration> Index::BuildAge() const {
  std::lock_guard<std::mutex> lock(mutex_);
  // AH verifier: a cached snapshot no longer ends the loading story - only
  // a published build does (buildInFlight_ clears in Publish).
  if (!buildInFlight_ || !buildStarted_.has_value()) return std::nullopt;
  return std::chrono::steady_clock::now() - *buildStarted_;
}

Index::LoadStatus Index::CurrentLoadStatus() const {
  std::lock_guard<std::mutex> lock(mutex_);
  LoadStatus status;
  status.ready = snapshot_ != nullptr;
  status.appCount = snapshot_ != nullptr ? snapshot_->apps.size() : 0;
  if (buildInFlight_ && buildStarted_.has_value()) {
    status.buildAge = std::chrono::steady_clock::now() - *buildStarted_;
  }
  return status;
}

void Index::Start(const tapir::Settings& settings, HWND notifyWindow,
                  unsigned int notifyMessage) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (worker_.joinable()) return;
  ++generation_;
  buildStarted_ = std::chrono::steady_clock::now();
  buildInFlight_ = true;
  const std::uint64_t generation = generation_;
  sources_ = settings.index.sources;
  launchesPath_ = LaunchesPath();
  LoadLaunches();
  const tapir::launches::Table tableCopy = launchTable_;
  worker_ = std::thread([this, settings, tableCopy, notifyWindow, notifyMessage, generation]() {
    ComInitializer com;
    std::shared_ptr<const Snapshot> built = BuildSnapshot(settings, tableCopy);
    if (!Publish(std::move(built), generation)) return; // superseded
    if (notifyWindow != nullptr) {
      ::PostMessageW(notifyWindow, notifyMessage, 0, 0);
    }
  });
}

void Index::Restart(const tapir::Settings& settings, HWND notifyWindow,
                    unsigned int notifyMessage) {
  bool changed = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    changed = sources_ != settings.index.sources;
    if (changed) sources_ = settings.index.sources;
  }
  if (!changed || restartThread_.joinable()) return;
  restartThread_ = std::thread([this, settings, notifyWindow, notifyMessage]() {
    if (worker_.joinable()) worker_.join();
    Start(settings, notifyWindow, notifyMessage);
  });
}

void Index::Refresh(const tapir::Settings& settings, HWND notifyWindow,
                    unsigned int notifyMessage, bool feedback,
                    std::string_view source) {
  {
    std::lock_guard<std::mutex> lock(refreshMutex_);
    if (refreshStop_) return;
    refreshSettings_ = settings;
    refreshNotifyWindow_ = notifyWindow;
    refreshNotifyMessage_ = notifyMessage;
    refreshFeedback_ = feedback;
    refreshSource_.assign(source.empty() ? std::string_view("unknown") : source);
    refreshPending_ = true;
    // Bumping the generation throws the worker's in-flight build away. That is
    // the right call when a newer request supersedes an older one, but not for
    // the notification path: an install burst arrives mid-build and would make
    // the worker restart from scratch on every message. While a build is
    // running, only set the pending flag so the worker publishes the current
    // snapshot and then runs once more.
    if (!refreshBuilding_) {
      std::lock_guard<std::mutex> guard(mutex_);
      ++generation_;
      refreshGeneration_ = generation_;
    }
    if (!refreshWorker_.joinable()) {
      refreshWorker_ = std::thread([this] { RefreshWorker(); });
    }
  }
  refreshCv_.notify_one();
}

void Index::RefreshWorker() {
  ComInitializer com;
  std::unique_lock<std::mutex> lock(refreshMutex_);
  for (;;) {
    refreshCv_.wait(lock, [this] { return refreshStop_ || refreshPending_; });
    if (refreshStop_) break;
    refreshPending_ = false;
    const tapir::Settings settings = refreshSettings_;
    const HWND notifyWindow = refreshNotifyWindow_;
    const unsigned int notifyMessage = refreshNotifyMessage_;
    const bool feedback = refreshFeedback_;
    const std::string source = refreshSource_;
    tapir::launches::Table tableCopy;
    std::uint64_t generation = 0;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      tableCopy = launchTable_;
      generation = refreshGeneration_;
      // AH verifier: the in-flight refresh keeps BuildAge reporting.
      buildStarted_ = std::chrono::steady_clock::now();
      buildInFlight_ = true;
    }
    refreshBuilding_ = true;
    lock.unlock();
    ConfigDir();
    const auto rebuildStartedAt = std::chrono::steady_clock::now();
    std::shared_ptr<const Snapshot> built = BuildSnapshot(settings, tableCopy);
    const std::size_t appCount = built->apps.size();
    const bool published = Publish(std::move(built), generation);
    if (published) {
      const auto elapsedMs = static_cast<std::uint64_t>(
          std::chrono::duration_cast<std::chrono::milliseconds>(
              std::chrono::steady_clock::now() - rebuildStartedAt)
              .count());
      // One line per completed rebuild, in tapir.log only; never per event.
      diagnostics::append(util::config::logPath(),
                          indexwatch::formatRebuildLine(source, appCount, elapsedMs) +
                              '\n');
      if (feedback) {
        diagnostics::append(util::config::logPath(), "app index refresh completed\n");
      }
      if (notifyWindow != nullptr) {
        ::PostMessageW(notifyWindow, notifyMessage, 0, 0);
      }
    }
    lock.lock();
    refreshBuilding_ = false;
  }
}

bool Index::Publish(std::shared_ptr<const Snapshot> built, std::uint64_t generation) {
  // Serialize cache writes, but never hold mutex_ while touching the disk:
  // Current()/Ready() run on the per-keystroke path and must not block on I/O.
  {
    std::lock_guard<std::mutex> persistGuard(persistMutex_);
    {
      std::lock_guard<std::mutex> guard(mutex_);
      if (generation != generation_) return false;
    }
    Persist(*built);
  }
  {
    std::lock_guard<std::mutex> guard(mutex_);
    if (generation != generation_) return false;
    snapshot_ = std::move(built);
    lastPublish_ = std::chrono::steady_clock::now();
    buildInFlight_ = false;
  }
  // Rebuilds churn thousands of temporary strings and hash sets on this
  // thread; hand the freed pages back to the OS instead of letting the CRT
  // heap arena retain them as private commit for the process lifetime.
  _heapmin();
  return true;
}

std::shared_ptr<const Snapshot> Index::Current() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return snapshot_;
}

std::vector<App> Index::DemoApps() {
  std::vector<App> apps;
  apps.reserve(10);

  auto addApp = [&](const wchar_t* name, const wchar_t* slug,
                    const wchar_t* iconPath, std::uint32_t launches = 0) {
    App app;
    app.name = name;
    fuzzy::FoldInto(app.name, app.folded);
    app.target = std::wstring(L"demo://apps/") + slug;
    app.iconKey = iconPath != nullptr ? iconPath : L"";
    app.shortLabel = L"App";
    app.key = L"demo:" + std::wstring(slug);
    // Curated launch counts so the demo shows a Frequent group without touching
    // the real launches.dat. Apps with a count also get the usage boost, so the
    // counts are kept off the apps the fuzzy capture queries match.
    app.launchCount = launches;
    apps.push_back(std::move(app));
  };

  addApp(L"Visual Studio Code", L"vscode", L"shell:AppsFolder\\Microsoft.VisualStudioCode");
  addApp(L"Google Chrome", L"chrome", L"shell:AppsFolder\\Chrome");
  addApp(L"Windows Terminal", L"terminal",
         L"shell:AppsFolder\\Microsoft.WindowsTerminal_8wekyb3d8bbwe!App", 11);
  addApp(L"Microsoft Copilot", L"copilot", nullptr);
  addApp(L"Notion", L"notion", nullptr, 2);
  addApp(L"PowerShell 7", L"powershell",
         L"shell:AppsFolder\\Microsoft.PowerShell_8wekyb3d8bbwe!App", 4);
  addApp(L"File Explorer", L"explorer", L"shell:AppsFolder\\Microsoft.Windows.Explorer", 6);
  addApp(L"Spotify", L"spotify", nullptr, 1);
  addApp(L"Discord", L"discord", L"shell:AppsFolder\\com.squirrel.Discord.Discord");
  addApp(L"Command Prompt", L"cmd",
         L"shell:AppsFolder\\{1AC14E77-02E7-4E5D-B744-2EB1AE5198B7}\\cmd.exe");
  return apps;
}

void Index::LoadDemo() {
  Snapshot snapshot;
  snapshot.apps = DemoApps();
  FinalizeSnapshot(snapshot);
  std::lock_guard<std::mutex> lock(mutex_);
  snapshot_ = std::make_shared<Snapshot>(std::move(snapshot));
}

namespace {

// Compact reason text for a failed launch: the system message when one
// exists, always with the numeric code.
std::wstring reasonText(DWORD code) {
  wchar_t* buffer = nullptr;
  const DWORD length = ::FormatMessageW(
      FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
          FORMAT_MESSAGE_IGNORE_INSERTS,
      nullptr, code, 0, reinterpret_cast<wchar_t*>(&buffer), 0, nullptr);
  std::wstring text =
      length > 0 && buffer != nullptr ? std::wstring(buffer, length) : L"error";
  if (buffer != nullptr) ::LocalFree(buffer);
  while (!text.empty() &&
         (text.back() == L' ' || text.back() == L'\r' || text.back() == L'\n')) {
    text.pop_back();
  }
  return text + L" (" + std::to_wstring(code) + L")";
}

} // namespace

Index::LaunchResult Index::Launch(const App& app, HWND owner) {
  ComInitializer com;
  if (app.aumid.find(L'!') != std::wstring::npos) {
    ComPtr<IApplicationActivationManager> manager;
    HRESULT hr = ::CoCreateInstance(
        CLSID_ApplicationActivationManager, nullptr, CLSCTX_LOCAL_SERVER,
        IID_PPV_ARGS(manager.GetAddressOf()));
    if (FAILED(hr)) return {false, L"activation manager unavailable: " + reasonText(static_cast<DWORD>(hr)), static_cast<std::uint32_t>(hr)};
    DWORD processId = 0;
    hr = manager->ActivateApplication(
        app.aumid.c_str(), app.arguments.c_str(), AO_NONE, &processId);
    if (FAILED(hr)) return {false, L"activation refused: " + reasonText(static_cast<DWORD>(hr)), static_cast<std::uint32_t>(hr)};
    return {true, {}};
  }

  SHELLEXECUTEINFOW info{};
  info.cbSize = static_cast<DWORD>(sizeof(info));
  info.fMask = SEE_MASK_FLAG_LOG_USAGE;
  info.hwnd = owner;
  info.lpFile = app.target.c_str();
  info.lpParameters = app.arguments.empty() ? nullptr : app.arguments.c_str();
  info.lpDirectory =
      app.workingDirectory.empty() ? nullptr : app.workingDirectory.c_str();
  info.nShow = SW_SHOWNORMAL;
  if (::ShellExecuteExW(&info) == FALSE) {
    const DWORD code = ::GetLastError();
    return {false, reasonText(code), code};
  }
  return {true, {}};
}

std::wstring Index::ConfigDir() const {
  const std::wstring dir = util::config::directory();
  if (!dir.empty()) ::CreateDirectoryW(dir.c_str(), nullptr);
  return dir;
}

std::wstring Index::LaunchesPath() const { return ConfigDir() + L"\\launches.dat"; }

void Index::LoadLaunches() {
  launchTable_.clear();
  std::ifstream file(launchesPath_, std::ios::binary);
  if (!file) return;
  std::string bytes((std::istreambuf_iterator<char>(file)),
                    std::istreambuf_iterator<char>());
  tapir::launches::Table parsed;
  if (tapir::launches::Parse(bytes, parsed)) launchTable_ = std::move(parsed);
}

void Index::PersistLaunches() {
  if (launchesPath_.empty()) return;
  const std::string bytes = tapir::launches::Serialize(launchTable_);
  const std::wstring tmp = launchesPath_ + L".tmp";
  {
    std::ofstream file(tmp, std::ios::binary | std::ios::trunc);
    if (!file) {
      ::OutputDebugStringA(
          ("tapir: open launches temp file failed - errno " +
           std::to_string(errno) + "\n").c_str());
      return;
    }
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    file.flush();
    if (!file) {
      ::OutputDebugStringA(
          ("tapir: write launches temp file failed - errno " +
           std::to_string(errno) + "\n").c_str());
      return;
    }
  }
  if (!::MoveFileExW(tmp.c_str(), launchesPath_.c_str(),
                     MOVEFILE_REPLACE_EXISTING)) {
    ::OutputDebugStringA(
        ("tapir: replace launches.dat failed - error " +
         std::to_string(::GetLastError()) + "\n").c_str());
  }
}

void Index::RecordLaunch(const App& app) {
  std::lock_guard<std::mutex> lock(mutex_);
  bool found = false;
  for (auto& record : launchTable_) {
    if (record.key == app.key) {
      record.count = tapir::launches::Increment(record.count);
      found = true;
      break;
    }
  }
  if (!found) launchTable_.push_back({app.key, 1});
  PersistLaunches();
  if (snapshot_ != nullptr) {
    snapshot_ = RebuildSnapshot(*snapshot_, launchTable_);
  }
}

}  // namespace tapir::index

namespace tapir::icons {
namespace {

using Microsoft::WRL::ComPtr;

struct HBitmapGuard {
  HBITMAP bitmap = nullptr;

  ~HBitmapGuard() {
    if (bitmap != nullptr) DeleteObject(bitmap);
  }
};

struct HdcGuard {
  HDC dc = nullptr;

  ~HdcGuard() {
    if (dc != nullptr) DeleteDC(dc);
  }
};

struct HIconGuard {
  HICON icon = nullptr;

  ~HIconGuard() {
    if (icon != nullptr) DestroyIcon(icon);
  }
};

// Generic application tile for keys the shell cannot resolve (an empty key or
// a failed image factory): a 32bpp DIB section filled with an opaque neutral
// background with the SIID_APPLICATION stock icon drawn on top, so the tile is
// never blank and the premultiplied-alpha conversion downstream stays lossless.
HBITMAP GenericApplicationIcon(unsigned pixels) {
  const int px = std::max(1, static_cast<int>(pixels));

  SHSTOCKICONINFO info{};
  info.cbSize = sizeof(info);
  if (FAILED(::SHGetStockIconInfo(SIID_APPLICATION, SHGSI_ICON | SHGSI_SMALLICON,
                                  &info))) {
    return nullptr;
  }
  HIconGuard stock{info.hIcon};
  if (stock.icon == nullptr) return nullptr;

  BITMAPINFO dib{};
  dib.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  dib.bmiHeader.biWidth = px;
  dib.bmiHeader.biHeight = -px;  // top-down
  dib.bmiHeader.biPlanes = 1;
  dib.bmiHeader.biBitCount = 32;
  dib.bmiHeader.biCompression = BI_RGB;

  void* bits = nullptr;
  HBITMAP bitmap = ::CreateDIBSection(nullptr, &dib, DIB_RGB_COLORS, &bits,
                                      nullptr, 0);
  if (bitmap == nullptr) return nullptr;
  HBitmapGuard guard{bitmap};

  HDC screen = ::GetDC(nullptr);
  if (screen == nullptr) return nullptr;
  HdcGuard memory{::CreateCompatibleDC(screen)};
  ::ReleaseDC(nullptr, screen);
  if (memory.dc == nullptr) return nullptr;

  const HGDIOBJ oldBitmap = ::SelectObject(memory.dc, bitmap);
  const HBRUSH brush = ::CreateSolidBrush(RGB(0x2b, 0x2b, 0x2b));
  if (brush != nullptr) {
    const HGDIOBJ oldBrush = ::SelectObject(memory.dc, brush);
    const RECT fill{0, 0, px, px};
    ::FillRect(memory.dc, &fill, brush);
    ::SelectObject(memory.dc, oldBrush);
    ::DeleteObject(brush);
  }
  const SIZE size{px, px};
  ::DrawIconEx(memory.dc, 0, 0, stock.icon, size.cx, size.cy, 0, nullptr, DI_NORMAL);
  ::SelectObject(memory.dc, oldBitmap);
  guard.bitmap = nullptr;
  return bitmap;
}

ComPtr<ID2D1Bitmap> createBitmapFromHBitmap(ID2D1RenderTarget* target,
                                            HBITMAP hbitmap) {
  if (target == nullptr || hbitmap == nullptr) return {};

  BITMAP info{};
  if (GetObjectW(hbitmap, sizeof(info), &info) == 0) return {};
  if (info.bmWidth <= 0 || info.bmHeight <= 0) return {};

  BITMAPINFO dib{};
  dib.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  dib.bmiHeader.biWidth = info.bmWidth;
  dib.bmiHeader.biHeight = -info.bmHeight;  // top-down
  dib.bmiHeader.biPlanes = 1;
  dib.bmiHeader.biBitCount = 32;
  dib.bmiHeader.biCompression = BI_RGB;

  const std::size_t stride = static_cast<std::size_t>(info.bmWidth) * 4u;
  std::vector<unsigned char> buffer(stride * static_cast<std::size_t>(info.bmHeight));

  HdcGuard screen{CreateCompatibleDC(nullptr)};
  if (screen.dc == nullptr) return {};
  const int copied = GetDIBits(screen.dc, hbitmap, 0, info.bmHeight, buffer.data(),
                               &dib, DIB_RGB_COLORS);
  if (copied == 0) return {};

  // GetDIBits returns straight alpha; D2D render-target bitmaps require
  // premultiplied alpha. Without this, translucent icon edges render too dark.
  for (std::size_t i = 0; i < buffer.size(); i += 4) {
    const unsigned int alpha = buffer[i + 3];
    buffer[i] = static_cast<unsigned char>(buffer[i] * alpha / 255u);
    buffer[i + 1] = static_cast<unsigned char>(buffer[i + 1] * alpha / 255u);
    buffer[i + 2] = static_cast<unsigned char>(buffer[i + 2] * alpha / 255u);
  }

  const D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
      D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));

  ComPtr<ID2D1Bitmap> bitmap;
  if (FAILED(target->CreateBitmap(D2D1::SizeU(info.bmWidth, info.bmHeight),
                                  buffer.data(), static_cast<UINT32>(stride),
                                  &props, &bitmap))) {
    return {};
  }
  return bitmap;
}

}  // namespace

Loader::Loader(ComPtr<ID2D1RenderTarget> target, HWND notify) noexcept
    : target_(std::move(target)),
      cache_(kIconCacheEntries),
      notify_(notify) {
  worker_ = std::thread([this] { Worker(); });
}

Loader::~Loader() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stop_ = true;
  }
  cv_.notify_all();
  if (worker_.joinable()) worker_.join();
  // The worker is joined; any HBITMAP it extracted that the UI thread never
  // drained is still owned by us and must be released.
  std::vector<Ready> remaining;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    remaining.swap(ready_);
  }
  for (Ready& item : remaining) {
    if (item.bitmap != nullptr) DeleteObject(item.bitmap);
  }
}

ComPtr<ID2D1Bitmap> Loader::Get(std::wstring_view parsingName, unsigned pixels) {
  const std::wstring cacheKey = IconCacheKey(parsingName, pixels);
  if (ComPtr<ID2D1Bitmap>* cached = cache_.Find(cacheKey)) return *cached;
  if (!target_) return {};

  // Record a pending empty bitmap so a repeated miss does not re-request, then
  // queue the shell extraction for the worker. No I/O happens on this thread.
  cache_.Put(cacheKey, ComPtr<ID2D1Bitmap>{});
  {
    std::lock_guard<std::mutex> lock(mutex_);
    const bool alreadyQueued =
        std::any_of(queue_.begin(), queue_.end(),
                    [&](const Request& request) { return request.key == cacheKey; });
    if (!alreadyQueued) {
      queue_.push_back(Request{cacheKey, std::wstring(parsingName), pixels});
    }
    cv_.notify_one();
  }
  return {};
}

void Loader::DrainReady() {
  std::vector<Ready> drained;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    drained.swap(ready_);
  }
  for (Ready& item : drained) {
    if (item.bitmap == nullptr) continue;
    ComPtr<ID2D1Bitmap> bitmap =
        createBitmapFromHBitmap(target_.Get(), item.bitmap);
    DeleteObject(item.bitmap);
    if (bitmap) cache_.Put(item.key, std::move(bitmap));
  }
}

void Loader::TrimCacheTo(std::size_t keep) {
  // cache_ is UI-thread-only; bitmaps handed out by Get are ComPtr copies,
  // so evicting here only drops the cache's own reference.
  cache_.EvictOldestTo(keep);
}

void Loader::PrimeKeys(std::vector<std::wstring> keys, unsigned pixels) {
  if (!target_ || keys.empty()) return;
  std::vector<Request> toQueue;
  toQueue.reserve(keys.size());
  for (const std::wstring& name : keys) {
    if (name.empty()) continue;
    // cache_ is UI-thread-only; no lock needed.
    const std::wstring key = IconCacheKey(name, pixels);
    if (cache_.Contains(key)) continue;
    toQueue.push_back(Request{key, name, pixels});
  }
  if (toQueue.empty()) return;
  std::lock_guard<std::mutex> lock(mutex_);
  for (Request& request : toQueue) {
    const bool alreadyQueued =
        std::any_of(queue_.begin(), queue_.end(),
                    [&](const Request& r) { return r.key == request.key; });
    if (alreadyQueued) continue;
    // Record a pending empty bitmap so a subsequent Get() does not re-request.
    cache_.Put(request.key, ComPtr<ID2D1Bitmap>{});
    queue_.push_back(std::move(request));
  }
  if (!queue_.empty()) cv_.notify_one();
}

HBITMAP Loader::Extract(std::wstring_view parsingName, unsigned pixels) {
  const std::wstring path(parsingName);
  if (path.empty()) return GenericApplicationIcon(pixels);
  ComPtr<IShellItem> item;
  if (FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr,
                                         IID_PPV_ARGS(&item)))) {
    return GenericApplicationIcon(pixels);
  }
  ComPtr<IShellItemImageFactory> factory;
  if (FAILED(item.As(&factory))) return GenericApplicationIcon(pixels);

  const int px = std::max(1, static_cast<int>(pixels));
  HBITMAP raw = nullptr;
  if (FAILED(factory->GetImage(SIZE{px, px}, SIIGBF_ICONONLY, &raw))) {
    return GenericApplicationIcon(pixels);
  }
  // Guard raw for the remainder of Extract (the failure path would release it);
  // transfer ownership to the caller so the guard no-ops on release.
  HBitmapGuard guard{raw};
  guard.bitmap = nullptr;
  return raw;
}

void Loader::Worker() {
  // Extract calls the shell image factory, which requires COM on this thread.
  const HRESULT com = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  // TAPIR_ICON_PROBE=1 enables per-extraction timing logs (docs/budget-report.md).
  const bool probeEnabled =
      GetEnvironmentVariableW(L"TAPIR_ICON_PROBE", nullptr, 0) > 0;
  const std::wstring logPath = probeEnabled ? util::config::logPath() : L"";
  std::unique_lock<std::mutex> lock(mutex_);
  for (;;) {
    cv_.wait(lock, [this] { return stop_ || !queue_.empty(); });
    if (stop_) break;
    const Request request = std::move(queue_.front());
    queue_.pop_front();
    lock.unlock();
    const auto t0 = std::chrono::steady_clock::now();
    HBITMAP bitmap = Extract(request.parsingName, request.pixels);
    const auto t1 = std::chrono::steady_clock::now();
    if (probeEnabled) {
      const double ms =
          std::chrono::duration<double, std::milli>(t1 - t0).count();
      diagnostics::append(
          logPath,
          ("icon: " + tapir::util::wideToUtf8(request.key) +
           " " + std::to_string(ms) + " ms\n"));
    }
    lock.lock();
    if (bitmap != nullptr) {
      ready_.push_back(Ready{request.key, bitmap});
      if (notify_ != nullptr) PostMessage(notify_, kIconReadyMessage, 0, 0);
    }
  }
  if (com == S_OK || com == S_FALSE) ::CoUninitialize();
}

}  // namespace tapir::icons
