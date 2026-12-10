#include "status_format.h"

#include <doctest/doctest.h>

#include <set>
#include <string>
#include <vector>

using tapir::paste::Failure;
using tapir::status::clearedUnpinned;
using tapir::status::deletedEntry;
using tapir::status::launchFailure;
using tapir::status::pasteFailure;
using tapir::status::restoredCleared;
using tapir::status::restoredEntry;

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

TEST_CASE("a deleted entry is named by its preview on one line, with the undo hint") {
    CHECK(deletedEntry(L"curl https://example.com") ==
          L"Deleted \"curl https://example.com\" (Ctrl+Z to undo)");
    CHECK(deletedEntry(L"") == L"Deleted clipboard item (Ctrl+Z to undo)");

    const std::wstring longPreview(100, L'a');
    const std::wstring text = deletedEntry(longPreview);
    const std::wstring suffix = L" (Ctrl+Z to undo)";
    CHECK(text.size() == std::wstring(L"Deleted \"").size() + 39 + 1 + 1 + suffix.size());
    CHECK(text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0);
    CHECK(text[text.size() - suffix.size() - 1] == L'"');
    CHECK(text[text.size() - suffix.size() - 2] == L'\u2026');
    CHECK(text.find(L'\n') == std::wstring::npos);
}

TEST_CASE("a clear-all names how many entries were removed, with the undo hint") {
    CHECK(clearedUnpinned(0).empty());
    CHECK(clearedUnpinned(1) == L"Deleted 1 clipboard item (Ctrl+Z to undo)");
    CHECK(clearedUnpinned(12) == L"Deleted 12 clipboard items (Ctrl+Z to undo)");
}

TEST_CASE("a restored entry is named by its preview, truncated like the deletion") {
    CHECK(restoredEntry(L"curl https://example.com") == L"Restored \"curl https://example.com\"");
    CHECK(restoredEntry(L"") == L"Restored clipboard item");

    const std::wstring longPreview(100, L'a');
    const std::wstring text = restoredEntry(longPreview);
    CHECK(text.size() == std::wstring(L"Restored \"").size() + 39 + 1 + 1);
    CHECK(text.back() == L'"');
    CHECK(text[text.size() - 2] == L'\u2026');
    CHECK(text.find(L'\n') == std::wstring::npos);
}

TEST_CASE("a restored clear-all names how many entries came back") {
    CHECK(restoredCleared(0).empty());
    CHECK(restoredCleared(1) == L"Restored 1 clipboard item");
    CHECK(restoredCleared(12) == L"Restored 12 clipboard items");
}
