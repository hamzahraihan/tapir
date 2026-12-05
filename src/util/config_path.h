#pragma once

#include <windows.h>

#include <string>
#include <string_view>

namespace tapir::util::config {

std::wstring directory();
std::wstring configPath();
std::wstring logPath();
std::wstring historyPath();
std::wstring historyTempPath();
std::wstring historyBackupPath();
std::wstring firstRunHintMarkerPath();
bool firstRunHintMarkerExists();
bool writeFirstRunHintMarker();

// Returns the value of a wide-character environment variable, empty when unset.
// Probe-only helper: used to read TAPIR_PROBE_KEYS on the window show path.
inline std::wstring environmentValue(const wchar_t* name) {
  const DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
  if (size == 0) return {};
  std::wstring value(size, L'\0');
  GetEnvironmentVariableW(name, value.data(), size);
  value.resize(size - 1);
  return value;
}

enum class OpenTarget { ConfigDirectory, ConfigFile, LogFile };
enum class OpenStatus { Ready, Unresolvable, Missing, Inaccessible };

struct OpenResolution {
    std::wstring path;
    OpenStatus status = OpenStatus::Ready;
    std::string detail; // UTF-8 path for Missing, system error text for Inaccessible
};

// Resolves a UI "open" target through directory()/configPath()/logPath() and
// checks that it exists. Pure: no shell calls, so it is unit-testable.
OpenResolution resolveForOpen(OpenTarget target);

// Formats a reason-only diagnostic for a failed resolution. Pure.
std::string describeOpenFailure(const OpenResolution& resolution);

class DirectoryWatcher {
public:
    DirectoryWatcher() = default;
    ~DirectoryWatcher();
    DirectoryWatcher(const DirectoryWatcher&) = delete;
    DirectoryWatcher& operator=(const DirectoryWatcher&) = delete;

    bool start(const std::wstring& dir);
    HANDLE handle() const noexcept { return handle_; }
    void acknowledge();

private:
    HANDLE handle_ = nullptr;
};

} // namespace tapir::util::config
