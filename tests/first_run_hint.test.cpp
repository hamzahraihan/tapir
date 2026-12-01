#include <doctest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "util/config_path.h"

namespace {

class EnvOverride {
public:
    EnvOverride(const wchar_t* name, const std::wstring& value) : name_(name) {
        const DWORD size = GetEnvironmentVariableW(name_, nullptr, 0);
        if (size > 0) {
            previous_.resize(size);
            GetEnvironmentVariableW(name_, previous_.data(), size);
            previous_.resize(size - 1);
        }
        SetEnvironmentVariableW(name_, value.c_str());
    }

    ~EnvOverride() {
        SetEnvironmentVariableW(name_, previous_.empty() ? nullptr : previous_.c_str());
    }

private:
    const wchar_t* name_;
    std::wstring previous_;
};

std::wstring testDirectory() {
    return (std::filesystem::temp_directory_path() / L"tapir-first-run-hint-test").wstring();
}

void resetDirectory() {
    std::error_code error;
    std::filesystem::remove_all(testDirectory(), error);
    std::filesystem::create_directories(testDirectory(), error);
}

std::string readFile(const std::wstring& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return {};
    return std::string(std::istreambuf_iterator<char>(input),
                       std::istreambuf_iterator<char>());
}

} // namespace

TEST_CASE("first-run hint marker path uses TAPIR_CONFIG_DIR") {
    const EnvOverride override(L"TAPIR_CONFIG_DIR", testDirectory());
    const std::wstring marker = tapir::util::config::firstRunHintMarkerPath();
    CHECK(marker == (std::filesystem::path(testDirectory()) / L"first-run-hint.seen").wstring());
}

TEST_CASE("first-run hint marker is absent until written") {
    const EnvOverride override(L"TAPIR_CONFIG_DIR", testDirectory());
    resetDirectory();

    CHECK_FALSE(tapir::util::config::firstRunHintMarkerExists());
    REQUIRE(tapir::util::config::writeFirstRunHintMarker());
    CHECK(tapir::util::config::firstRunHintMarkerExists());
    CHECK_FALSE(readFile(tapir::util::config::firstRunHintMarkerPath()).empty());
}

TEST_CASE("first-run hint marker write is idempotent and manually clearable") {
    const EnvOverride override(L"TAPIR_CONFIG_DIR", testDirectory());
    resetDirectory();

    REQUIRE(tapir::util::config::writeFirstRunHintMarker());
    REQUIRE(tapir::util::config::writeFirstRunHintMarker());
    CHECK(tapir::util::config::firstRunHintMarkerExists());

    std::error_code error;
    std::filesystem::remove(tapir::util::config::firstRunHintMarkerPath(), error);
    CHECK_FALSE(error);
    CHECK_FALSE(tapir::util::config::firstRunHintMarkerExists());
}
