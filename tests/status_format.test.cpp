#include "status_format.h"

#include <doctest/doctest.h>

#include <set>
#include <string>
#include <vector>

using tapir::paste::Failure;
using tapir::status::clearUnpinnedFailure;
using tapir::status::clearedUnpinned;
using tapir::status::copiedEntry;
using tapir::status::copiedPath;
using tapir::status::copiedText;
using tapir::status::clearAllArmSentence;
using tapir::status::clearAllConfirmLabel;
using tapir::status::copyFailure;
using tapir::status::ctrlZUnavailableInMenu;
using tapir::status::ctrlZUnavailableOnApps;
using tapir::status::noActionMatchesFilter;
using tapir::status::noActionsAvailable;
using tapir::status::undoInvalidatedByCapture;
using tapir::status::pinUnavailableInMenu;
using tapir::status::cutText;
using tapir::status::deleteFailure;
using tapir::status::deletedEntry;
using tapir::status::launchFailure;
using tapir::status::launchFailureGone;
using tapir::status::launchFailureRefused;
using tapir::status::nothingSelected;
using tapir::status::nothingToCopy;
using tapir::status::nothingToCut;
using tapir::status::nothingToUndo;
using tapir::status::pasteFailure;
using tapir::status::pasteNothingSelected;
using tapir::status::pinSizeLimitReached;
using tapir::status::pinUnavailableOnApps;
using tapir::status::pinnedEntry;
using tapir::status::restoredCleared;
using tapir::status::restoredEntry;
using tapir::status::scrolledToMenuItem;
using tapir::status::shiftEnterUnavailableOnApps;
using tapir::status::unpinnedEntry;

TEST_CASE("AM14 menu scroll-first confirmation names the item and the next press") {
    CHECK_EQ(scrolledToMenuItem(L"Copy only"),
             L"Scrolled to \"Copy only\" \u2014 press Enter again");
    CHECK_EQ(scrolledToMenuItem(L""), L"Scrolled to selection \u2014 press Enter again");
    // Same 24-char naming budget as scrolledToEntry.
    CHECK_EQ(scrolledToMenuItem(L"abcdefghijklmnopqrstuvwxyz"),
             L"Scrolled to \"abcdefghijklmnopqrstuvw\u2026\" \u2014 press Enter again");
}

