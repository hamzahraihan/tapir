#include "update_check.h"

#include <cstddef>

namespace tapir::update {
namespace {

constexpr unsigned long long kMaxComponent = 4294967295ULL;

bool ParseComponent(std::wstring_view text, std::size_t& pos,
                    unsigned int& out) noexcept {
  const std::size_t start = pos;
  unsigned long long value = 0;
  while (pos < text.size() && text[pos] >= L'0' && text[pos] <= L'9') {
    value = value * 10 + static_cast<unsigned long long>(text[pos] - L'0');
    if (value > kMaxComponent) return false;
    ++pos;
  }
  if (pos == start) return false;
  out = static_cast<unsigned int>(value);
  return true;
}

}  // namespace

bool parseVersion(std::wstring_view text, Version& out) noexcept {
  std::size_t pos = 0;
  if (!text.empty() && (text[0] == L'v' || text[0] == L'V')) pos = 1;

  Version result;
  if (!ParseComponent(text, pos, result.major)) return false;
  if (pos >= text.size() || text[pos] != L'.') return false;
  ++pos;
  if (!ParseComponent(text, pos, result.minor)) return false;
  if (pos >= text.size() || text[pos] != L'.') return false;
  ++pos;
  if (!ParseComponent(text, pos, result.patch)) return false;
  if (pos != text.size()) return false;

  out = result;
  return true;
}

int compare(const Version& a, const Version& b) noexcept {
  if (a.major != b.major) return a.major < b.major ? -1 : 1;
  if (a.minor != b.minor) return a.minor < b.minor ? -1 : 1;
  if (a.patch != b.patch) return a.patch < b.patch ? -1 : 1;
  return 0;
}

Status evaluate(std::wstring_view current, std::wstring_view available) noexcept {
  if (available.empty()) return Status::NoManifest;

  Version currentVersion;
  Version availableVersion;
  if (!parseVersion(current, currentVersion) ||
      !parseVersion(available, availableVersion)) {
    return Status::InvalidManifest;
  }
  return compare(availableVersion, currentVersion) > 0
             ? Status::UpdateAvailable
             : Status::UpToDate;
}

std::wstring statusText(Status status, std::wstring_view available) noexcept {
  switch (status) {
    case Status::NoManifest:
      return L"No update information available";
    case Status::InvalidManifest:
      return L"Update information is invalid";
    case Status::UpToDate:
      return L"You are up to date";
    case Status::UpdateAvailable:
      return L"Update available: " + std::wstring(available);
  }
  return L"Update information is invalid";
}

}  // namespace tapir::update
