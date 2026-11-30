#pragma once

#include <string>
#include <string_view>

namespace tapir::update {

struct Version {
  unsigned int major = 0;
  unsigned int minor = 0;
  unsigned int patch = 0;
};

bool parseVersion(std::wstring_view text, Version& out) noexcept;

int compare(const Version& a, const Version& b) noexcept;

enum class Status { NoManifest, UpToDate, UpdateAvailable, InvalidManifest };

Status evaluate(std::wstring_view current, std::wstring_view available) noexcept;

std::wstring statusText(Status status, std::wstring_view available) noexcept;

}  // namespace tapir::update