TEST_CASE("every paste failure maps to a visible sentence") {
    const std::vector<Failure> failures{
        Failure::InvalidTarget,      Failure::RestoreFailed,
        Failure::TimeoutBeforeWrite, Failure::WriteFailed,
        Failure::TimeoutBeforeKeys,  Failure::KeysFailed,
    };

    std::set<std::wstring> seen;
    for (const Failure failure : failures) {
        const std::wstring text = pasteFailure(failure);
        REQUIRE_FALSE(text.empty());
        // One sentence: no newline, because the line shares the command bar
        // with the action hints.
        CHECK(text.find(L'\n') == std::wstring_view::npos);
        CHECK(text.rfind(L"\u2715 Could not paste:", 0) == 0);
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
    const std::wstring text = launchFailure();
    REQUIRE_FALSE(text.empty());
    CHECK(text.rfind(L"\u2715 Could not open", 0) == 0);
    CHECK(text.find(L'\n') == std::wstring_view::npos);
    // The launch copy must not be reused for a paste failure, so a reader can
    // tell which action failed without consulting the log.
    CHECK(text != pasteFailure(Failure::InvalidTarget));
}

TEST_CASE("a deleted entry is named by its preview on its own status line, with the undo hint") {
    // AJ12: the preview budget is 24 chars. AE6 gives the sentence its own
    // line, which middle-shortens with the remedy tail kept, so the old
    // 6-char cap (sized for a one-line bar) no longer buys anything - it
    // only made the deleted entry unidentifiable.
    CHECK(deletedEntry(L"curl https://example.com") ==
          L"Deleted \"curl https://example.com\" (Ctrl+Z to undo)");
    CHECK(deletedEntry(L"short") == L"Deleted \"short\" (Ctrl+Z to undo)");
    CHECK(deletedEntry(L"") == L"Deleted clipboard item (Ctrl+Z to undo)");

    const std::wstring longPreview(100, L'a');
    const std::wstring text = deletedEntry(longPreview);
    const std::wstring suffix = L" (Ctrl+Z to undo)";
    // 23 chars kept + ellipsis; the undo tail is intact and there is no
    // embedded newline.
    CHECK(text.size() == std::wstring(L"Deleted \"").size() + 23 + 1 + 1 + suffix.size());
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

TEST_CASE("AB4 the delete sentence tail follows the next-undo truth table") {
    // Text step next (Ctrl+Z consumes it first): say so, short.
    CHECK(deletedEntry(L"short", true) == L"Deleted \"short\" (Ctrl+Z undo text first)");
    CHECK(deletedEntry(L"", true) ==
          L"Deleted clipboard item (Ctrl+Z undo text first)");
    CHECK(clearedUnpinned(3, true) ==
          L"Deleted 3 clipboard items (Ctrl+Z undo text first)");
    // Delete next: the classic tail.
    CHECK(deletedEntry(L"short", false) == L"Deleted \"short\" (Ctrl+Z to undo)");
    CHECK(clearedUnpinned(3, false) == L"Deleted 3 clipboard items (Ctrl+Z to undo)");
}

TEST_CASE("AB5 scroll-first confirmation names the entry and the second Enter") {
    CHECK(tapir::status::scrolledToEntry(L"bravo two", false) ==
          L"Scrolled to \"bravo two\" \u2014 Enter again to paste");
    CHECK(tapir::status::scrolledToEntry(L"Google Chrome", true) ==
          L"Scrolled to \"Google Chrome\" \u2014 Enter again to open");
    CHECK(tapir::status::scrolledToEntry(L"", false) ==
          L"Scrolled to selection \u2014 Enter again to paste");
    // The 24-char offscreen truncation stands (23 + ellipsis).
    const std::wstring longName(100, L'a');
    CHECK(tapir::status::scrolledToEntry(longName, false) ==
          L"Scrolled to \"" + std::wstring(23, L'a') + L"\u2026\" \u2014 Enter again to paste");
    // AC11 B(e): the copy-only path names its own verb, not "paste".
    CHECK(tapir::status::scrolledToEntry(L"bravo two", false, true) ==
          L"Scrolled to \"bravo two\" \u2014 Enter again to copy");
    CHECK(tapir::status::scrolledToEntry(L"", false, true) ==
          L"Scrolled to selection \u2014 Enter again to copy");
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

TEST_CASE("pin and unpin confirmations name the entry like the other past-tense forms") {
    CHECK(pinnedEntry(L"curl https://example.com") == L"Pinned \"curl https://example.com\"");
    CHECK(unpinnedEntry(L"curl https://example.com") == L"Unpinned \"curl https://example.com\"");
    CHECK(pinnedEntry(L"") == L"Pinned clipboard item");
    CHECK(unpinnedEntry(L"") == L"Unpinned clipboard item");

    const std::wstring longPreview(100, L'a');
    const std::wstring pinned = pinnedEntry(longPreview);
    CHECK(pinned.size() == std::wstring(L"Pinned \"").size() + 39 + 1 + 1);
    CHECK(pinned.back() == L'"');
    CHECK(pinned[pinned.size() - 2] == L'\u2026');
    CHECK(pinned.find(L'\n') == std::wstring::npos);
}

TEST_CASE("every failure sentence states the cause and a next action, within one clipped line") {
    const std::vector<std::wstring> failures{
        pasteFailure(Failure::InvalidTarget), pasteFailure(Failure::RestoreFailed),
        pasteFailure(Failure::TimeoutBeforeWrite), pasteFailure(Failure::WriteFailed),
        pasteFailure(Failure::KeysFailed),        launchFailure(),
        launchFailureGone(),                      launchFailureRefused(),
        pinSizeLimitReached(),                    copyFailure(),
        pasteNothingSelected(),                   deleteFailure(),
        clearUnpinnedFailure(),
    };
    for (const std::wstring_view text : failures) {
        CAPTURE(text);
        REQUIRE_FALSE(text.empty());
        // The prescription rides on the same line (the bar clips beyond it):
        // no sentence may outgrow the line it has to share with the hints.
        // Budget is 62 chars (incl. the ✕ marker): the status sentence is
        // drawn at 12pt semibold, and at 680 DIP the segment holds a
        // sentence of this length once competing caps (undo, copy) yield
        // while a sentence shows — longer would lose its remedy tail to
        // ellipsization exactly when it matters most.
        CHECK(text.size() <= 62);
        // Failures carry the ✕ marker; successes and notices do not.
        CHECK(text.rfind(L"\u2715 ", 0) == 0);
        CHECK(text.find(L" \u2014 ") != std::wstring_view::npos);
        CHECK(text.find(L'\n') == std::wstring_view::npos);
    }
    CHECK(pinSizeLimitReached() ==
          L"\u2715 Could not pin: size limit reached \u2014 unpin an entry first");
    CHECK(copyFailure() ==
          L"\u2715 Could not copy: clipboard held by another app \u2014 try again");
    CHECK(pasteNothingSelected() ==
          L"\u2715 Could not paste: nothing selected \u2014 select an item first");
    CHECK(deleteFailure() == L"\u2715 Could not delete: the item could not be removed \u2014 try again");
    CHECK(clearUnpinnedFailure() ==
          L"\u2715 Could not clear: nothing unpinned \u2014 pinned items kept");
    CHECK(pasteFailure(Failure::WriteFailed).size() <= 62);
    CHECK(pasteFailure(Failure::InvalidTarget) ==
          L"\u2715 Could not paste: target window gone \u2014 reopen it, retry");
    CHECK(pasteFailure(Failure::RestoreFailed) ==
          L"\u2715 Could not paste: focus restore failed \u2014 try again");
    CHECK(pasteFailure(Failure::WriteFailed) ==
          L"\u2715 Could not paste: clipboard locked \u2014 close its app, retry");
    CHECK(launchFailure() == L"\u2715 Could not open the app: launch refused \u2014 try again");
    CHECK(launchFailureGone() ==
          L"\u2715 Could not open the app: target is gone \u2014 reinstall it");
    CHECK(launchFailureRefused() ==
          L"\u2715 Could not open the app: Windows refused it \u2014 try again");
    // Every did-nothing sentence carries the ✕ failure marking too.
    CHECK(nothingSelected() == L"\u2715 Nothing selected");
    CHECK(nothingToCopy() == L"\u2715 Nothing to copy");
    CHECK(nothingToCut() == L"\u2715 Nothing to cut");
    CHECK(pinUnavailableOnApps() == L"\u2715 Ctrl+P is unavailable in Apps");
    CHECK(pinUnavailableInMenu() == L"\u2715 Ctrl+P is unavailable in the menu");
    // AF3: wording states what did NOT happen (capability stays as the
    // remedy explanation); Z4 text-first precedence unchanged.
    CHECK(ctrlZUnavailableOnApps() ==
          L"\u2715 Nothing to undo here \u2014 Ctrl+Z undoes text");
    CHECK(ctrlZUnavailableInMenu() ==
          L"\u2715 Nothing to undo here \u2014 Ctrl+Z undoes filter text");
    CHECK(noActionMatchesFilter() == L"\u2715 No action matches the filter");
    CHECK(noActionsAvailable() == L"\u2715 No actions available");
    CHECK(undoInvalidatedByCapture() ==
          L"New copy \u2014 the deletion can no longer be undone");
}

TEST_CASE("the clear-all arm sentence is a plain prompt naming the live count") {
    // No ✕: an arm prompt is neither a failure nor a success.
    // Y1: the chord is not repeated in the sentence (the confirm cap and
    // the keypress itself already named it); the count stays protected.
    CHECK(clearAllArmSentence(1) ==
          L"Press again to delete 1 unpinned item");
    CHECK(clearAllArmSentence(2) ==
          L"Press again to delete 2 unpinned items");
    CHECK(clearAllArmSentence(500) ==
          L"Press again to delete 500 unpinned items");
    CHECK(clearAllArmSentence(500).size() <= 62);
    // Large counts abbreviate so the sentence stays inside the budget.
    CHECK(clearAllArmSentence(12345) ==
          L"Press again to delete 12k+ unpinned items");
    CHECK(clearAllArmSentence(12345).size() <= 62);
    CHECK(clearAllArmSentence(9999).size() <= 62);
    CHECK(clearAllArmSentence(9999).find(L"9999") != std::wstring::npos);
    // X3: the confirm cap label carries the same (abbreviated) count.
    CHECK(clearAllConfirmLabel(1) == L" Delete all (1)");
    CHECK(clearAllConfirmLabel(3) == L" Delete all (3)");
    CHECK(clearAllConfirmLabel(12345) == L" Delete all (12k+)");
    CHECK(clearAllConfirmLabel(9999) == L" Delete all (9999)");
}

TEST_CASE("a cut text is named by what was removed, truncated like the copy forms") {
    CHECK(cutText(L"hello") == L"Cut \"hello\"");
    CHECK(cutText(L"") == L"Cut text");

    const std::wstring longText(100, L'd');
    const std::wstring text = cutText(longText);
    CHECK(text.size() == std::wstring(L"Cut \"").size() + 39 + 1 + 1);
    CHECK(text.back() == L'"');
    CHECK(text[text.size() - 2] == L'\u2026');
    CHECK(text.find(L'\n') == std::wstring::npos);
}

TEST_CASE("shift+enter on apps, the pin size limit, copy failure and dead undo each have a sentence") {
    CHECK(shiftEnterUnavailableOnApps() == L"\u2715 Shift+Enter is unavailable in Apps");
    CHECK(pinSizeLimitReached() ==
          L"\u2715 Could not pin: size limit reached \u2014 unpin an entry first");
    CHECK(copyFailure() ==
          L"\u2715 Could not copy: clipboard held by another app \u2014 try again");
    CHECK(nothingToUndo() == L"\u2715 Nothing to undo");
    const std::vector<std::wstring> sentences{std::wstring(shiftEnterUnavailableOnApps()),
                                              pinSizeLimitReached(), copyFailure(),
                                              std::wstring(nothingToUndo())};
    for (const std::wstring& text : sentences) {
        CHECK_FALSE(text.empty());
        CHECK(text.find(L'\n') == std::wstring::npos);
    }
}

TEST_CASE("a copied clipboard entry is named by its preview, truncated like the deletion") {
    CHECK(copiedEntry(L"curl https://example.com") == L"Copied \"curl https://example.com\"");
    CHECK(copiedEntry(L"") == L"Copied clipboard item");

    const std::wstring longPreview(100, L'a');
    const std::wstring text = copiedEntry(longPreview);
    CHECK(text.size() == std::wstring(L"Copied \"").size() + 39 + 1 + 1);
    CHECK(text.back() == L'"');
    CHECK(text[text.size() - 2] == L'\u2026');
    CHECK(text.find(L'\n') == std::wstring::npos);
}

TEST_CASE("a copied path is named, truncated like the deletion") {
    CHECK(copiedPath(L"C:\\Apps\\Code.exe") == L"Copied path \"C:\\Apps\\Code.exe\"");
    CHECK(copiedPath(L"") == L"Copied path");

    const std::wstring longPath(100, L'b');
    const std::wstring text = copiedPath(longPath);
    CHECK(text.size() == std::wstring(L"Copied path \"").size() + 39 + 1 + 1);
    CHECK(text.back() == L'"');
    CHECK(text[text.size() - 2] == L'\u2026');
}

TEST_CASE("copied search text is named, truncated like the deletion") {
    CHECK(copiedText(L"hello") == L"Copied \"hello\"");
    CHECK(copiedText(L"") == L"Copied text");

    const std::wstring longText(100, L'c');
    const std::wstring text = copiedText(longText);
    CHECK(text.size() == std::wstring(L"Copied \"").size() + 39 + 1 + 1);
    CHECK(text.back() == L'"');
    CHECK(text[text.size() - 2] == L'\u2026');
}

TEST_CASE("AD2/AD6/AD11 notice sentences are plain (no failure mark)") {
    CHECK(tapir::status::nothingAfterCursor() == L"Nothing after the cursor");
    CHECK(tapir::status::clearAllCancelled() == L"Clear-all cancelled");
    CHECK(tapir::status::detailsUnavailableInMenu() ==
          L"\u2715 Ctrl+D is unavailable in the menu");
}

TEST_CASE("AE9: uniform severity rule - failed invocations carry the mark, notices do not") {
    // ✕ = the invoked action could not be performed (failure with a
    // remedy, a mode-unavailable chord, or nothing to act on).
    CHECK(tapir::status::detailsClipboardOnly() ==
          L"\u2715 Details are for clipboard entries");
    CHECK(tapir::status::pasteUnavailable() ==
          L"\u2715 Could not paste: clipboard unavailable \u2014 copy text first");
    CHECK(tapir::status::copyTooLarge() ==
          L"\u2715 Copy too large to save \u2014 copy something smaller");
    CHECK(tapir::status::nothingSelected().starts_with(L"\u2715 "));
    CHECK(tapir::status::pinUnavailableOnApps().starts_with(L"\u2715 "));
    // Plain notices: a no-op location explanation, a cancellation, a
    // capture-invalidation truth, and the arm prompt carry no mark.
    CHECK_FALSE(tapir::status::nothingAfterCursor().starts_with(L"\u2715"));
    CHECK_FALSE(tapir::status::clearAllCancelled().starts_with(L"\u2715"));
    CHECK_FALSE(tapir::status::undoInvalidatedByCapture().starts_with(L"\u2715"));
    CHECK_FALSE(tapir::status::clearAllArmSentence(3).starts_with(L"\u2715"));
}

TEST_CASE("a restored clear-all names how many entries came back") {
    CHECK(restoredCleared(0).empty());
    CHECK(restoredCleared(1) == L"Restored 1 clipboard item");
    CHECK(restoredCleared(12) == L"Restored 12 clipboard items");
}

TEST_CASE("AF11(iii) clipboard-empty notice is plain") {
    CHECK(tapir::status::clipboardEmpty() == L"Clipboard is empty");
}
