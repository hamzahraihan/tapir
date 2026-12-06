#include "status_format.h"

#include <doctest/doctest.h>

#include <set>
#include <string>
#include <vector>

using tapir::paste::Failure;
using tapir::status::launchFailure;
using tapir::status::pasteFailure;

TEST_CASE("every paste failure maps to a visible sentence") {
    const std::vector<Failure> failures{
        Failure::InvalidTarget,      Failure::RestoreFailed,
        Failure::TimeoutBeforeWrite, Failure::WriteFailed,
        Failure::TimeoutBeforeKeys,  Failure::KeysFailed,
    };

    std::set<std::wstring> seen;
    for (const Failure failure : failures) {
        const std::wstring_view text = pasteFailure(failure);
        REQUIRE_FALSE(text.empty());
        // One sentence: no newline, because the line shares the command bar
        // with the action hints.
        CHECK(text.find(L'\n') == std::wstring_view::npos);
        CHECK(text.rfind(L"Could not paste:", 0) == 0);
        seen.insert(std::wstring(text));
    }

    // Distinct reasons read distinctly. The two focus timeouts are one reason
    // to the user ("that window never took focus"), so they deliberately share
    // a sentence; four of the five other reasons are still told apart.
    CHECK(seen.size() == 5);

    // The never-failed value carries no visible text.
    CHECK(pasteFailure(Failure::None).empty());
}

TEST_CASE("the launch failure is its own sentence") {
    const std::wstring_view text = launchFailure();
    REQUIRE_FALSE(text.empty());
    CHECK(text.rfind(L"Could not open", 0) == 0);
    CHECK(text.find(L'\n') == std::wstring_view::npos);
    // The launch copy must not be reused for a paste failure, so a reader can
    // tell which action failed without consulting the log.
    CHECK(text != pasteFailure(Failure::InvalidTarget));
}
