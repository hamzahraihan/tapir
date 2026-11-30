#include <doctest.h>

#include <string_view>

#include "update_check.h"

namespace {

using tapir::update::Status;
using tapir::update::Version;

Version Sentinel() { return Version{7, 8, 9}; }

void CheckUnchanged(const Version& version) {
  CHECK_EQ(version.major, 7u);
  CHECK_EQ(version.minor, 8u);
  CHECK_EQ(version.patch, 9u);
}

}  // namespace

TEST_CASE("update: parseVersion accepts plain and v-prefixed versions") {
  Version version;

  REQUIRE(tapir::update::parseVersion(L"1.2.3", version));
  CHECK_EQ(version.major, 1u);
  CHECK_EQ(version.minor, 2u);
  CHECK_EQ(version.patch, 3u);

  REQUIRE(tapir::update::parseVersion(L"v10.20.30", version));
  CHECK_EQ(version.major, 10u);
  CHECK_EQ(version.minor, 20u);
  CHECK_EQ(version.patch, 30u);

  REQUIRE(tapir::update::parseVersion(L"V0.0.0", version));
  CHECK_EQ(version.major, 0u);
  CHECK_EQ(version.minor, 0u);
  CHECK_EQ(version.patch, 0u);
}

TEST_CASE("update: parseVersion accepts the largest unsigned components") {
  Version version;
  REQUIRE(tapir::update::parseVersion(L"4294967295.4294967295.4294967295",
                                      version));
  CHECK_EQ(version.major, 4294967295u);
  CHECK_EQ(version.minor, 4294967295u);
  CHECK_EQ(version.patch, 4294967295u);
}

TEST_CASE("update: parseVersion rejects malformed input without changing out") {
  for (const std::wstring_view text : {
           L"", L"1", L"1.2", L"1.2.3.4", L".1.2", L"1..2", L"1.2.", L"v",
           L"v1.2", L"vv1.2.3", L"1.2.3v", L"+1.2.3", L"-1.2.3", L" 1.2.3",
           L"1.2.3 ", L"1.2.x", L"1.2.3\n", L"4294967296.0.0", L"0.4294967296.0",
           L"0.0.4294967296"}) {
    Version version = Sentinel();
    CHECK_FALSE(tapir::update::parseVersion(text, version));
    CheckUnchanged(version);
  }
}

TEST_CASE("update: compare orders by major, then minor, then patch") {
  CHECK_EQ(tapir::update::compare({1, 2, 3}, {1, 2, 3}), 0);
  CHECK_EQ(tapir::update::compare({2, 0, 0}, {1, 9, 9}), 1);
  CHECK_EQ(tapir::update::compare({1, 9, 9}, {2, 0, 0}), -1);
  CHECK_EQ(tapir::update::compare({1, 3, 0}, {1, 2, 9}), 1);
  CHECK_EQ(tapir::update::compare({1, 2, 9}, {1, 3, 0}), -1);
  CHECK_EQ(tapir::update::compare({1, 2, 4}, {1, 2, 3}), 1);
  CHECK_EQ(tapir::update::compare({1, 2, 3}, {1, 2, 4}), -1);
}

TEST_CASE("update: evaluate covers all four statuses") {
  CHECK(tapir::update::evaluate(L"1.2.3", L"") == Status::NoManifest);
  CHECK(tapir::update::evaluate(L"1.2.3", L"1.2.3") == Status::UpToDate);
  CHECK(tapir::update::evaluate(L"1.2.3", L"1.2.2") == Status::UpToDate);
  CHECK(tapir::update::evaluate(L"1.2.3", L"1.2.4") ==
        Status::UpdateAvailable);
  CHECK(tapir::update::evaluate(L"1.2.3", L"v2.0.0") ==
        Status::UpdateAvailable);
  CHECK(tapir::update::evaluate(L"1.2.3", L"garbage") ==
        Status::InvalidManifest);
  CHECK(tapir::update::evaluate(L"garbage", L"1.2.3") ==
        Status::InvalidManifest);
}

TEST_CASE("update: statusText returns short UI strings") {
  CHECK(tapir::update::statusText(Status::NoManifest, L"") ==
        L"No update information available");
  CHECK(tapir::update::statusText(Status::InvalidManifest, L"x") ==
        L"Update information is invalid");
  CHECK(tapir::update::statusText(Status::UpToDate, L"1.2.3") ==
        L"You are up to date");
  CHECK(tapir::update::statusText(Status::UpdateAvailable, L"2.0.0") ==
        L"Update available: 2.0.0");
}
