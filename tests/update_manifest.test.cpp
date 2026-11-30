#include <doctest.h>

#include <string_view>

#include "util/update_manifest.h"

namespace {

using tapir::util::updatemanifest::kReleasesUrl;
using tapir::util::updatemanifest::parse;

}  // namespace

TEST_CASE("update manifest: parses all keys") {
  const auto manifest = parse(
      "[update]\n"
      "version = \"1.2.3\"\n"
      "url = \"https://example.test/tapir.exe\"\n"
      "notes = \"Bug fixes\"\n");

  REQUIRE(manifest.has_value());
  CHECK_EQ(manifest->version, L"1.2.3");
  CHECK_EQ(manifest->url, L"https://example.test/tapir.exe");
  CHECK_EQ(manifest->notes, L"Bug fixes");
}

TEST_CASE("update manifest: version-only manifest uses the default URL") {
  const auto manifest = parse("[update]\nversion = \"2.0.0\"\n");

  REQUIRE(manifest.has_value());
  CHECK_EQ(manifest->version, L"2.0.0");
  CHECK_EQ(manifest->url, std::wstring(kReleasesUrl));
  CHECK(manifest->notes.empty());
}

TEST_CASE("update manifest: UTF-8 text becomes UTF-16") {
  const auto manifest = parse(
      "[update]\n"
      "version = \"1.0.0\"\n"
      "notes = \"Caf\\u00E9 \\u2603\"\n");

  REQUIRE(manifest.has_value());
  CHECK_EQ(manifest->notes, L"Caf\x00E9 \x2603");
}

TEST_CASE("update manifest: malformed TOML is rejected") {
  CHECK_FALSE(parse("[update\nversion = \"1.0.0\"\n").has_value());
  CHECK_FALSE(parse("[update]\nversion = 1\n").has_value());
}

TEST_CASE("update manifest: missing [update] table is rejected") {
  CHECK_FALSE(parse("[other]\nversion = \"1.0.0\"\n").has_value());
  CHECK_FALSE(parse("version = \"1.0.0\"\n").has_value());
  CHECK_FALSE(parse("").has_value());
}

TEST_CASE("update manifest: empty version is rejected") {
  CHECK_FALSE(parse("[update]\nversion = \"\"\n").has_value());
  CHECK_FALSE(parse("[update]\n").has_value());
}
