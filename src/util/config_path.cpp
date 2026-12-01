#include "config_path.h"

#include "constants.h"
#include "util/text.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>

namespace tapir::util::config {
namespace {

std::wstring environmentValue(const wchar_t* name) {
    const DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
    if (size == 0) return {};
    std::wstring value(size, L'\0');
    GetEnvironmentVariableW(name, value.data(), size);
    value.resize(size - 1);
    return value;
}

} // namespace

std::wstring directory() {
    const std::wstring override = environmentValue(L"TAPIR_CONFIG_DIR");
    if (!override.empty()) return override;
    const std::wstring profile = environmentValue(L"USERPROFILE");
    if (profile.empty()) return {};
    return (std::filesystem::path(profile) / L".config" /
            std::wstring(kAppName)).wstring();
}

std::wstring configPath() {
    return (std::filesystem::path(directory()) / L"config.toml").wstring();
}

std::wstring logPath() {
    return (std::filesystem::path(directory()) / L"tapir.log").wstring();
}

std::wstring historyPath() {
    return (std::filesystem::path(directory()) / L"history.dat").wstring();
}

std::wstring historyTempPath() {
    return (std::filesystem::path(directory()) / L"history.dat.tmp").wstring();
}

std::wstring historyBackupPath() {
    return (std::filesystem::path(directory()) / L"history.dat.bak").wstring();
}

std::wstring firstRunHintMarkerPath() {
    return (std::filesystem::path(directory()) / L"first-run-hint.seen").wstring();
}

bool firstRunHintMarkerExists() {
    const std::wstring path = firstRunHintMarkerPath();
    if (path.empty()) return true;
    std::error_code error;
    return std::filesystem::exists(path, error);
}

bool writeFirstRunHintMarker() {
    const std::wstring path = firstRunHintMarkerPath();
    if (path.empty()) return false;
    std::error_code error;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), error);
    if (error) return false;
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) return false;
    constexpr std::string_view marker = "1\n";
    output.write(marker.data(), static_cast<std::streamsize>(marker.size()));
    return static_cast<bool>(output);
}

OpenResolution resolveForOpen(OpenTarget target) {
    OpenResolution result;
    switch (target) {
    case OpenTarget::ConfigDirectory:
        result.path = directory();
        break;
    case OpenTarget::ConfigFile:
        result.path = configPath();
        break;
    case OpenTarget::LogFile:
        result.path = logPath();
        break;
    }
    if (result.path.empty()) {
        result.status = OpenStatus::Unresolvable;
        return result;
    }
    std::error_code error;
    if (!std::filesystem::exists(result.path, error)) {
        if (error) {
            result.status = OpenStatus::Inaccessible;
            result.detail = error.message();
        } else {
            result.status = OpenStatus::Missing;
            result.detail = util::wideToUtf8(result.path);
        }
    }
    return result;
}

std::string describeOpenFailure(const OpenResolution& resolution) {
    switch (resolution.status) {
    case OpenStatus::Ready:
        return {};
    case OpenStatus::Unresolvable:
        return "config path could not be resolved";
    case OpenStatus::Missing:
        return "missing " + resolution.detail;
    case OpenStatus::Inaccessible:
        return "cannot access " + util::wideToUtf8(resolution.path) + ": " +
               resolution.detail;
    }
    return {};
}

DirectoryWatcher::~DirectoryWatcher() {
    if (handle_ != nullptr) FindClose(handle_);
}

bool DirectoryWatcher::start(const std::wstring& dir) {
    handle_ = FindFirstChangeNotificationW(
        dir.c_str(), FALSE,
        FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_FILE_NAME |
            FILE_NOTIFY_CHANGE_SIZE);
    return handle_ != nullptr;
}

void DirectoryWatcher::acknowledge() {
    if (handle_ != nullptr) FindNextChangeNotification(handle_);
}

} // namespace tapir::util::config
