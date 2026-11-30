#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace tapir::util::updatemanifest {

struct Manifest {
  std::wstring version;
  std::wstring url;
  std::wstring notes;
};

inline constexpr std::wstring_view kReleasesUrl =
    L"https://github.com/hamzahraihan/tapir/releases/latest";
inline constexpr std::wstring_view kFileName = L"update.toml";

std::optional<Manifest> parse(std::string_view text);

std::optional<Manifest> load();

}  // namespace tapir::util::updatemanifest
