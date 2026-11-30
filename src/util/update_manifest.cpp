#include "update_manifest.h"

#define TOML_EXCEPTIONS 0
#include <toml/toml.hpp>

#include <windows.h>

#include <cstddef>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>

namespace tapir::util::updatemanifest {
namespace {

std::wstring widen(std::string_view text) {
  std::wstring out;
  out.reserve(text.size());
  std::size_t i = 0;
  while (i < text.size()) {
    const auto lead = static_cast<unsigned char>(text[i]);
    unsigned codePoint = 0;
    int trailing = 0;
    if (lead < 0x80) {
      codePoint = lead;
    } else if ((lead & 0xe0) == 0xc0) {
      codePoint = lead & 0x1f;
      trailing = 1;
    } else if ((lead & 0xf0) == 0xe0) {
      codePoint = lead & 0x0f;
      trailing = 2;
    } else if ((lead & 0xf8) == 0xf0) {
      codePoint = lead & 0x07;
      trailing = 3;
    } else {
      out.push_back(0xfffd);
      ++i;
      continue;
    }

    bool complete = i + static_cast<std::size_t>(trailing) < text.size();
    for (int n = 1; complete && n <= trailing; ++n) {
      const auto byte =
          static_cast<unsigned char>(text[i + static_cast<std::size_t>(n)]);
      if ((byte & 0xc0) != 0x80) {
        complete = false;
      } else {
        codePoint = (codePoint << 6) | (byte & 0x3f);
      }
    }
    if (!complete) {
      out.push_back(0xfffd);
      ++i;
      continue;
    }

    i += static_cast<std::size_t>(trailing) + 1;
    if (codePoint <= 0xffff) {
      out.push_back(static_cast<wchar_t>(codePoint));
    } else {
      codePoint -= 0x10000;
      out.push_back(static_cast<wchar_t>(0xd800 + (codePoint >> 10)));
      out.push_back(static_cast<wchar_t>(0xdc00 + (codePoint & 0x3ff)));
    }
  }
  return out;
}

std::optional<std::string> stringValue(const toml::table& table,
                                       std::string_view key) {
  const auto node = table[std::string(key)];
  if (!node) return std::nullopt;
  return node.value<std::string>();
}

}  // namespace

std::optional<Manifest> parse(std::string_view text) {
  const auto document = toml::parse(text);
  if (!document) return std::nullopt;

  const toml::table& root = document.table();
  const auto node = root["update"];
  if (!node) return std::nullopt;
  const auto table = node.as_table();
  if (!table) return std::nullopt;

  const auto version = stringValue(*table, "version");
  if (!version || version->empty()) return std::nullopt;

  Manifest manifest;
  manifest.version = widen(*version);

  const auto url = stringValue(*table, "url");
  manifest.url = url && !url->empty() ? widen(*url) : std::wstring(kReleasesUrl);

  const auto notes = stringValue(*table, "notes");
  if (notes) manifest.notes = widen(*notes);

  return manifest;
}

std::optional<Manifest> load() {
  std::wstring path(MAX_PATH, L'\0');
  const DWORD length =
      GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
  if (length == 0 || static_cast<std::size_t>(length) >= path.size()) {
    return std::nullopt;
  }
  path.resize(length);

  const auto separator = path.find_last_of(L"\\/");
  const std::wstring directory =
      separator == std::wstring::npos ? std::wstring() : path.substr(0, separator);
  const std::wstring fullPath = directory.empty()
                                    ? std::wstring(kFileName)
                                    : directory + L"\\" + std::wstring(kFileName);

  std::ifstream file(fullPath, std::ios::binary);
  if (!file) return std::nullopt;
  std::string text;
  text.assign(std::istreambuf_iterator<char>(file),
              std::istreambuf_iterator<char>());
  if (file.bad()) return std::nullopt;
  return parse(text);
}

}  // namespace tapir::util::updatemanifest
