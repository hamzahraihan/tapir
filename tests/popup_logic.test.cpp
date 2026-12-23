#include <doctest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "input.h"
#include "popup_logic.h"

namespace {

using tapir::input::TextBuffer;
using tapir::popup::accessibleRootDescription;
using tapir::popup::emptyLabelHeightDip;
using tapir::popup::forSelectedItemLabel;
using tapir::popup::keycapHeightDip;
using tapir::popup::menuCardPaddingDip;
using tapir::popup::menuRowHeightDip;
using tapir::popup::menuRowPaddingDip;
using tapir::popup::menuTopGapDip;
using tapir::popup::pillHeightDip;
using tapir::popup::pinGlyphHeightDip;
using tapir::popup::sectionHeaderHeightDip;
using tapir::popup::accessibleRowCount;
using tapir::popup::commandBarHeightDip;
using tapir::popup::detailsEntryIndex;
using tapir::popup::menuNamesItem;
using tapir::popup::queryChangedByEdit;
using tapir::popup::resultRowHeightDip;
using tapir::popup::searchRowHeightDip;
using tapir::popup::selectionAnnounceable;
using tapir::popup::slideVisibleRow;
using tapir::popup::appKindLabel;
using tapir::popup::cappedFullText;
using tapir::popup::BarLayoutDecision;
using tapir::popup::clearAllConfirmed;
using tapir::popup::commandBarHeightDip;
using tapir::popup::decideBarLayout;
using tapir::popup::detailsFooterBandDip;
using tapir::popup::detailsFooterBoxDip;
using tapir::popup::iconTileSizeDip;
using tapir::popup::ModeQueryBuffers;
using tapir::popup::menuTargetAnnouncement;
using tapir::popup::pageClampedIndex;
using tapir::popup::pinCapLabel;
using tapir::popup::pinMenuLabel;
using tapir::popup::retainingModeSwitch;
using tapir::popup::EnterAction;
using tapir::popup::enterAction;
using tapir::popup::filterMoreActions;
using tapir::popup::frequentRowCount;
using tapir::popup::ghostSuffix;
using tapir::popup::ghostVisible;
using tapir::popup::hasVisibleQuery;
using tapir::popup::interpolateHeight;
using tapir::popup::kResultRowRightInsetDip;
using tapir::popup::ensureSelectionVisible;
using tapir::popup::listScrollThumb;
using tapir::popup::listVisible;
using tapir::popup::motionAllowed;
using tapir::popup::MoreAction;
using tapir::popup::MoreItem;
using tapir::popup::moreActions;
using tapir::popup::moreMenuRowAtPoint;
using tapir::popup::needsEmptyState;
using tapir::popup::pinMarkerLayout;
using tapir::popup::resultRowAtY;
using tapir::popup::resultRowHitTestAllowed;
using tapir::popup::resultRowInViewport;
using tapir::popup::selectionOffscreen;
using tapir::popup::showUndoHint;
using tapir::popup::modePillAt;
using tapir::popup::wheelScrollOffset;
using tapir::popup::tryAcceptGhost;

}  // namespace

TEST_CASE("listVisible: compact + apps + empty query hides the list") {
    CHECK_FALSE(hasVisibleQuery(L""));
    CHECK_FALSE(listVisible(true, true, L""));
}

TEST_CASE("listVisible: whitespace query counts as non-empty") {
    CHECK(hasVisibleQuery(L" "));
    CHECK(listVisible(true, true, L" "));
}

TEST_CASE("listVisible: clipboard mode shows the list with an empty query") {
    CHECK(listVisible(true, false, L""));
}

TEST_CASE("listVisible: non-compact mode always shows the list") {
    CHECK(listVisible(false, true, L""));
    CHECK(listVisible(false, false, L""));
}

TEST_CASE("empty state is required whenever a visible list has no rows") {
    CHECK(needsEmptyState(true, 0));
    CHECK_FALSE(needsEmptyState(true, 1));
    CHECK_FALSE(needsEmptyState(false, 0));
}

TEST_CASE("app kind label shows only when the app differs from the common case") {
    // Packaged (Store) apps, from either source.
    CHECK_EQ(appKindLabel(true, true, L"AppsFolder"), L"Store app");
    CHECK_EQ(appKindLabel(true, true, L"Start Menu"), L"Store app");
    // Plain Start Menu shortcuts keep their source label.
    CHECK_EQ(appKindLabel(false, false, L"Start Menu"), L"Start Menu");
    // The common desktop case shows no subtitle at all.
    CHECK(appKindLabel(false, true, L"AppsFolder").empty());
    CHECK(appKindLabel(false, true, L"Start Menu").empty());
    CHECK(appKindLabel(false, false, L"App").empty());
    CHECK(appKindLabel(false, false, L"").empty());
}

TEST_CASE("ghost suffix completes a literal case-insensitive prefix") {
    CHECK_EQ(ghostSuffix(L"Visual Studio Code", L"vis"), L"ual Studio Code");
    CHECK_EQ(ghostSuffix(L"Visual Studio Code", L"VIS"), L"ual Studio Code");
}

TEST_CASE("ghost suffix completes a fuzzy match with gaps") {
    CHECK_EQ(ghostSuffix(L"Visual Studio Code", L"vsc"), L"ode");
}

TEST_CASE("ghost suffix is empty for empty query and non-matching candidate") {
    CHECK(ghostSuffix(L"Visual Studio Code", L"").empty());
    CHECK(ghostSuffix(L"Visual Studio Code", L"zzz").empty());
}

TEST_CASE("ghost suffix does not depend on mode") {
    const std::wstring_view title = L"Visual Studio Code";
    const std::wstring_view query = L"vsc";
    const auto first = ghostSuffix(title, query);
    const auto second = ghostSuffix(title, query);
    CHECK_EQ(first, second);
    CHECK_EQ(first, L"ode");
}

TEST_CASE("ghost is visible only with a suffix, collapsed selection, caret at end") {
    CHECK(ghostVisible(L"ome", L"chr", 3, true));
    CHECK_FALSE(ghostVisible(L"", L"chr", 3, true));
    CHECK_FALSE(ghostVisible(L"ome", L"", 0, true));
    CHECK_FALSE(ghostVisible(L"ome", L"chr", 2, true));
    CHECK_FALSE(ghostVisible(L"ome", L"chr", 3, false));
}

TEST_CASE("Right at end accepts the ghost and parks the caret at the end") {
    TextBuffer buffer;
    buffer.assign(L"vsc");
    REQUIRE(tryAcceptGhost(buffer, L"Visual Studio Code"));
    CHECK_EQ(buffer.value(), L"Visual Studio Code");
    CHECK_EQ(buffer.caret(), buffer.value().size());
    CHECK_FALSE(buffer.hasSelection());
    // AF11(vi): ghost accept pushes undo state, so Ctrl+Z reverts it.
    CHECK(buffer.hasUndo());
    REQUIRE(buffer.undo());
    CHECK_EQ(buffer.value(), L"vsc");
}

TEST_CASE("Right inside text or with a selection does not accept the ghost") {
    TextBuffer inside;
    inside.assign(L"vsc");
    inside.moveLeft(false);
    CHECK_FALSE(tryAcceptGhost(inside, L"Visual Studio Code"));
    CHECK_EQ(inside.value(), L"vsc");

    TextBuffer selected;
    selected.assign(L"vsc");
    selected.moveHome(false);
    selected.moveRight(true);
    CHECK_FALSE(tryAcceptGhost(selected, L"Visual Studio Code"));
    CHECK_EQ(selected.value(), L"vsc");

    TextBuffer emptyCompletion;
    emptyCompletion.assign(L"vsc");
    CHECK_FALSE(tryAcceptGhost(emptyCompletion, L""));
    CHECK_EQ(emptyCompletion.value(), L"vsc");
}

TEST_CASE("interpolateHeight hits exact endpoints and rounds intermediate heights") {
    CHECK_EQ(interpolateHeight(100, 200, 0.0f), 100);
    CHECK_EQ(interpolateHeight(100, 200, 1.0f), 200);
    CHECK_EQ(interpolateHeight(100, 200, 0.25f), 125);
    CHECK_EQ(interpolateHeight(100, 200, 0.5f), 150);
    CHECK_EQ(interpolateHeight(0, 3, 0.5f), 2);
}

TEST_CASE("motion is gated by both config and client-area setting") {
    CHECK(motionAllowed(true, true));
    CHECK_FALSE(motionAllowed(true, false));
    CHECK_FALSE(motionAllowed(false, true));
    CHECK_FALSE(motionAllowed(false, false));
}

TEST_CASE("Enter launches in apps mode and Shift+Enter copies only in clipboard mode") {
    CHECK(enterAction(true, false) == EnterAction::Launch);
    CHECK(enterAction(true, true) == EnterAction::None);
    CHECK(enterAction(false, false) == EnterAction::Paste);
    CHECK(enterAction(false, true) == EnterAction::CopyOnly);
}

TEST_CASE("pin labels reflect the toggle state in the bar cap and the menu") {
    // Bar cap labels carry the leading space of the cap-label convention.
    CHECK_EQ(pinCapLabel(false), L" Pin");
    CHECK_EQ(pinCapLabel(true), L" Unpin");
    // The menu item names the action that will happen.
    CHECK_EQ(pinMenuLabel(false), L"Pin");
    CHECK_EQ(pinMenuLabel(true), L"Unpin");
    // The static filter label still matches both spellings for filtering.
    // "unpin" also matches "Delete all unpinned" (it contains the word);
    // the toggle still filters first, in list order.
    MoreItem out[6]{};
    CHECK_EQ(filterMoreActions(false, false, true, L"unpin", out), 2U);
    CHECK(out[0].action == MoreAction::TogglePin);
    CHECK(out[1].action == MoreAction::ClearAllUnpinned);
    CHECK_EQ(out[1].label, L"Delete all unpinned");
}

TEST_CASE("pageClampedIndex pages like the list and clamps at both ends") {
    CHECK_EQ(pageClampedIndex(0, 4, 10), 4);
    CHECK_EQ(pageClampedIndex(8, 4, 10), 9);
    CHECK_EQ(pageClampedIndex(1, -4, 10), 0);
    CHECK_EQ(pageClampedIndex(5, -10, 10), 0);
    CHECK_EQ(pageClampedIndex(0, -1, 10), 0);
    CHECK_EQ(pageClampedIndex(3, 4, 0), 0);
}

TEST_CASE("cappedFullText bounds the appended help text with an ellipsis") {
    CHECK_EQ(cappedFullText(L"short"), L"short");
    // AJ6: the row subtitle is a distilled announcement, not a 4 KB dump;
    // the details-pane document node carries the full text.
    const std::wstring atCap(160, L'b');
    CHECK_EQ(cappedFullText(atCap), atCap);
    const std::wstring overCap(5000, L'a');
    const std::wstring capped = cappedFullText(overCap);
    CHECK_EQ(capped.size(), 160U + 1U);
    CHECK_EQ(capped.back(), L'\u2026');
    CHECK_EQ(capped.substr(0, 160), std::wstring(160, L'a'));
}

TEST_CASE("AJ9 details thumb drag maps to a clamped scroll offset") {
    // No thumb travel or nothing to scroll: the drag moves nothing.
    CHECK_EQ(tapir::popup::detailsScrollForThumbTop(10.0f, 100.0f, 100.0f, 500.0f), 0.0f);
    CHECK_EQ(tapir::popup::detailsScrollForThumbTop(10.0f, 100.0f, 20.0f, 0.0f), 0.0f);
    // Track-relative thumb top maps linearly onto [0, maxScroll].
    CHECK_EQ(tapir::popup::detailsScrollForThumbTop(0.0f, 100.0f, 20.0f, 400.0f), 0.0f);
    CHECK_EQ(tapir::popup::detailsScrollForThumbTop(80.0f, 100.0f, 20.0f, 400.0f), 400.0f);
    CHECK_EQ(tapir::popup::detailsScrollForThumbTop(40.0f, 100.0f, 20.0f, 400.0f), 200.0f);
    // Overshoot clamps instead of scrolling past the measured maximum.
    CHECK_EQ(tapir::popup::detailsScrollForThumbTop(400.0f, 100.0f, 20.0f, 400.0f), 400.0f);
}

TEST_CASE("selectionAnnounceable follows the scroll window, not page one") {
    CHECK(selectionAnnounceable(0, 0, 8));
    CHECK(selectionAnnounceable(7, 0, 8));
    CHECK_FALSE(selectionAnnounceable(8, 0, 8));
    // Past page 1: absolute index beyond the window size still announces
    // while it sits inside the scrolled viewport.
    CHECK(selectionAnnounceable(12, 8, 8));
    CHECK_FALSE(selectionAnnounceable(7, 8, 8));
    CHECK_FALSE(selectionAnnounceable(16, 8, 8));
    CHECK_FALSE(selectionAnnounceable(0, 0, 0));
}

TEST_CASE("menuNamesItem is the single band-presence predicate") {
    CHECK(menuNamesItem(true, true));
    CHECK_FALSE(menuNamesItem(true, false));
    CHECK_FALSE(menuNamesItem(false, true));
    CHECK_FALSE(menuNamesItem(false, false));
}

TEST_CASE("detailsEntryIndex resolves absolute indices regardless of viewport") {
    // Viewport-independent: a wheel-scrolled-offscreen (or above-window)
    // selection still resolves to its absolute index.
    CHECK_EQ(detailsEntryIndex(0, 20), 0);
    CHECK_EQ(detailsEntryIndex(7, 20), 7);
    CHECK_EQ(detailsEntryIndex(12, 20), 12);
    CHECK_EQ(detailsEntryIndex(19, 20), 19);
    // Out of range: no valid selection.
    CHECK_EQ(detailsEntryIndex(20, 20), -1);
    CHECK_EQ(detailsEntryIndex(25, 20), -1);
    CHECK_EQ(detailsEntryIndex(0, 0), -1);
}

TEST_CASE("queryChangedByEdit detects text-changing edits only") {
    CHECK_FALSE(queryChangedByEdit(L"chr", L"chr"));
    CHECK(queryChangedByEdit(L"chr", L"ch"));
    CHECK(queryChangedByEdit(L"ch", L"chr"));
    CHECK(queryChangedByEdit(L"", L"x"));
    CHECK_FALSE(queryChangedByEdit(L"", L""));
}

TEST_CASE("slideVisibleRow underflows to -1 above the window") {
    CHECK_EQ(slideVisibleRow(12, 8), 12 - 8);
    CHECK_EQ(slideVisibleRow(8, 8), 0);
    CHECK_EQ(slideVisibleRow(7, 8), -1);
    CHECK_EQ(slideVisibleRow(0, 5), -1);
}

TEST_CASE("AO13 only a one-row selection move animates the slide") {
    CHECK(tapir::popup::selectionSlideAdjacent(3, 4));
    CHECK(tapir::popup::selectionSlideAdjacent(4, 3));
    CHECK_FALSE(tapir::popup::selectionSlideAdjacent(3, 3));
    CHECK_FALSE(tapir::popup::selectionSlideAdjacent(0, 8));
    CHECK_FALSE(tapir::popup::selectionSlideAdjacent(8, 0));
}

TEST_CASE("scaled row heights match the bases at factor 1 and round up sensibly") {
    CHECK_EQ(searchRowHeightDip(1.0f), 62.0f);
    CHECK_EQ(resultRowHeightDip(1.0f), 48.0f);
    CHECK_EQ(commandBarHeightDip(1.0f), 40.0f);
    CHECK_EQ(searchRowHeightDip(1.5f), 93.0f);
    CHECK_EQ(resultRowHeightDip(1.5f), 72.0f);
    CHECK_EQ(commandBarHeightDip(1.5f), 60.0f);
    CHECK_EQ(searchRowHeightDip(2.0f), 124.0f);
    CHECK_EQ(resultRowHeightDip(2.0f), 96.0f);
    CHECK_EQ(commandBarHeightDip(2.0f), 80.0f);
    CHECK_EQ(searchRowHeightDip(1.25f), 78.0f);
}

TEST_CASE("no selection withholds row-dependent actions but keeps context actions") {
    // AB1: Help is a context action, offered even with no selection.
    const auto appsItems = moreActions(true, false, false);
    REQUIRE_EQ(appsItems.size(), 2U);
    CHECK(appsItems[0].action == MoreAction::Settings);
    CHECK(appsItems[1].action == MoreAction::Help);
    const auto packagedItems = moreActions(true, true, false);
    REQUIRE_EQ(packagedItems.size(), 2U);
    CHECK(packagedItems[0].action == MoreAction::Settings);
    CHECK(packagedItems[1].action == MoreAction::Help);

    const auto clipboardItems = moreActions(false, false, false);
    REQUIRE_EQ(clipboardItems.size(), 4U);
    CHECK(clipboardItems[0].action == MoreAction::ClearAllUnpinned);
    CHECK(clipboardItems[1].action == MoreAction::ToggleDetails);
    CHECK(clipboardItems[2].action == MoreAction::Settings);
    CHECK(clipboardItems[3].action == MoreAction::Help);

    MoreItem out[8]{};
    CHECK_EQ(filterMoreActions(false, false, false, L"", out), 4U);
    CHECK_EQ(filterMoreActions(false, false, false, L"paste", out), 0U);
    CHECK_EQ(filterMoreActions(false, false, false, L"details", out), 1U);
    CHECK_EQ(filterMoreActions(true, false, false, L"", out), 2U);
    CHECK_EQ(filterMoreActions(true, false, false, L"help", out), 1U);
    CHECK_EQ(filterMoreActions(true, false, false, L"settings", out), 1U);
}

TEST_CASE("AB1 help items list the core chords and modes") {
    const auto items = tapir::popup::helpItems();
    // AG8e: explanations grouped under 5 captions. AJ3 adds the two rules
    // the key list never explained (the Esc ladder, hover-vs-selection);
    // AJ8 adds the edit-chords clarification.
    REQUIRE_EQ(items.size(), 27U);
    CHECK(items[0].action == MoreAction::HelpHeader);
    CHECK_EQ(items[0].label, L"Modes");
    CHECK_EQ(items[1].label, L"Tab — switch Apps / Clipboard");
    CHECK(items[2].action == MoreAction::HelpHeader);
    CHECK_EQ(items[2].label, L"Keyboard");
    CHECK_EQ(items[3].label, L"Enter — open / paste selected");
    CHECK_EQ(items[4].label, L"Shift+Enter — copy only (Clipboard)");
    CHECK_EQ(items[5].label, L"Ctrl+K — actions menu");
    CHECK_EQ(items[6].label, L"F1 — this help list");
    CHECK_EQ(items[7].label, L"Esc — close menu / dismiss / clear / hide");
    // AJ3: the ladder behind the Esc line, in press order.
    CHECK_EQ(items[8].label,
             L"Esc ladder — menu, then status, then hide; Esc again clears the kept query");
    // AC10: the previously omitted chords/mouse paths, one line each.
    CHECK_EQ(items[9].label, L"PageUp/PageDown — move by page");
    CHECK_EQ(items[10].label, L"Ctrl+PageUp/PageDown — scroll details pane");
    CHECK_EQ(items[11].label, L"Ctrl+Shift+Delete — delete all unpinned");
    CHECK_EQ(items[12].label, L"Right — accept ghost completion");
    CHECK(items[13].action == MoreAction::HelpHeader);
    CHECK_EQ(items[13].label, L"Editing");
    CHECK_EQ(items[14].label, L"Del — delete entry or forward-delete text");
    CHECK_EQ(items[15].label, L"Ctrl+Z — undo text / deletion");
    // AJ8: Ctrl+C/X/V act on the query, not the highlighted entry.
    CHECK_EQ(items[16].label, L"Ctrl+C/X/V — edit the query, not the entry");
    CHECK_EQ(items[17].label, L"Ctrl+D (clipboard) — toggle details pane");
    // AD11: caret-end Delete, qualified Ctrl+D (above), two-press Enter.
    CHECK_EQ(items[18].label, L"Del at end — nothing after the cursor");
    CHECK(items[19].action == MoreAction::HelpHeader);
    CHECK_EQ(items[19].label, L"Mouse");
    // AJ3: the one recitable rule behind the split targeting.
    CHECK_EQ(items[20].label, L"Hover row — caps target it, keys stay on the selection");
    CHECK_EQ(items[21].label, L"Right-click row — actions menu");
    CHECK_EQ(items[22].label, L"Click a cap — run its action");
    // AL6/AL8/AN5: the actions-menu entries and the Settings route, named
    // for mouse users (their bar caps are restored by AN5; the menu path
    // stays named here).
    CHECK_EQ(items[23].label, L"Right-click row — Copy only / Toggle details");
    CHECK_EQ(items[24].label, L"Settings — actions menu entry or tray icon");
    CHECK(items[25].action == MoreAction::HelpHeader);
    CHECK_EQ(items[25].label, L"Offscreen");
    CHECK_EQ(items[26].label, L"Enter offscreen — scrolls first, press again");
    std::size_t explanations = 0;
    for (const auto& item : items) {
        if (item.action == MoreAction::HelpHeader) continue;
        CHECK(item.action == MoreAction::HelpText);
        ++explanations;
    }
    CHECK_EQ(explanations, 22U);
    MoreItem out[28]{};
    CHECK_EQ(tapir::popup::filterHelpItems(L"", out), 27U);
    CHECK_EQ(tapir::popup::filterHelpItems(L"tab", out), 1U);
    CHECK_EQ(tapir::popup::filterHelpItems(L"ctrl+z", out), 1U);
    // AD11: "page" also subsequence-matches "press again" in the offscreen
    // entry, and AJ3's hover rule contains p-a-g-e across "caps target".
    CHECK_EQ(tapir::popup::filterHelpItems(L"page", out), 4U);
    // AG8e: captions are structure, not matches - even a caption word
    // finds only explanation rows (none here).
    CHECK_EQ(tapir::popup::filterHelpItems(L"mouse", out), 0U);
}

TEST_CASE("AM3 production more-items buffer fits the full unfiltered help list") {
    // The production buffer is popup::kMaxMoreActions (AppState::moreItems);
    // at 24 the unfiltered help silently dropped its last three rows.
    std::array<tapir::popup::MoreItem, tapir::popup::kMaxMoreActions> out{};
    CHECK_EQ(tapir::popup::filterHelpItems(L"", out), 27U);
    CHECK_EQ(out[24].label, L"Settings — actions menu entry or tray icon");
    CHECK(out[25].action == tapir::popup::MoreAction::HelpHeader);
    CHECK_EQ(out[25].label, L"Offscreen");
    CHECK_EQ(out[26].label, L"Enter offscreen — scrolls first, press again");
}

TEST_CASE("AG8e menu stepping skips group captions") {
    using tapir::popup::menuRowSelectable;
    using tapir::popup::menuStepIndex;
    using tapir::popup::MoreAction;
    using tapir::popup::MoreItem;
    const std::array<MoreItem, 5> rows{{
        MoreItem{MoreAction::HelpHeader, L"Header"},
        MoreItem{MoreAction::HelpText, L"one"},
        MoreItem{MoreAction::HelpHeader, L"Header2"},
        MoreItem{MoreAction::HelpText, L"two"},
        MoreItem{MoreAction::HelpText, L"three"},
    }};
    CHECK_FALSE(menuRowSelectable(rows[0]));
    CHECK(menuRowSelectable(rows[1]));
    // Down from a caption lands on the next explanation; up skips back.
    CHECK_EQ(menuStepIndex(rows, 0, 1), 1);
    CHECK_EQ(menuStepIndex(rows, 2, -1), 1);
    CHECK_EQ(menuStepIndex(rows, 1, 1), 3);
    // Clamped at the ends, never on a caption.
    CHECK_EQ(menuStepIndex(rows, 4, 1), 4);
    CHECK_EQ(menuStepIndex(rows, 0, -1), 1);
    // Delta 0 normalizes a caption onto the next selectable row.
    CHECK_EQ(menuStepIndex(rows, 0, 0), 1);
    CHECK_EQ(menuStepIndex(rows, 2, 0), 3);
}

TEST_CASE("AG6 apps empty-state wording follows index state, not the query") {
    using tapir::popup::appsEmptyLabel;
    using tapir::popup::kAppsSlowLoadMs;
    // Building (or age unknown): the loading sentence, unchanged.
    CHECK_EQ(appsEmptyLabel(false, 0, false, -1), L"Loading apps...");
    CHECK_EQ(appsEmptyLabel(false, 0, true, 1000), L"Loading apps...");
    // Never ready past the threshold: admit it and name the rescan path.
    // The threshold is strict ("past 15 s"): exactly at it still loads.
    CHECK_EQ(appsEmptyLabel(false, 0, false, kAppsSlowLoadMs), L"Loading apps...");
    CHECK_EQ(appsEmptyLabel(false, 0, false, kAppsSlowLoadMs + 1),
             L"Apps did not load \u2014 use Refresh app index in the tray menu");
    // AH verifier: an EMPTY cached snapshot marks the index ready before the
    // first real build publishes; the in-flight build age must still admit a
    // stuck build instead of claiming `No apps found`.
    CHECK_EQ(appsEmptyLabel(true, 0, false, kAppsSlowLoadMs + 1),
             L"Apps did not load \u2014 use Refresh app index in the tray menu");
    CHECK_EQ(appsEmptyLabel(true, 0, false, 1000), L"Loading apps...");
    // Ready but empty: never blame the query, even when one was typed.
    CHECK_EQ(appsEmptyLabel(true, 0, false, -1), L"No apps found");
    CHECK_EQ(appsEmptyLabel(true, 0, true, -1), L"No apps found");
    // Ready with apps: only a non-empty query with zero matches blames it.
    CHECK_EQ(appsEmptyLabel(true, 42, true, -1),
             L"No results \u2014 try fewer letters");
    // (The ready + apps + empty-query case cannot be empty; the fallback
    // stays neutral rather than blaming a query that does not exist.)
    CHECK_EQ(appsEmptyLabel(true, 42, false, -1), L"No results");
}

TEST_CASE("accessible root description falls back to the empty-state label") {
    CHECK_EQ(accessibleRootDescription(L"Could not paste", L"Nothing copied yet", true),
             L"Could not paste");
    CHECK_EQ(accessibleRootDescription(L"", L"Nothing copied yet", true), L"Nothing copied yet");
    CHECK_EQ(accessibleRootDescription(L"", L"label anyway", false), L"");
    CHECK_EQ(accessibleRootDescription(L"", L"", true), L"");
}

TEST_CASE("menu target announcement names the item and the action count") {
    CHECK_EQ(menuTargetAnnouncement(L"Google Chrome", 4), L"For Google Chrome, 4 actions");
    CHECK_EQ(menuTargetAnnouncement(L"Open", 1), L"For Open, 1 action");
    CHECK_EQ(menuTargetAnnouncement(L"", 4), L"More actions, 4 actions");
    CHECK_EQ(menuTargetAnnouncement(L"", 0), L"More actions, 0 actions");
}

TEST_CASE("retainingModeSwitch keeps each mode's query across Tab switches") {
    ModeQueryBuffers buffers;
    std::wstring live = L"chr";
    retainingModeSwitch(buffers, false, live);
    CHECK_EQ(live, L"");
    live = L"curl";
    retainingModeSwitch(buffers, true, live);
    CHECK_EQ(live, L"chr");
    // Clearing the live query before switching away clears the retained copy.
    live.clear();
    retainingModeSwitch(buffers, false, live);
    CHECK_EQ(live, L"curl");
    retainingModeSwitch(buffers, true, live);
    CHECK_EQ(live, L"");
}

TEST_CASE("band heights scale with the text factor and are identical at 1.0") {
    // Identity at factor 1 must be byte-identical to today's constants.
    CHECK_EQ(sectionHeaderHeightDip(1.0f), 28.0f);
    CHECK_EQ(menuRowHeightDip(1.0f), 36.0f);
    // AQ6: help rows are two action rows tall (wrapped explanations).
    CHECK_EQ(tapir::popup::helpMenuRowHeightDip(1.0f), 72.0f);
    CHECK_EQ(tapir::popup::menuRowPitchDip(true, 1.0f), 72.0f);
    CHECK_EQ(tapir::popup::menuRowPitchDip(false, 1.0f), 36.0f);
    CHECK_EQ(tapir::popup::menuRowPitchDip(true, 1.5f), 108.0f);
    CHECK_EQ(keycapHeightDip(1.0f), 22.0f);
    CHECK_EQ(pillHeightDip(1.0f), 24.0f);
    CHECK_EQ(pinGlyphHeightDip(1.0f), 20.0f);
    CHECK_EQ(emptyLabelHeightDip(1.0f), 20.0f);
    // AV6: the caret (1 DIP) and IME underline (2 DIP) follow the text factor,
    // rounded to whole DIP (never a hairline beside enlarged glyphs).
    CHECK_EQ(tapir::popup::textStrokeDip(1.0f, 1.0f), 1.0f);
    CHECK_EQ(tapir::popup::textStrokeDip(1.0f, 1.5f), 2.0f);
    CHECK_EQ(tapir::popup::textStrokeDip(1.0f, 2.0f), 2.0f);
    CHECK_EQ(tapir::popup::textStrokeDip(2.0f, 1.0f), 2.0f);
    CHECK_EQ(tapir::popup::textStrokeDip(2.0f, 1.5f), 3.0f);
    CHECK_EQ(tapir::popup::textStrokeDip(2.0f, 2.0f), 4.0f);
    CHECK_EQ(menuTopGapDip(1.0f), 8.0f);
    CHECK_EQ(menuRowPaddingDip(1.0f), 6.0f);
    CHECK_EQ(menuCardPaddingDip(1.0f), 12.0f);
    CHECK_EQ(sectionHeaderHeightDip(1.5f), 42.0f);
    CHECK_EQ(menuRowHeightDip(1.5f), 54.0f);
    CHECK_EQ(keycapHeightDip(1.5f), 33.0f);
    CHECK_EQ(pillHeightDip(2.0f), 48.0f);
    CHECK_EQ(pinGlyphHeightDip(2.0f), 40.0f);
    CHECK_EQ(emptyLabelHeightDip(2.0f), 40.0f);
    CHECK_EQ(menuTopGapDip(2.0f), 16.0f);
    CHECK_EQ(menuRowPaddingDip(2.0f), 12.0f);
    CHECK_EQ(menuCardPaddingDip(2.0f), 24.0f);
    // Monotonic non-decreasing across the supported range.
    for (float f = 1.0f; f < 2.0f; f += 0.25f) {
        CHECK(sectionHeaderHeightDip(f + 0.25f) >= sectionHeaderHeightDip(f));
        CHECK(menuRowHeightDip(f + 0.25f) >= menuRowHeightDip(f));
        CHECK(keycapHeightDip(f + 0.25f) >= keycapHeightDip(f));
    }
}

TEST_CASE("AS1 help captions use the compact section pitch") {
    using tapir::popup::menuRowBandDip;
    using tapir::popup::menuRowsHeightDip;
    // A caption is structure, not a two-line explanation.
    CHECK_EQ(menuRowBandDip(true, true, 1.0f), 28.0f);
    CHECK_EQ(menuRowBandDip(true, false, 1.0f), 72.0f);
    CHECK_EQ(menuRowBandDip(false, false, 1.0f), 36.0f);
    for (float f = 1.0f; f <= 2.0f; f += 0.25f) {
        CHECK(menuRowBandDip(true, true, f) <
              menuRowBandDip(true, false, f));
    }
    const std::array<bool, 4> flags{false, true, false, false};
    CHECK_EQ(menuRowsHeightDip(flags, true, 1.0f, 0, 4), 244.0f); // 72+28+72+72
    CHECK_EQ(menuRowsHeightDip(flags, true, 1.0f, 1, 2), 100.0f); // 28+72
    // Missing flags read as explanation rows.
    CHECK_EQ(menuRowsHeightDip({}, true, 1.0f, 0, 2), 144.0f);
    CHECK_EQ(menuRowsHeightDip(flags, true, 1.0f, 3, 1), 72.0f); // past the end
}

TEST_CASE("AS1 mixed menu viewport counts captions at their own height") {
    using tapir::popup::menuVisibleMixedRowCount;
    // Rows: caption 28, explanation 72, explanation 72, caption 28, ...
    const std::array<bool, 6> flags{true, false, false, true, false, false};
    // 28 + 72 + 72 = 172 fits in 171? No - three rows need 172.
    CHECK_EQ(menuVisibleMixedRowCount(171.0f, 1.0f, true, flags, 0, 6), 2U);
    CHECK_EQ(menuVisibleMixedRowCount(172.0f, 1.0f, true, flags, 0, 6), 3U);
    // Same rows at the uniform explanation pitch fit fewer.
    CHECK_EQ(menuVisibleMixedRowCount(172.0f, 1.0f, true, {}, 0, 6), 2U);
    // Starting on an explanation row skips the first caption's saving.
    CHECK_EQ(menuVisibleMixedRowCount(172.0f, 1.0f, true, flags, 1, 6), 3U);
    // Never invisible, never past the end.
    CHECK_EQ(menuVisibleMixedRowCount(0.0f, 1.0f, true, flags, 0, 6), 1U);
    CHECK_EQ(menuVisibleMixedRowCount(200.0f, 1.0f, true, flags, 0, 0), 0U);
    CHECK_EQ(menuVisibleMixedRowCount(200.0f, 1.0f, true, flags, 5, 6), 1U);
}

TEST_CASE("AS1 menu hit-testing follows mixed caption heights") {
    constexpr float search = 62.0f;
    constexpr float pitch = 72.0f;
    constexpr float caption = 28.0f;
    const std::array<bool, 3> flags{true, false, false};
    const float top = search + 8.0f + 6.0f; // top gap + row padding
    // Caption band is compact: row 1 starts after 28, not 72.
    CHECK_EQ(moreMenuRowAtPoint(30.0f, top + 10.0f, 680.0f, 3, search, pitch,
                                0.0f, 8.0f, 6.0f, 0, 3, flags, caption),
             0);
    CHECK_EQ(moreMenuRowAtPoint(30.0f, top + caption + 10.0f, 680.0f, 3, search,
                                pitch, 0.0f, 8.0f, 6.0f, 0, 3, flags, caption),
             1);
    CHECK_EQ(moreMenuRowAtPoint(30.0f, top + caption + pitch + 10.0f, 680.0f, 3,
                                search, pitch, 0.0f, 8.0f, 6.0f, 0, 3, flags,
                                caption),
             2);
    // Without the flags the same point lands on the caption row instead.
    CHECK_EQ(moreMenuRowAtPoint(30.0f, top + caption + 10.0f, 680.0f, 3, search,
                                pitch),
             0);
}

TEST_CASE("AS1 band thumb maps mixed-height content") {
    using tapir::popup::scrollThumbForBands;
    CHECK_FALSE(scrollThumbForBands(100.0f, 100.0f, 0.0f, 100.0f).show);
    CHECK_FALSE(scrollThumbForBands(0.0f, 100.0f, 0.0f, 100.0f).show);
    const auto top = scrollThumbForBands(200.0f, 100.0f, 0.0f, 100.0f);
    CHECK(top.show);
    CHECK_EQ(top.heightDip, doctest::Approx(50.0f));
    CHECK_EQ(top.offsetDip, doctest::Approx(0.0f));
    const auto bottom = scrollThumbForBands(200.0f, 100.0f, 100.0f, 100.0f);
    CHECK_EQ(bottom.offsetDip, doctest::Approx(50.0f));
    // Offset past the maximum clamps to the track end.
    CHECK_EQ(scrollThumbForBands(200.0f, 100.0f, 500.0f, 100.0f).offsetDip,
             doctest::Approx(50.0f));
    // Minimum thumb height for very tall content.
    CHECK_EQ(scrollThumbForBands(10000.0f, 100.0f, 0.0f, 100.0f).heightDip,
             doctest::Approx(8.0f));
}

TEST_CASE("AS2 hint split keeps the last teaching segment") {
    using tapir::popup::lastHintSegment;
    const auto three = lastHintSegment(
        L"Search apps... \u00B7 Tab: clipboard \u00B7 Ctrl+K: actions");
    CHECK_EQ(three.head, L"Search apps... \u00B7 Tab: clipboard");
    CHECK_EQ(three.tail, L"Ctrl+K: actions");
    const auto two = lastHintSegment(L"Search apps... \u00B7 Tab: clipboard");
    CHECK_EQ(two.head, L"Search apps...");
    CHECK_EQ(two.tail, L"Tab: clipboard");
    const auto one = lastHintSegment(L"Search apps...");
    CHECK_EQ(one.head, L"Search apps...");
    CHECK(one.tail.empty());
    CHECK(lastHintSegment(L"").tail.empty());
}

TEST_CASE("AS5 RTL detection keeps bidi text in one layout") {
    using tapir::popup::textHasRtl;
    CHECK_FALSE(textHasRtl(L""));
    CHECK_FALSE(textHasRtl(L"Visual Studio Code"));
    CHECK(textHasRtl(L"\u05E9\u05DC\u05D5\u05DD"));          // Hebrew
    CHECK(textHasRtl(L"\u0645\u0631\u062D\u0628\u0627"));    // Arabic
    CHECK(textHasRtl(L"notes \u05E9\u05DC\u05D5\u05DD draft"));
}

TEST_CASE("AS4 details pane asks for a real text viewport") {
    using tapir::popup::detailsPaneChromeDip;
    using tapir::popup::detailsPaneMinTextHeightDip;
    CHECK_EQ(detailsPaneChromeDip(false, 1.0f), 60.0f); // 16+20+8+16
    CHECK_EQ(detailsPaneChromeDip(true, 1.0f), 104.0f); // + stacked footer 44
    CHECK_EQ(detailsPaneMinTextHeightDip(1.0f), 120.0f);
    CHECK(detailsPaneMinTextHeightDip(1.5f) >
          detailsPaneMinTextHeightDip(1.0f));
}

TEST_CASE("decideBarLayout yields left caps in rank order before touching the right segment") {
    using tapir::popup::BarCapText;
    const std::array<BarCapText, 3> left{BarCapText{L"Del", L" Delete", 2},
                                         BarCapText{L"Ctrl+P", L" Pin", 1},
                                         BarCapText{L"Ctrl+Z", L" Undo", 3}};
    const std::array<float, 3> leftW{80.0f, 70.0f, 60.0f};
    const std::array<BarCapText, 2> right{BarCapText{L"Enter", L" Paste"},
                                          BarCapText{L"Ctrl+K", L" Actions"}};
    const std::array<float, 2> rightW{90.0f, 80.0f};
    // AE6: caps alone fit (avail 208 >= 0), so NOTHING yields — the
    // status no longer competes with caps for line 1; it gets its own
    // line (barLines = status 1 + caps 1) and its full wanted width.
    const BarLayoutDecision d =
        decideBarLayout(680.0f, false, 16.0f, left, leftW, right, rightW, 300.0f, 60.0f, true, 16.0f, 12.0f);
    REQUIRE_EQ(d.leftCount, 3U);
    CHECK(d.leftShown[1]); // Pin stays home
    CHECK(d.leftShown[0]); // Del stays home
    CHECK(d.leftShown[2]); // Undo stays home
    CHECK(d.rightShown[0]);
    CHECK(d.rightShown[1]);
    CHECK_FALSE(d.primaryEllipsized);
    CHECK_FALSE(d.statusEllipsized);
    CHECK_EQ(d.statusAllocatedDip, doctest::Approx(300.0f));
    CHECK(d.statusOwnLine);
    CHECK_EQ(d.barLines, 2);
}

TEST_CASE("decideBarLayout ellipsizes the primary but never hides it or bare-ellipsizes status") {
    using tapir::popup::BarCapText;
    const std::array<BarCapText, 1> left{BarCapText{L"Del", L" Delete", 2}};
    const std::array<float, 1> leftW{80.0f};
    const std::array<BarCapText, 2> right{BarCapText{L"Enter", L" Paste"},
                                          BarCapText{L"Ctrl+K", L" Actions"}};
    const std::array<float, 2> rightW{200.0f, 90.0f};
    // AE6: caps alone overflow 400 (avail -38): Del's yield alone frees
    // the caps line (avail 54) — Actions stays, the primary never needs
    // to ellipsize, and the status (own line) keeps its whole 300.
    const BarLayoutDecision d =
        decideBarLayout(400.0f, false, 16.0f, left, leftW, right, rightW, 300.0f, 200.0f, true, 16.0f, 12.0f);
    CHECK_FALSE(d.leftShown[0]);
    CHECK(d.rightShown[1]); // Actions stays: the Del yield was enough
    CHECK(d.rightShown[0]);       // primary never hidden
    CHECK_FALSE(d.primaryEllipsized);
    CHECK_FALSE(d.statusEllipsized);
    CHECK_EQ(d.statusAllocatedDip, doctest::Approx(300.0f));
    CHECK_EQ(d.barLines, 3); // status line + 2 caps lines (Del yielded)
}

TEST_CASE("AQ9 confirm cap's label is what starves the primary at 320 DIP / 1.5x") {
    // Reachability arithmetic for the painter's primary allocation at the
    // 320 DIP width floor with 1.5x text: the rank-0 clear-all confirm cap
    // never yields, so it is the last left cap on line 1. The painter
    // allocates `width - margin - 12 - leftLine1End` to the primary, where
    // leftLine1End includes the trailing 12 DIP gap of every drawn cap.
    using tapir::popup::BarCapText;
    const float f = 1.5f;
    const float width = 320.0f;
    const float margin = tapir::popup::commandBarMarginDip(f);
    const float minPrimary =
        tapir::popup::ellipsizedPrimaryMinWidthDip(L"Enter", f);
    const BarCapText confirm{L"Ctrl+Shift+Delete", L" Clear all", 0};
    const BarCapText confirmKeyOnly{L"Ctrl+Shift+Delete", L"", 0};
    const float full = tapir::popup::estimatedCapBlockDip(confirm, f);
    const float keyOnly =
        tapir::popup::estimatedCapBlockDip(confirmKeyOnly, f);
    const float availFull =
        width - margin - 12.0f - (margin + full + 12.0f);
    const float availKeyOnly =
        width - margin - 12.0f - (margin + keyOnly + 12.0f);
    // With the label the primary gets less than its keycap+ellipsis: it used
    // to be neither painted nor hit-testable.
    CHECK(availFull < minPrimary);
    // Dropping only the label leaves the keycap room: the AQ9 fix.
    CHECK(availKeyOnly >= minPrimary);
    CHECK(keyOnly > 0.0f);
}

TEST_CASE("estimated status floor keeps the failure prefix, first word and remedy tail") {
    // 5.82 DIP/char at factor 1 (the documented status-tier estimate):
    // a failure floors at "✕ " + first word so an ellipsized sentence
    // still carries the ✕ the renderer sniffs for its failure color;
    // a delete sentence additionally floors at its remedy tail
    // " (Ctrl+Z to undo)" (17 chars) so the tail is protected before the
    // Undo cap is the thing that disappears (W1).
    CHECK_EQ(tapir::popup::estimatedStatusFloorDip(
                 L"\u2715 Could not paste: the previous window went away", 1.0f),
             doctest::Approx(7.0f * 5.82f));
    CHECK_EQ(tapir::popup::estimatedStatusFloorDip(
                 L"Deleted \"x\" (Ctrl+Z to undo)", 1.0f),
             doctest::Approx(24.0f * 5.82f)); // "Deleted" + " (Ctrl+Z to undo)"
    CHECK_EQ(tapir::popup::estimatedStatusFloorDip(
                 L"\u2715 Could not paste", 2.0f),
             doctest::Approx(14.0f * 5.82f));
    CHECK_EQ(tapir::popup::estimatedStatusFloorDip(L"", 1.0f), 0.0f);
    // The renderer measures this exact prefix for its floor allocation.
    CHECK_EQ(tapir::popup::statusFloorPrefix(
                 L"\u2715 Could not paste: the previous window went away"),
             L"\u2715 Could");
    CHECK_EQ(tapir::popup::statusFloorPrefix(L"Deleted \"x\" (Ctrl+Z to undo)"),
             L"Deleted");
    CHECK_EQ(tapir::popup::statusFloorPrefix(L"Copied"), L"Copied");
    CHECK(tapir::popup::statusFloorPrefix(L"").empty());
    // The remedy tail: the trailing parenthetical, else the em-dash
    // prescription, else nothing.
    CHECK_EQ(tapir::popup::statusRemedyTail(L"Deleted \"x\" (Ctrl+Z to undo)"),
             L" (Ctrl+Z to undo)");
    CHECK_EQ(tapir::popup::statusRemedyTail(
                 L"\u2715 Could not paste: clipboard locked \u2014 close its app, retry"),
             L" \u2014 close its app, retry");
    CHECK(tapir::popup::statusRemedyTail(L"Copied \"x\"").empty());
    CHECK(tapir::popup::statusRemedyTail(L"").empty());
    // Measured-floor text for the renderer: first word + tail, joined.
    CHECK_EQ(tapir::popup::statusFloorText(L"Deleted \"x\" (Ctrl+Z to undo)"),
             L"Deleted (Ctrl+Z to undo)");
    CHECK_EQ(tapir::popup::statusFloorText(L"Copied"), L"Copied");
    CHECK(tapir::popup::statusFloorText(L"").empty());
    // The estimated floor is exactly the floor text's per-char estimate.
    const std::wstring_view tailSentence =
        L"\u2715 Could not paste: clipboard locked \u2014 close its app, retry";
    CHECK_EQ(tapir::popup::estimatedStatusFloorDip(tailSentence, 1.0f),
             doctest::Approx(static_cast<float>(
                                 tapir::popup::statusFloorText(tailSentence).size()) *
                             5.82f));
}

TEST_CASE("decideBarLayout wrapped mode anchors right caps and flows left caps to line 2") {
    using tapir::popup::BarCapText;
    const std::array<BarCapText, 3> left{BarCapText{L"Del", L" Delete", 2},
                                         BarCapText{L"Ctrl+P", L" Pin", 1},
                                         BarCapText{L"Ctrl+Z", L" Undo", 3}};
    const std::array<float, 3> leftW{80.0f, 70.0f, 60.0f};
    const std::array<BarCapText, 2> right{BarCapText{L"Enter", L" Paste \"x\" (offscreen)"},
                                          BarCapText{L"Ctrl+K", L" Actions"}};
    const std::array<float, 2> rightW{260.0f, 80.0f};
    // AE6: wrapped caps alone fit (avail 38), so no cap flows anywhere;
    // right caps anchor as before and the status owns its line.
    const BarLayoutDecision d =
        decideBarLayout(680.0f, true, 16.0f, left, leftW, right, rightW, 250.0f, 60.0f, true, 16.0f, 12.0f);
    CHECK(d.rightShown[0]);
    CHECK(d.rightShown[1]);
    CHECK(d.leftShown[1]); // Pin stays home in every state
    CHECK_EQ(d.line2Count, 0U);
    CHECK_FALSE(d.statusEllipsized);
    CHECK_EQ(d.statusAllocatedDip, doctest::Approx(250.0f));
    CHECK_EQ(d.barLines, 2);
}

TEST_CASE("AO9 an ellipsized primary alone keeps the bar on one caps line") {
    using tapir::popup::BarCapText;
    // No left caps can yield; wrapped mode keeps both right caps anchored;
    // the caps alone still overflow, so the primary ellipsizes - but nothing
    // flows to line 2, so the bar must stay one caps line (the old verdict
    // grew a blank second line under the caps).
    const std::array<BarCapText, 2> right{BarCapText{L"Enter", L" Paste"},
                                          BarCapText{L"Ctrl+K", L" Actions"}};
    const std::array<float, 2> rightW{300.0f, 120.0f};
    const BarLayoutDecision d = decideBarLayout(
        320.0f, true, 16.0f, {}, {}, right, rightW, 0.0f, 0.0f, false, 16.0f, 12.0f);
    CHECK(d.primaryEllipsized);
    CHECK_FALSE(d.leftCapYielded);
    CHECK(d.rightShown[0]);
    CHECK(d.rightShown[1]);
    CHECK_FALSE(tapir::popup::barLayoutNeedsWrap(d));
    CHECK_EQ(d.barLines, 1);
}

TEST_CASE("AW3 right caps yield by rank: Help, then Shift+Enter, then Actions") {
    using tapir::popup::BarCapText;
    // Builder order with explicit right ranks: primary 0 (never yields),
    // Shift+Enter 2, Actions 3, Help 1.
    const std::array<BarCapText, 4> right{
        BarCapText{L"Enter", L" Open", 0},
        BarCapText{L"Shift+Enter", L" Copy", 2},
        BarCapText{L"Ctrl+K", L" Actions", 3},
        BarCapText{L"F1", L" Help", 1}};
    const std::array<float, 4> rightW{100.0f, 120.0f, 100.0f, 80.0f};
    // available = width - 16 reserve - 12 gap - 16 leading - rightExtent.
    // All four blocks + three gaps = 436: 480 is the exact fit.
    const BarLayoutDecision fits = decideBarLayout(
        480.0f, false, 16.0f, {}, {}, right, rightW, 0.0f, 0.0f, false, 16.0f, 12.0f);
    CHECK(fits.rightShown[0]);
    CHECK(fits.rightShown[1]);
    CHECK(fits.rightShown[2]);
    CHECK(fits.rightShown[3]);
    CHECK_FALSE(fits.primaryEllipsized);
    // 24 DIP short: Help (rank 1) gives way first, not the Shift+Enter cap
    // the old array-order loop hid first.
    const BarLayoutDecision helpGone = decideBarLayout(
        456.0f, false, 16.0f, {}, {}, right, rightW, 0.0f, 0.0f, false, 16.0f, 12.0f);
    CHECK_FALSE(helpGone.rightShown[3]);
    CHECK(helpGone.rightShown[1]);
    CHECK(helpGone.rightShown[2]);
    // Narrower: Shift+Enter follows; Actions stays while it can.
    const BarLayoutDecision shiftGone = decideBarLayout(
        320.0f, false, 16.0f, {}, {}, right, rightW, 0.0f, 0.0f, false, 16.0f, 12.0f);
    CHECK_FALSE(shiftGone.rightShown[3]);
    CHECK_FALSE(shiftGone.rightShown[1]);
    CHECK(shiftGone.rightShown[2]);
    // No room for any secondary: all yield, the primary only ellipsizes.
    const BarLayoutDecision bare = decideBarLayout(
        120.0f, false, 16.0f, {}, {}, right, rightW, 0.0f, 0.0f, false, 16.0f, 12.0f);
    CHECK_FALSE(bare.rightShown[3]);
    CHECK_FALSE(bare.rightShown[1]);
    CHECK_FALSE(bare.rightShown[2]);
    CHECK(bare.rightShown[0]);
    CHECK(bare.primaryEllipsized);
}

TEST_CASE("AW8 command gaps scale with the text factor and feed the decision") {
    CHECK_EQ(tapir::popup::controlGapDip(1.0f), 8.0f);
    CHECK_EQ(tapir::popup::controlGapDip(1.5f), 12.0f);
    CHECK_EQ(tapir::popup::controlGapDip(2.0f), 16.0f);
    CHECK_EQ(tapir::popup::commandCapGapDip(1.0f), 12.0f);
    CHECK_EQ(tapir::popup::commandCapGapDip(1.5f), 18.0f);
    CHECK_EQ(tapir::popup::commandCapGapDip(2.0f), 24.0f);
    using tapir::popup::BarCapText;
    const std::array<BarCapText, 1> left{BarCapText{L"Del", L" Delete", 2}};
    const std::array<float, 1> leftW{50.0f};
    const std::array<BarCapText, 1> right{BarCapText{L"Enter", L" Paste"}};
    const std::array<float, 1> rightW{100.0f};
    // 206 = 16 margin + 12 gap + 16 leading + 50 cap + 12 gap + 100 cap:
    // exact fit.
    const BarLayoutDecision at1 = decideBarLayout(
        206.0f, false, 16.0f, left, leftW, right, rightW, 0.0f, 0.0f, false, 16.0f, 12.0f);
    CHECK(at1.leftShown[0]);
    CHECK_FALSE(at1.primaryEllipsized);
    // The same width with the 2x cap gap (24) overflows by 24, so Del yields
    // - the decision spends exactly the gap the painter draws.
    const BarLayoutDecision at2 = decideBarLayout(
        206.0f, false, 16.0f, left, leftW, right, rightW, 0.0f, 0.0f, false, 16.0f, 24.0f);
    CHECK_FALSE(at2.leftShown[0]);
}

TEST_CASE("details footer and tile heights scale with the text factor") {
    CHECK_EQ(detailsFooterBandDip(false, 1.0f), 24.0f);
    CHECK_EQ(detailsFooterBandDip(true, 1.0f), 44.0f);
    CHECK_EQ(detailsFooterBoxDip(1.0f), 18.0f);
    CHECK_EQ(iconTileSizeDip(1.0f), 32.0f);
    CHECK_EQ(detailsFooterBandDip(false, 1.5f), 36.0f);
    CHECK_EQ(detailsFooterBandDip(true, 1.5f), 66.0f);
    CHECK_EQ(detailsFooterBoxDip(1.5f), 27.0f);
    CHECK_EQ(iconTileSizeDip(1.5f), 48.0f);
    CHECK_EQ(detailsFooterBandDip(true, 2.0f), 88.0f);
    CHECK_EQ(iconTileSizeDip(2.0f), 64.0f);
}

TEST_CASE("clearAllConfirmed requires the armed count to be unchanged") {
    CHECK_FALSE(clearAllConfirmed(false, 3, 3));
    CHECK(clearAllConfirmed(true, 3, 3));
    CHECK_FALSE(clearAllConfirmed(true, 3, 2));
    CHECK_FALSE(clearAllConfirmed(true, 3, 4));
    CHECK(clearAllConfirmed(true, 0, 0));
}

TEST_CASE("X1 capture refresh clears stale undo promises and re-arms with a fresh count") {
    using tapir::popup::CaptureStatusAction;
    CHECK(tapir::popup::statusPromisesUndo(L"Deleted \"x\" (Ctrl+Z to undo)"));
    CHECK(tapir::popup::statusPromisesUndo(
        L"Deleted 3 clipboard items (Ctrl+Z to undo)"));
    CHECK_FALSE(tapir::popup::statusPromisesUndo(L"Restored \"x\""));
    CHECK_FALSE(tapir::popup::statusPromisesUndo(L"Copied \"x\""));
    CHECK_FALSE(tapir::popup::statusPromisesUndo(L""));
    // Undo promise with no snapshot left (a capture invalidated it): clear.
    CHECK(tapir::popup::captureStatusAction(false, 0, 4,
                                             L"Deleted \"x\" (Ctrl+Z to undo)", false) ==
          CaptureStatusAction::ClearStatus);
    // Same promise while the snapshot still exists: keep.
    CHECK(tapir::popup::captureStatusAction(false, 0, 4,
                                             L"Deleted \"x\" (Ctrl+Z to undo)", true) ==
          CaptureStatusAction::Keep);
    // Non-undo sentences are untouched by a capture.
    CHECK(tapir::popup::captureStatusAction(false, 0, 4, L"Copied \"x\"", false) ==
          CaptureStatusAction::Keep);
    // Armed: a changed count re-arms, zero disarms, unchanged keeps.
    CHECK(tapir::popup::captureStatusAction(
              true, 3, 4, L"Press again to delete 3 unpinned items",
              false) == CaptureStatusAction::RearmClearAll);
    CHECK(tapir::popup::captureStatusAction(
              true, 3, 0, L"Press again to delete 3 unpinned items",
              false) == CaptureStatusAction::DisarmClearAll);
    CHECK(tapir::popup::captureStatusAction(
              true, 3, 3, L"Press again to delete 3 unpinned items",
              false) == CaptureStatusAction::Keep);
}

TEST_CASE("X3 arm sentence floor protects through the count token") {
    const std::wstring_view arm =
        L"Press again to delete 12k+ unpinned items";
    CHECK_EQ(tapir::popup::statusFloorPrefix(arm),
             L"Press again to delete 12k+");
    CHECK_EQ(tapir::popup::statusFloorText(arm),
             L"Press again to delete 12k+");
    CHECK_EQ(tapir::popup::estimatedStatusFloorDip(arm, 1.0f),
             doctest::Approx(static_cast<float>(
                                 tapir::popup::statusFloorText(arm).size()) *
                             5.82f));
    CHECK_EQ(tapir::popup::statusFloorPrefix(
                 L"Press again to delete 1 unpinned item"),
             L"Press again to delete 1");
    // Ordinary sentences still floor at the first word (+ tail).
    CHECK_EQ(tapir::popup::statusFloorPrefix(L"Deleted \"x\" (Ctrl+Z to undo)"),
             L"Deleted");
}

TEST_CASE("X11 status head fit breaks at a word boundary where one exists") {
    CHECK_EQ(tapir::popup::wordBoundaryPrefixLength(L"Deleted \"abcdef\"", 10U), 7U);
    CHECK_EQ(tapir::popup::wordBoundaryPrefixLength(L"Deleted \"abcdef\"", 6U), 6U);
    CHECK_EQ(tapir::popup::wordBoundaryPrefixLength(L"Deleted", 99U), 7U);
    CHECK_EQ(tapir::popup::wordBoundaryPrefixLength(L"", 5U), 0U);
    CHECK_EQ(tapir::popup::wordBoundaryPrefixLength(L"one two three", 7U), 3U);
    CHECK_EQ(tapir::popup::wordBoundaryPrefixLength(L"one two three", 8U), 7U);
}

TEST_CASE("X4 status sentence appends to the Search help fold") {
    CHECK_EQ(tapir::popup::withStatusSentence(L"Del Delete.", L"Deleted \"x\""),
             L"Del Delete. Deleted \"x\"");
    CHECK_EQ(tapir::popup::withStatusSentence(L"", L"Deleted \"x\""), L"Deleted \"x\"");
    CHECK_EQ(tapir::popup::withStatusSentence(L"hints", L""), L"hints");
    CHECK_EQ(tapir::popup::withStatusSentence(L"", L""), L"");
}

TEST_CASE("forSelectedItemLabel trims and falls back on whitespace-only names") {
    CHECK_EQ(forSelectedItemLabel(L"Google Chrome"), L"For Google Chrome");
    CHECK_EQ(forSelectedItemLabel(L"  padded  "), L"For padded");
    CHECK_EQ(forSelectedItemLabel(L"   "), L"For selected item");
    CHECK_EQ(forSelectedItemLabel(L""), L"For selected item");
    CHECK_EQ(forSelectedItemLabel(L"\t \n"), L"For selected item");
    const std::wstring longName(100, L'a');
    const std::wstring label = forSelectedItemLabel(longName);
    CHECK_EQ(label.size(), 4U + 80U);
    CHECK_EQ(label.substr(0, 4), L"For ");
}

TEST_CASE("moreActions in apps mode exposes the four path actions in order") {
    const auto items = moreActions(true, false, true);
    REQUIRE_EQ(items.size(), 6U);
    CHECK(items[0].action == MoreAction::Open);
    CHECK_EQ(items[0].label, L"Open");
    CHECK(items[1].action == MoreAction::RunAsAdmin);
    CHECK_EQ(items[1].label, L"Run as administrator");
    CHECK(items[2].action == MoreAction::OpenFileLocation);
    CHECK_EQ(items[2].label, L"Open file location");
    CHECK(items[3].action == MoreAction::CopyPath);
    CHECK_EQ(items[3].label, L"Copy path");
    // AL8: Settings sits before Help (Help stays last, AB1).
    CHECK(items[4].action == MoreAction::Settings);
    CHECK_EQ(items[4].label, L"Settings");
    CHECK(items[5].action == MoreAction::Help);
    CHECK_EQ(items[5].label, L"Help");
}

TEST_CASE("a packaged app offers only Open, because it has no path and cannot be elevated") {
    const auto items = moreActions(true, true, true);
    REQUIRE_EQ(items.size(), 3U);
    CHECK(items[0].action == MoreAction::Open);
    CHECK_EQ(items[0].label, L"Open");
    CHECK(items[1].action == MoreAction::Settings);
    CHECK(items[2].action == MoreAction::Help);
}

TEST_CASE("moreActions in clipboard mode exposes exactly the eight fixed actions in order") {
    for (const bool packagedApp : {false, true}) {
        const auto items = moreActions(false, packagedApp, true);
        REQUIRE_EQ(items.size(), 8U);
        CHECK(items[0].action == MoreAction::Paste);
        CHECK_EQ(items[0].label, L"Paste");
        CHECK(items[1].action == MoreAction::CopyOnly);
        CHECK_EQ(items[1].label, L"Copy only");
        CHECK(items[2].action == MoreAction::TogglePin);
        CHECK_EQ(items[2].label, L"Pin / Unpin");
        CHECK(items[3].action == MoreAction::DeleteItem);
        CHECK_EQ(items[3].label, L"Delete");
        CHECK(items[4].action == MoreAction::ClearAllUnpinned);
        CHECK_EQ(items[4].label, L"Delete all unpinned");
        CHECK(items[5].action == MoreAction::ToggleDetails);
        CHECK_EQ(items[5].label, L"Toggle details");
        CHECK(items[6].action == MoreAction::Settings);
        CHECK_EQ(items[6].label, L"Settings");
        CHECK(items[7].action == MoreAction::Help);
        CHECK_EQ(items[7].label, L"Help");
    }
}

TEST_CASE("empty query keeps every action in both modes") {
    MoreItem appsOut[8]{};
    const auto appsCount = filterMoreActions(true, false, true, L"", appsOut);
    REQUIRE_EQ(appsCount, 6U);
    CHECK_EQ(appsOut[0].label, L"Open");
    CHECK_EQ(appsOut[3].label, L"Copy path");
    CHECK_EQ(appsOut[4].label, L"Settings");
    CHECK_EQ(appsOut[5].label, L"Help");

    MoreItem clipboardOut[8]{};
    const auto clipboardCount = filterMoreActions(false, false, true, L"", clipboardOut);
    REQUIRE_EQ(clipboardCount, 8U);
    CHECK_EQ(clipboardOut[0].label, L"Paste");
    CHECK_EQ(clipboardOut[3].label, L"Delete");
    CHECK_EQ(clipboardOut[4].label, L"Delete all unpinned");
    CHECK_EQ(clipboardOut[5].label, L"Toggle details");
    CHECK_EQ(clipboardOut[6].label, L"Settings");
    CHECK_EQ(clipboardOut[7].label, L"Help");
}

TEST_CASE("a packaged app filters to Open and a path-only query matches nothing") {
    MoreItem out[8]{};
    CHECK_EQ(filterMoreActions(true, true, true, L"", out), 3U);
    CHECK_EQ(out[0].action, MoreAction::Open);

    CHECK_EQ(filterMoreActions(true, true, true, L"ra", out), 0U);
    CHECK_EQ(filterMoreActions(true, true, true, L"loc", out), 0U);
    CHECK_EQ(filterMoreActions(true, true, true, L"op", out), 1U);
}

TEST_CASE("filterMoreActions matches a query as a case-insensitive subsequence") {
    MoreItem out[4]{};

    const auto lowerCount = filterMoreActions(true, false, true, L"ra", out);
    REQUIRE_EQ(lowerCount, 1U);
    CHECK(out[0].action == MoreAction::RunAsAdmin);
    CHECK_EQ(out[0].label, L"Run as administrator");

    const auto upperCount = filterMoreActions(true, false, true, L"RA", out);
    REQUIRE_EQ(upperCount, 1U);
    CHECK(out[0].action == MoreAction::RunAsAdmin);
    CHECK_EQ(out[0].label, L"Run as administrator");
}

TEST_CASE("non-matching query yields zero actions in both modes") {
    MoreItem out[4]{};
    CHECK_EQ(filterMoreActions(true, false, true, L"zzz", out), 0U);
    CHECK_EQ(filterMoreActions(true, true, true, L"zzz", out), 0U);
    CHECK_EQ(filterMoreActions(false, false, true, L"zzz", out), 0U);
}

TEST_CASE("frequentRowCount counts the launched prefix of the visible rows") {
    const std::array<std::uint32_t, 5> allLaunched{11, 6, 4, 2, 1};
    CHECK_EQ(frequentRowCount(allLaunched), 5U);

    const std::array<std::uint32_t, 5> launchedThenUnlaunched{11, 6, 0, 2, 1};
    CHECK_EQ(frequentRowCount(launchedThenUnlaunched), 2U);

    const std::array<std::uint32_t, 3> unlaunched{0, 0, 0};
    CHECK_EQ(frequentRowCount(unlaunched), 0U);
    CHECK_EQ(frequentRowCount(std::span<const std::uint32_t>{}), 0U);
}

TEST_CASE("result-row hit-testing is disabled while the More menu is open") {
    CHECK_FALSE(resultRowHitTestAllowed(true, true));
    CHECK_FALSE(resultRowHitTestAllowed(true, false));
}

TEST_CASE("result-row hit-testing follows list visibility when the menu is closed") {
    CHECK(resultRowHitTestAllowed(false, true));
    CHECK_FALSE(resultRowHitTestAllowed(false, false));
}

TEST_CASE("accessibility exposes result rows only while the list is showing") {
    CHECK_EQ(accessibleRowCount(true, false, 5), 5U);
    CHECK_EQ(accessibleRowCount(true, true, 5), 0U);
    CHECK_EQ(accessibleRowCount(false, false, 5), 0U);
    CHECK_EQ(accessibleRowCount(false, true, 0), 0U);
    CHECK_EQ(accessibleRowCount(true, false, 0), 0U);
}

TEST_CASE("result rows are in the viewport only inside the scroll window") {
    CHECK(resultRowInViewport(0, 0, 8));
    CHECK(resultRowInViewport(7, 0, 8));
    CHECK_FALSE(resultRowInViewport(8, 0, 8));
    CHECK(resultRowInViewport(8, 4, 8));
    CHECK_FALSE(resultRowInViewport(3, 4, 8));
    CHECK_FALSE(resultRowInViewport(0, 0, 0));
    CHECK_FALSE(resultRowInViewport(4, 5, 8));
}

TEST_CASE("more-menu hit-testing maps menu geometry to action rows") {
    constexpr float search = 62.0f;
    constexpr float row = 36.0f;
    constexpr float width = 680.0f;
    CHECK_EQ(moreMenuRowAtPoint(30.0f, search + 14.0f, width, 4, search, row), 0);
    CHECK_EQ(moreMenuRowAtPoint(30.0f, search + 50.0f, width, 4, search, row), 1);
    // The card spans the list width (minus 32 DIP of side padding), so a
    // point deep in the row band still lands on row 0 at 680 DIP.
    CHECK_EQ(moreMenuRowAtPoint(600.0f, search + 14.0f, width, 4, search, row), 0);
    CHECK_EQ(moreMenuRowAtPoint(670.0f, search + 14.0f, width, 4, search, row), -1);
    CHECK_EQ(moreMenuRowAtPoint(30.0f, search + 14.0f, width, 0, search, row), -1);
}

TEST_CASE("more-menu hit-testing matches the drawn card width at narrow widths") {
    // Drawn width is min(260, listWidth - 32): at listWidth 200 the card
    // spans x=16..184 and rows end at 180. A point at 190 is outside the
    // drawn card and must hit nothing (the old width-16 formula hit row 0).
    constexpr float search = 62.0f;
    constexpr float row = 36.0f;
    CHECK_EQ(moreMenuRowAtPoint(190.0f, search + 14.0f, 200.0f, 4, search, row), -1);
    CHECK_EQ(moreMenuRowAtPoint(170.0f, search + 14.0f, 200.0f, 4, search, row), 0);
}

TEST_CASE("more-menu hit-testing skips the item-naming header band") {
    constexpr float search = 62.0f;
    constexpr float row = 36.0f;
    constexpr float header = 28.0f;
    constexpr float width = 680.0f;
    // Points inside the header band hit no action row.
    CHECK_EQ(moreMenuRowAtPoint(30.0f, search + 14.0f, width, 4, search, row, header), -1);
    CHECK_EQ(moreMenuRowAtPoint(30.0f, search + 14.0f + header, width, 4, search, row, header), 0);
    CHECK_EQ(moreMenuRowAtPoint(30.0f, search + 50.0f + header, width, 4, search, row, header), 1);
}

TEST_CASE("more-menu hit-testing tracks scaled top gap and row padding") {
    // At textScale 2 the gaps double (16 + 12): the first row starts
    // 28 DIP below the search row, not 14.
    constexpr float search = 124.0f;
    constexpr float row = 72.0f;
    constexpr float width = 680.0f;
    CHECK_EQ(moreMenuRowAtPoint(30.0f, search + 14.0f, width, 4, search, row, 0.0f, 16.0f, 12.0f), -1);
    CHECK_EQ(moreMenuRowAtPoint(30.0f, search + 28.0f, width, 4, search, row, 0.0f, 16.0f, 12.0f), 0);
    CHECK_EQ(moreMenuRowAtPoint(30.0f, search + 28.0f + row, width, 4, search, row, 0.0f, 16.0f, 12.0f), 1);
}

TEST_CASE("more-menu hit-testing follows the scaled side margin") {
    // AY5: at textScale 2 the card margin is 32 DIP (commandBarMarginDip),
    // so the row band starts at 36 DIP: a point that hits at the 16 DIP
    // margin falls outside the card, and one at 40 still lands on row 0.
    constexpr float search = 124.0f;
    constexpr float row = 72.0f;
    constexpr float width = 680.0f;
    constexpr float margin2x = 32.0f;
    CHECK_EQ(moreMenuRowAtPoint(20.0f, search + 14.0f, width, 4, search, row,
                                0.0f, 8.0f, 6.0f, 0, 3, {}, 0.0f, margin2x), -1);
    CHECK_EQ(moreMenuRowAtPoint(40.0f, search + 14.0f, width, 4, search, row,
                                0.0f, 8.0f, 6.0f, 0, 3, {}, 0.0f, margin2x), 0);
}

TEST_CASE("wheel scrolling moves the offset independently of the selection") {
    // 20 rows, 8 visible: the offset range-clamps but never snaps back to
    // keep the selection (parked at 0) in view.
    CHECK_EQ(wheelScrollOffset(20, 8, 0, 3), 3u);
    CHECK_EQ(wheelScrollOffset(20, 8, 3, -1), 2u);
    CHECK_EQ(wheelScrollOffset(20, 8, 0, 100), 12u);
    CHECK_EQ(wheelScrollOffset(20, 8, 12, -100), 0u);
    CHECK_EQ(wheelScrollOffset(0, 8, 0, 3), 0u);
    CHECK_EQ(wheelScrollOffset(20, 0, 5, 3), 0u);
    CHECK_EQ(wheelScrollOffset(8, 8, 0, 3), 0u);
}

TEST_CASE("keyboard clamp keeps the selection visible") {
    // Selection above the window: the window follows it up.
    CHECK_EQ(ensureSelectionVisible(0, 3, 8, 20), 0u);
    CHECK_EQ(ensureSelectionVisible(1, 3, 8, 20), 1u);
    // Selection below the window: it lands on the bottom edge.
    CHECK_EQ(ensureSelectionVisible(19, 0, 8, 20), 12u);
    CHECK_EQ(ensureSelectionVisible(8, 0, 8, 20), 1u);
    // Already visible: offset unchanged (but still range-clamped).
    CHECK_EQ(ensureSelectionVisible(5, 0, 8, 20), 0u);
    CHECK_EQ(ensureSelectionVisible(5, 99, 8, 20), 5u);
}

TEST_CASE("undo hint shows exactly while a snapshot exists") {
    // The cap coexists with a status sentence now (two-line wrap makes the
    // room); it hides when there is nothing to undo.
    CHECK(showUndoHint(true));
    CHECK_FALSE(showUndoHint(false));
}

TEST_CASE("AE6 wrap estimator: the status sentence never wraps the caps") {
    using tapir::popup::BarCapText;
    // Exact post-delete bar: Del/Pin/Undo caps, the 51-char delete
    // sentence, Enter Paste + Ctrl+K Actions. AE6 supersedes Y2's
    // status-driven wrap: caps alone fit at 680/600/560, so the caps
    // stay on one line and the sentence takes its own line instead of
    // pushing Pin to line 2 at the feedback moment.
    const std::array<BarCapText, 3> left{BarCapText{L"Del", L" Delete", 2},
                                         BarCapText{L"Ctrl+P", L" Pin", 1},
                                         BarCapText{L"Ctrl+Z", L" Undo", 3}};
    const std::array<BarCapText, 2> right{BarCapText{L"Enter", L" Paste"},
                                          BarCapText{L"Ctrl+K", L" Actions"}};
    const std::wstring_view sentence =
        L"Deleted \"abcdefghijklmnopqrstuvwx\" (Ctrl+Z to undo)";
    REQUIRE(sentence.size() == 51);
    CHECK_FALSE(commandBarWraps(680.0f, 1.0f, false, false, left, right, sentence));
    CHECK_FALSE(commandBarWraps(600.0f, 1.0f, false, false, left, right, sentence));
    CHECK_FALSE(commandBarWraps(560.0f, 1.0f, false, false, left, right, sentence));
    // Identical verdict with no sentence at all (stable homes).
    CHECK_FALSE(commandBarWraps(680.0f, 1.0f, false, false, left, right, L""));
}

TEST_CASE("AE6 wrap estimator: triple state fits caps-only at 680, wraps at 560") {
    using tapir::popup::BarCapText;
    // Same delete bar, primary naming the offscreen selection. AE6:
    // the caps alone fit at 680 (avail ~22) — the sentence no longer
    // forces Pin+Del out. At 560 the caps themselves overflow: Pin
    // yields, then Del, so it wraps.
    const std::array<BarCapText, 3> left{BarCapText{L"Del", L" Delete", 2},
                                         BarCapText{L"Ctrl+P", L" Pin", 1},
                                         BarCapText{L"Ctrl+Z", L" Undo", 3}};
    const std::array<BarCapText, 2> right{
        BarCapText{L"Enter", L" Paste \"abcdefghijklmnopqrstuvwx\" (offscreen)"},
        BarCapText{L"Ctrl+K", L" Actions"}};
    CHECK_FALSE(commandBarWraps(680.0f, 1.0f, false, false, left, right,
                                L"Deleted \"abcdefghijklmnopqrstuvwx\" (Ctrl+Z to undo)"));
    CHECK(commandBarWraps(560.0f, 1.0f, false, false, left, right,
                          L"Deleted \"abcdefghijklmnopqrstuvwx\" (Ctrl+Z to undo)"));
}

TEST_CASE("command bar wraps only when caps plus status exceed the list width") {
    using tapir::popup::BarCapText;
    const std::array<BarCapText, 2> left{BarCapText{L"Del", L" Delete", 2},
                                         BarCapText{L"Ctrl+P", L" Pin", 1}};
    const std::array<BarCapText, 3> right{BarCapText{L"Enter", L" Paste"},
                                          BarCapText{L"Shift+Enter", L" Copy"},
                                          BarCapText{L"Ctrl+K", L" Actions"}};
    // Ordinary clipboard bar at 680 DIP fits on one line.
    CHECK_FALSE(commandBarWraps(680.0f, 1.0f, false, false, left, right, L""));
    // AE6: with the delete sentence it STILL fits — the sentence gets
    // its own line, caps keep their homes.
    CHECK_FALSE(commandBarWraps(680.0f, 1.0f, false, false, left, right,
                                L"Deleted \"abcdefghijklmnopqrstuvwx\" (Ctrl+Z to undo)"));
    // No status and modest caps never wrap.
    const std::array<BarCapText, 1> oneRight{BarCapText{L"Enter", L" Open"}};
    CHECK_FALSE(commandBarWraps(680.0f, 1.0f, false, false, {}, oneRight, L""));
    // At a narrow width the same ordinary bar wraps (no sentence, no yields).
    CHECK(commandBarWraps(320.0f, 1.0f, false, false, left, right, L""));
}

TEST_CASE("list scroll thumb shows only on overflow, sized and placed proportionally") {
    // No overflow (or nothing at all): no thumb.
    CHECK_FALSE(listScrollThumb(8, 8, 0, 384.0f).show);
    CHECK_FALSE(listScrollThumb(5, 8, 0, 384.0f).show);
    CHECK_FALSE(listScrollThumb(0, 8, 0, 384.0f).show);
    CHECK_FALSE(listScrollThumb(16, 0, 0, 384.0f).show);

    // Half the rows visible: thumb is half the track, at the top when offset
    // is 0, centered at the middle offset, flush at the bottom at max offset.
    const auto top = listScrollThumb(16, 8, 0, 384.0f);
    CHECK(top.show);
    CHECK(top.heightDip == doctest::Approx(192.0f));
    CHECK(top.offsetDip == doctest::Approx(0.0f));

    const auto mid = listScrollThumb(16, 8, 4, 384.0f);
    CHECK(mid.offsetDip == doctest::Approx(96.0f));

    const auto bottom = listScrollThumb(16, 8, 8, 384.0f);
    CHECK(bottom.offsetDip + bottom.heightDip == doctest::Approx(384.0f));

    // An offset past the end clamps to the bottom.
    const auto clamped = listScrollThumb(16, 8, 999, 384.0f);
    CHECK(clamped.offsetDip + clamped.heightDip == doctest::Approx(384.0f));

    // A tiny visible fraction still gets the minimum thumb height.
    const auto tiny = listScrollThumb(10000, 8, 0, 384.0f);
    CHECK(tiny.show);
    CHECK(tiny.heightDip == doctest::Approx(8.0f));
}

TEST_CASE("AH15 dragging the scroll thumb maps back to the scroll offset") {
    using tapir::popup::scrollOffsetForThumbTop;
    // Inverse of listScrollThumb: thumb top -> first visible row.
    CHECK(scrollOffsetForThumbTop(16, 8, 0.0f, 384.0f) == 0);
    CHECK(scrollOffsetForThumbTop(16, 8, 96.0f, 384.0f) == 4);
    CHECK(scrollOffsetForThumbTop(16, 8, 192.0f, 384.0f) == 8);
    // Out-of-range tops clamp to the track.
    CHECK(scrollOffsetForThumbTop(16, 8, 999.0f, 384.0f) == 8);
    CHECK(scrollOffsetForThumbTop(16, 8, -5.0f, 384.0f) == 0);
    // No overflow (or no track): nothing to scroll.
    CHECK(scrollOffsetForThumbTop(8, 8, 100.0f, 384.0f) == 0);
    CHECK(scrollOffsetForThumbTop(16, 8, 100.0f, 0.0f) == 0);
    // The window stores the TRACK-RELATIVE thumb top: the renderer reports
    // the ABSOLUTE top (track top + offset, needed for the hit test), and
    // the drag subtracts the track top once at drag start. This mirrors that
    // call-site arithmetic (a regression here made the first move jump).
    const float trackTopDip = 62.0f; // search row height at factor 1
    const auto atMid = listScrollThumb(16, 8, 4, 384.0f);
    const float absoluteTop = trackTopDip + atMid.offsetDip;
    CHECK(scrollOffsetForThumbTop(16, 8, absoluteTop - trackTopDip, 384.0f) == 4);
    CHECK(scrollOffsetForThumbTop(16, 8, absoluteTop, 384.0f) > 4);
}

TEST_CASE("AP6 the list thumb maps through content (rows + header bands)") {
    using tapir::popup::listScrollThumbInContent;
    using tapir::popup::scrollOffsetForThumbLinear;
    using tapir::popup::ThumbContentLayout;
    // No headers: the content mapping is the row-only one.
    const ThumbContentLayout rowsOnly{48.0f, 28.0f, 0, 0, 0};
    const auto plain = listScrollThumbInContent(16, 8, 4, 384.0f, rowsOnly);
    const auto legacy = listScrollThumb(16, 8, 4, 384.0f);
    CHECK(plain.show == legacy.show);
    CHECK(plain.offsetDip == doctest::Approx(legacy.offsetDip));
    CHECK(plain.heightDip == doctest::Approx(legacy.heightDip));

    // One 28 DIP header on screen is content, not a row: the visible
    // fraction includes it (a header is a larger share of the window than of
    // the whole list), so the thumb lengthens instead of the old header-blind
    // length, and it is flush with the track top at offset 0.
    const ThumbContentLayout topHeader{48.0f, 28.0f, 1, 0, 1};
    const auto content = listScrollThumbInContent(16, 8, 4, 384.0f, topHeader);
    CHECK(content.show);
    CHECK(content.heightDip > plain.heightDip);
    const auto top = listScrollThumbInContent(16, 8, 0, 384.0f, topHeader);
    CHECK(top.offsetDip == doctest::Approx(0.0f));
    const auto bottom = listScrollThumbInContent(16, 8, 8, 384.0f, topHeader);
    CHECK(bottom.offsetDip + bottom.heightDip == doctest::Approx(384.0f));

    // The affine coefficients invert the mapping exactly (the drag path),
    // including the row-space bias of a header above the window.
    const ThumbContentLayout midHeader{48.0f, 28.0f, 1, 1, 1};
    const auto mid = listScrollThumbInContent(16, 8, 4, 384.0f, midHeader);
    CHECK(mid.rowBiasDip < 0.0f);
    CHECK(scrollOffsetForThumbLinear(16, 8, mid.offsetDip, mid.rowsPerDip,
                                     mid.rowBiasDip) == 4);
    CHECK(scrollOffsetForThumbLinear(16, 8, 0.0f, mid.rowsPerDip,
                                     mid.rowBiasDip) == 0);
    CHECK(scrollOffsetForThumbLinear(16, 8, 999.0f, mid.rowsPerDip,
                                     mid.rowBiasDip) == 8);
    // Degenerate coefficients stay at the top instead of dividing through.
    CHECK(scrollOffsetForThumbLinear(16, 8, 100.0f, 0.0f, 0.0f) == 0);
}

TEST_CASE("AH8 the Esc ladder never destroys the query on the first press") {
    using tapir::popup::EscAction;
    using tapir::popup::escAction;
    // Menu open: Esc closes the menu (existing first layer).
    CHECK(escAction(true, true, true) == EscAction::CloseMenu);
    // AH13: a live sentence is dismissed before hiding.
    CHECK(escAction(false, true, false) == EscAction::DismissStatus);
    // AH8: a recalled query (re-shown after an Esc hide) clears on the next
    // Esc - the explicit second intent - instead of hiding again.
    CHECK(escAction(false, false, true) == EscAction::ClearRecalledQuery);
    // Otherwise Esc hides; the query text is retained.
    CHECK(escAction(false, false, false) == EscAction::Hide);
}

TEST_CASE("AI10 the first-run tip cycle wraps and is stable") {
    using tapir::popup::firstRunTip;
    using tapir::popup::kFirstRunTipCount;
    // One distinct tip per step, wrapping in both directions.
    CHECK_EQ(firstRunTip(0), L"Search apps... \u00B7 Tab: clipboard");
    CHECK_EQ(firstRunTip(1), L"Type to search \u00B7 Enter: open");
    CHECK_EQ(firstRunTip(2), L"Ctrl+K: actions \u00B7 F1: help");
    CHECK_EQ(firstRunTip(3), firstRunTip(0));
    CHECK_EQ(firstRunTip(kFirstRunTipCount), firstRunTip(0));
    CHECK_EQ(firstRunTip(-1), firstRunTip(kFirstRunTipCount - 1));
}

TEST_CASE("AI6 the Esc cap names the action the press will take") {
    using tapir::popup::escCapLabel;
    using tapir::popup::escRecallActive;
    // Same ladder, same truth table as escAction.
    CHECK_EQ(escCapLabel(true, true, true), L" Close menu");
    CHECK_EQ(escCapLabel(false, true, false), L" Dismiss");
    CHECK_EQ(escCapLabel(false, false, true), L" Clear query");
    CHECK_EQ(escCapLabel(false, false, false), L" Hide");
    // The recall predicate is shared by the ladder and the cap: a stale or
    // empty recall never clears.
    CHECK(escRecallActive(true, L"vsc", L"vsc"));
    CHECK_FALSE(escRecallActive(false, L"vsc", L"vsc"));
    CHECK_FALSE(escRecallActive(true, L"", L""));
    CHECK_FALSE(escRecallActive(true, L"vsc", L"code"));
}

TEST_CASE("selection offscreen only when the window scrolled past it") {
    // 20 rows, 8 visible, selection parked at 0.
    CHECK_FALSE(selectionOffscreen(0, 0, 8, 20));
    CHECK_FALSE(selectionOffscreen(7, 0, 8, 20));
    CHECK(selectionOffscreen(0, 3, 8, 20));
    CHECK(selectionOffscreen(0, 12, 8, 20));
    // Selection below the window.
    CHECK(selectionOffscreen(19, 0, 8, 20));
    CHECK_FALSE(selectionOffscreen(19, 12, 8, 20));
    // Nothing to be offscreen from.
    CHECK_FALSE(selectionOffscreen(0, 0, 8, 0));
    CHECK_FALSE(selectionOffscreen(0, 0, 0, 20));
}

TEST_CASE("mode pill hit-testing maps the search-row pill band to modes") {
    const std::array<tapir::popup::ModePillHit, 2> pills{{
        {500.0f, 44.0f, 0}, // Apps (active)
        {552.0f, 64.0f, 1}, // Clipboard (inactive)
    }};
    const float top = 19.0f;
    const float height = 24.0f;
    CHECK_EQ(modePillAt(520.0f, 30.0f, top, height, pills), 0);
    CHECK_EQ(modePillAt(580.0f, 30.0f, top, height, pills), 1);
    CHECK_EQ(modePillAt(548.0f, 30.0f, top, height, pills), -1);
    CHECK_EQ(modePillAt(580.0f, 10.0f, top, height, pills), -1);
    CHECK_EQ(modePillAt(580.0f, 30.0f, top, height, {}), -1);
}

TEST_CASE("AP11 a small drawn box tests a target at least 32 DIP square") {
    using tapir::popup::expandedHitRect;
    // A 22 DIP drawn box grows to 32 DIP around its center.
    const auto small = expandedHitRect(100.0f, 20.0f, 22.0f, 22.0f, 32.0f);
    CHECK(small.left == doctest::Approx(95.0f));
    CHECK(small.top == doctest::Approx(15.0f));
    CHECK(small.width == doctest::Approx(32.0f));
    CHECK(small.height == doctest::Approx(32.0f));
    // Axis by axis: a wide box keeps its width, a short one grows.
    const auto wide = expandedHitRect(10.0f, 10.0f, 44.0f, 22.0f, 32.0f);
    CHECK(wide.left == doctest::Approx(10.0f));
    CHECK(wide.width == doctest::Approx(44.0f));
    CHECK(wide.top == doctest::Approx(5.0f));
    CHECK(wide.height == doctest::Approx(32.0f));
    // Already at the minimum: untouched.
    const auto big = expandedHitRect(1.0f, 2.0f, 40.0f, 40.0f, 32.0f);
    CHECK(big.left == doctest::Approx(1.0f));
    CHECK(big.top == doctest::Approx(2.0f));
    CHECK(big.width == doctest::Approx(40.0f));
    CHECK(big.height == doctest::Approx(40.0f));
}

TEST_CASE("AU2 the menu filter's clear button hugs the text but never crosses the reserved slots") {
    using tapir::popup::filterClearLeftDip;
    constexpr float gap = 8.0f;
    constexpr float clearW = 22.0f;
    // Short filter: one gap after the painted text.
    CHECK(filterClearLeftDip(110.0f, 466.0f, clearW, gap) == doctest::Approx(118.0f));
    // Long filter reaching the slots: pinned just left of the reserved group.
    CHECK(filterClearLeftDip(460.0f, 466.0f, clearW, gap) == doctest::Approx(436.0f));
    // Exactly at the boundary: the clamp wins (never right of the slots).
    CHECK(filterClearLeftDip(440.0f, 466.0f, clearW, gap) == doctest::Approx(436.0f));
    // Degenerate (text right of the group): still never inside the slots.
    CHECK(filterClearLeftDip(600.0f, 466.0f, clearW, gap) == doctest::Approx(436.0f));
}

TEST_CASE("result row hit-testing accounts for inline section headers") {
    constexpr float search = 62.0f;
    constexpr float header = 28.0f;
    constexpr float row = 48.0f;
    const std::array<std::size_t, 2> headers{0, 2};

    CHECK_EQ(resultRowAtY(search - 1.0f, 4, headers, search, header, row), -1);
    // A section header sits above row 0 and is not a row.
    CHECK_EQ(resultRowAtY(search + 4.0f, 4, headers, search, header, row), -1);
    CHECK_EQ(resultRowAtY(search + header + 4.0f, 4, headers, search, header, row), 0);
    CHECK_EQ(resultRowAtY(search + header + row + 4.0f, 4, headers, search, header, row), 1);
    // The All apps header pushes every later row down by one header height.
    CHECK_EQ(resultRowAtY(search + 2.0f * (header + row) + 4.0f, 4, headers, search, header, row), 2);
    CHECK_EQ(resultRowAtY(search + 2.0f * (header + row) + row + 4.0f, 4, headers, search, header, row), 3);
    CHECK_EQ(resultRowAtY(search + 2.0f * (header + row) + 2.0f * row + 4.0f, 4, headers,
                          search, header, row),
             -1);

    const std::array<std::size_t, 1> oneHeader{0};
    CHECK_EQ(resultRowAtY(search + header + row + 4.0f, 2, oneHeader, search, header, row), 1);
    CHECK_EQ(resultRowAtY(search + header + 4.0f, 0, oneHeader, search, header, row), -1);
}

TEST_CASE("filterMoreActions caps output at the span size") {
    MoreItem out[1]{};
    const auto count = filterMoreActions(true, false, true, L"o", out);
    REQUIRE_EQ(count, 1U);
    CHECK(out[0].action == MoreAction::Open);
    CHECK_EQ(out[0].label, L"Open");
}

TEST_CASE("pin marker keeps the timestamp inset and adds no right-hand label slot") {
    constexpr float width = 680.0f;
    const auto pin = pinMarkerLayout(width, 68.0f);
    CHECK(pin.width == doctest::Approx(16.0f));
    CHECK(pin.left == doctest::Approx(width - kResultRowRightInsetDip - 16.0f));
    CHECK(pin.left + pin.width == doctest::Approx(width - kResultRowRightInsetDip));
}

TEST_CASE("pin marker leaves the title a gap before the marker") {
    const auto pin = pinMarkerLayout(680.0f, 68.0f);
    CHECK(pin.titleRight > 68.0f);
    CHECK(pin.titleRight + 8.0f == doctest::Approx(pin.left));
}

TEST_CASE("pin marker survives down to a minimal title, then drops") {
    // The marker carries the pinned state the cap also names, so it only
    // drops when the title cannot keep even a minimal run (32 DIP).
    CHECK(pinMarkerLayout(139.0f, 68.0f).width == 0.0f);
    CHECK(pinMarkerLayout(140.0f, 68.0f).width == 16.0f);
    CHECK(pinMarkerLayout(200.0f, 68.0f).width == 16.0f);
}

TEST_CASE("letterTileInitial picks the app name's first letter") {
    CHECK_EQ(tapir::popup::letterTileInitial(L"Visual Studio Code"), L'V');
    CHECK_EQ(tapir::popup::letterTileInitial(L"chrome"), L'C');
    CHECK_EQ(tapir::popup::letterTileInitial(L"7-Zip"), L'7');
    CHECK_EQ(tapir::popup::letterTileInitial(L"  notion"), L'N');
    CHECK_EQ(tapir::popup::letterTileInitial(L""), L'?');
    CHECK_EQ(tapir::popup::letterTileInitial(L"   "), L'?');
}

TEST_CASE("W1 ordinary delete at 680 keeps the remedy tail whole (Y2 wrap-on-yield)") {
    using tapir::popup::BarCapText;
    const std::array<BarCapText, 3> left{BarCapText{L"Del", L" Delete", 2},
                                         BarCapText{L"Ctrl+P", L" Pin", 1},
                                         BarCapText{L"Ctrl+Z", L" Undo", 3}};
    const std::array<BarCapText, 2> right{BarCapText{L"Enter", L" Paste"},
                                          BarCapText{L"Ctrl+K", L" Actions"}};
    const std::wstring_view sentence =
        L"Deleted \"abcdefghijklmnopqrstuvwx\" (Ctrl+Z to undo)";
    // AE6: caps fit alone at 680, so no wrap and no yield; the
    // sentence stays whole on its own line (tail intact).
    CHECK_FALSE(commandBarWraps(680.0f, 1.0f, false, false, left, right, sentence));
    // The shared decision allocates the full sentence (tail intact):
    // allocated >= the tail-aware floor and not ellipsized.
    std::array<float, 3> leftW{};
    for (std::size_t i = 0; i < left.size(); ++i)
        leftW[i] = tapir::popup::estimatedCapBlockDip(left[i], 1.0f);
    std::array<float, 2> rightW{};
    for (std::size_t i = 0; i < right.size(); ++i)
        rightW[i] = tapir::popup::estimatedCapBlockDip(right[i], 1.0f);
    const float statusW = tapir::popup::estimatedStatusWidthDip(sentence, 1.0f);
    const float floorW = tapir::popup::estimatedStatusFloorDip(sentence, 1.0f);
    CHECK(floorW < statusW);
    const BarLayoutDecision d = decideBarLayout(
        680.0f - tapir::popup::wrapSafetyMarginDip(1.0f), false, 16.0f, left, leftW,
        right, rightW, statusW, floorW, true, 16.0f, 12.0f);
    CHECK_FALSE(d.statusEllipsized);
    CHECK_FALSE(d.primaryEllipsized);
    CHECK_EQ(d.statusAllocatedDip, doctest::Approx(statusW));
    CHECK(d.statusAllocatedDip >= floorW);
    // AE6: no cap yielded at the margin-adjusted width; Pin keeps its
    // line-1 home and the tail fits whole on the status line.
    CHECK_FALSE(d.leftCapYielded);
    CHECK(d.leftShown[1]); // Pin on line 1
    CHECK(d.statusAllocatedDip >= statusW);
}

TEST_CASE("W1 triple state at 680 wraps with the tail protected or Undo on line 2") {
    using tapir::popup::BarCapText;
    const std::array<BarCapText, 3> left{BarCapText{L"Del", L" Delete", 2},
                                         BarCapText{L"Ctrl+P", L" Pin", 1},
                                         BarCapText{L"Ctrl+Z", L" Undo", 3}};
    const std::array<BarCapText, 2> right{
        BarCapText{L"Enter", L" Paste \"abcdefghijklmnopqrstuvwx\" (offscreen)"},
        BarCapText{L"Ctrl+K", L" Actions"}};
    const std::wstring_view sentence =
        L"Deleted \"abcdefghijklmnopqrstuvwx\" (Ctrl+Z to undo)";
    // AE6: caps fit alone at 680 — no wrap; the tail rides its own line.
    CHECK_FALSE(commandBarWraps(680.0f, 1.0f, false, false, left, right, sentence));
    std::array<float, 3> leftW{};
    for (std::size_t i = 0; i < left.size(); ++i)
        leftW[i] = tapir::popup::estimatedCapBlockDip(left[i], 1.0f);
    std::array<float, 2> rightW{};
    for (std::size_t i = 0; i < right.size(); ++i)
        rightW[i] = tapir::popup::estimatedCapBlockDip(right[i], 1.0f);
    const float statusW = tapir::popup::estimatedStatusWidthDip(sentence, 1.0f);
    const float floorW = tapir::popup::estimatedStatusFloorDip(sentence, 1.0f);
    // Wrapped decision: the remedy tail is intact on its own line (allocation
    // covers the tail-aware floor, so the preview can shorten before the
    // tail), or the Undo cap flowed to line 2 where it is still visible.
    const BarLayoutDecision d = decideBarLayout(
        680.0f - tapir::popup::wrapSafetyMarginDip(1.0f), true, 16.0f, left, leftW,
        right, rightW, statusW, floorW, true, 16.0f, 12.0f);
    const bool tailProtectedOnLine1 = d.statusAllocatedDip >= floorW;
    const bool undoVisibleOnLine2 = !d.leftShown[2]; // Undo yielded off line 1
    const bool either = tailProtectedOnLine1 || undoVisibleOnLine2;
    CHECK(either);
    CHECK(d.statusAllocatedDip >= 0.0f);
    CHECK(d.rightShown[0]); // primary never hidden
}

TEST_CASE("W1/W9 narrow widths never return negative allocations or hide the primary") {
    using tapir::popup::BarCapText;
    const std::array<BarCapText, 3> left{BarCapText{L"Del", L" Delete", 2},
                                         BarCapText{L"Ctrl+P", L" Pin", 1},
                                         BarCapText{L"Ctrl+Z", L" Undo", 3}};
    const std::array<BarCapText, 2> right{BarCapText{L"Enter", L" Paste"},
                                          BarCapText{L"Ctrl+K", L" Actions"}};
    const std::wstring_view sentence =
        L"Deleted \"abcdefghijklmnopqrstuvwx\" (Ctrl+Z to undo)";
    const float statusW = tapir::popup::estimatedStatusWidthDip(sentence, 1.0f);
    const float floorW = tapir::popup::estimatedStatusFloorDip(sentence, 1.0f);
    const std::array<BarCapText, 1> onlyLeft{BarCapText{L"Del", L" Delete", 2}};
    const std::array<float, 1> onlyLeftW{80.0f};
    // Extreme narrow: the decision grants the tail floor (never negative)
    // and ellipsizes the primary instead of hiding it.
    const BarLayoutDecision tiny = decideBarLayout(
        120.0f, false, 16.0f, onlyLeft, onlyLeftW, right,
        std::array<float, 2>{90.0f, 80.0f}, statusW, floorW, true, 16.0f, 12.0f);
    CHECK(tiny.statusAllocatedDip >= 0.0f);
    // AE6: the own-line allocation is the full (tiny) width, clamped.
    CHECK_EQ(tiny.statusAllocatedDip, doctest::Approx(120.0f));
    CHECK(tiny.statusEllipsized);
    CHECK(tiny.primaryEllipsized);
    CHECK(tiny.rightShown[0]);
    // A nonsensical negative floor from a caller still cannot produce a
    // negative allocation.
    const BarLayoutDecision bogus = decideBarLayout(
        200.0f, false, 16.0f, onlyLeft, onlyLeftW, right,
        std::array<float, 2>{90.0f, 80.0f}, 100.0f, -50.0f, true, 16.0f, 12.0f);
    CHECK(bogus.statusAllocatedDip >= 0.0f);
    CHECK(left.size() == 3U);
}

TEST_CASE("W4 section-header planning is scroll-aware") {
    using tapir::popup::sectionHeadersAboveRow;
    using tapir::popup::visibleSectionHeaderCount;
    using tapir::popup::visibleSectionHeaderRows;
    const std::array<std::size_t, 1> recent{0};
    const std::array<std::size_t, 2> two{0, 7};
    std::array<std::size_t, 2> out{};
    // Z8.6: the section containing the first visible row keeps its header
    // reserved/drawn at the top even when scrolled mid-section, so the
    // visible rows are never unlabelled.
    CHECK_EQ(visibleSectionHeaderCount(recent, 3, 8), 1U);
    REQUIRE_EQ(visibleSectionHeaderRows(recent, 3, 8, out), 1U);
    CHECK_EQ(out[0], 0U);
    // At the top both headers show, rebased identity.
    CHECK_EQ(visibleSectionHeaderCount(two, 0, 8), 2U);
    REQUIRE_EQ(visibleSectionHeaderRows(two, 0, 8, out), 2U);
    CHECK_EQ(out[0], 0U);
    CHECK_EQ(out[1], 7U);
    // Scrolled mid-Frequent: its header pins at the top (rebased 0) and the
    // All apps header rebases onto the window.
    CHECK_EQ(visibleSectionHeaderCount(two, 3, 8), 2U);
    REQUIRE_EQ(visibleSectionHeaderRows(two, 3, 8, out), 2U);
    CHECK_EQ(out[0], 0U);
    CHECK_EQ(out[1], 4U);
    // Scrolled into the last section: only its header, pinned at the top.
    CHECK_EQ(visibleSectionHeaderCount(two, 8, 8), 1U);
    REQUIRE_EQ(visibleSectionHeaderRows(two, 8, 8, out), 1U);
    CHECK_EQ(out[0], 0U);
    // A header exactly at the window end is out; exactly at its start is in.
    CHECK_EQ(visibleSectionHeaderCount(two, 0, 7), 1U);
    CHECK_EQ(visibleSectionHeaderCount(two, 7, 8), 1U);
    REQUIRE_EQ(visibleSectionHeaderRows(two, 7, 8, out), 1U);
    CHECK_EQ(out[0], 0U);
    // Empty window / empty plan.
    CHECK_EQ(visibleSectionHeaderCount(two, 0, 0), 0U);
    CHECK_EQ(visibleSectionHeaderCount(std::span<const std::size_t>{}, 0, 8), 0U);
    // Output span truncation caps the written count.
    std::array<std::size_t, 1> tinyOut{};
    CHECK_EQ(visibleSectionHeaderRows(two, 0, 8, tinyOut), 1U);
    // Headers above a visible row (UIA row rects): only in-view headers at
    // or above the row count.
    const std::array<std::size_t, 2> bestOther{0, 1};
    CHECK_EQ(sectionHeadersAboveRow(bestOther, 0, 0), 1U);
    CHECK_EQ(sectionHeadersAboveRow(bestOther, 0, 3), 2U);
    CHECK_EQ(sectionHeadersAboveRow(bestOther, 1, 0), 1U); // "Other" header at row 1
    // Z8.6: scrolled past both first-rows, the containing ("Other") section
    // header is pinned above the first visible row.
    CHECK_EQ(sectionHeadersAboveRow(bestOther, 2, 0), 1U);
    CHECK_EQ(sectionHeadersAboveRow(recent, 3, 5), 1U);
}

TEST_CASE("W7 wrap safety margin scales with the text factor") {
    CHECK_EQ(tapir::popup::wrapSafetyMarginDip(1.0f), doctest::Approx(10.0f));
    CHECK_EQ(tapir::popup::wrapSafetyMarginDip(1.5f), doctest::Approx(15.0f));
    CHECK_EQ(tapir::popup::wrapSafetyMarginDip(2.0f), doctest::Approx(20.0f));
    CHECK_EQ(tapir::popup::wrapSafetyMarginDip(0.0f), doctest::Approx(0.0f));
}

TEST_CASE("W9 extreme-narrow clamps keep allocations non-negative") {
    // Allocation clamped to the available gap, never below zero.
    CHECK_EQ(tapir::popup::clampedAllocationDip(200.0f, 120.0f), doctest::Approx(120.0f));
    CHECK_EQ(tapir::popup::clampedAllocationDip(50.0f, 120.0f), doctest::Approx(50.0f));
    CHECK_EQ(tapir::popup::clampedAllocationDip(200.0f, -5.0f), doctest::Approx(0.0f));
    CHECK_EQ(tapir::popup::clampedAllocationDip(-10.0f, 100.0f), doctest::Approx(0.0f));
    // Ellipsized primary minimum: keycap (5 chars at 5.15 + 12 padding)
    // + 6 gap + one ellipsis char at the label estimate (5.35), at 1.0.
    CHECK_EQ(tapir::popup::ellipsizedPrimaryMinWidthDip(L"Enter", 1.0f),
             doctest::Approx(5.0f * 5.15f + 12.0f + 6.0f + 5.35f));
    CHECK(tapir::popup::ellipsizedPrimaryMinWidthDip(L"", 1.0f) >= 0.0f);
    CHECK(tapir::popup::ellipsizedPrimaryMinWidthDip(L"Enter", 2.0f) >
          tapir::popup::ellipsizedPrimaryMinWidthDip(L"Enter", 1.0f));
    CHECK(tapir::popup::ellipsizedPrimaryMinWidthDip(L"Enter", 0.0f) >= 0.0f);
}

TEST_CASE("W10 glyph boxes scale with the text factor and are identical at 1.0") {
    CHECK_EQ(tapir::popup::searchGlyphBoxDip(1.0f), 20.0f);
    CHECK_EQ(tapir::popup::funnelGlyphBoxDip(1.0f), 20.0f);
    CHECK_EQ(tapir::popup::headerTextOffsetDip(1.0f), 6.0f);
    CHECK_EQ(tapir::popup::pinMarkerWidthDip(1.0f), 16.0f);
    CHECK_EQ(tapir::popup::searchGlyphBoxDip(1.5f), 30.0f);
    CHECK_EQ(tapir::popup::searchGlyphBoxDip(2.0f), 40.0f);
    CHECK_EQ(tapir::popup::funnelGlyphBoxDip(1.5f), 30.0f);
    // X8: the funnel advance scales with the glyph box (base 24 DIP).
    CHECK_EQ(tapir::popup::funnelAdvanceDip(1.0f), 24.0f);
    CHECK_EQ(tapir::popup::funnelAdvanceDip(1.5f), 36.0f);
    CHECK_EQ(tapir::popup::funnelAdvanceDip(2.0f), 48.0f);
    CHECK_EQ(tapir::popup::headerTextOffsetDip(1.5f), 9.0f);
    CHECK_EQ(tapir::popup::headerTextOffsetDip(2.0f), 12.0f);
    CHECK_EQ(tapir::popup::pinMarkerWidthDip(1.5f), 24.0f);
    CHECK_EQ(tapir::popup::pinMarkerWidthDip(2.0f), 32.0f);
    // The pin marker layout consumes the scaled width: at factor 2 the
    // marker is 32 DIP wide and the title stops 16 DIP before it (AX5: the
    // title gap scales with the text factor too).
    const auto scaled = tapir::popup::pinMarkerLayout(680.0f, 68.0f, 2.0f);
    CHECK_EQ(scaled.width, doctest::Approx(32.0f));
    // AB8: the right inset scales too (32 DIP at factor 2).
    CHECK_EQ(scaled.left, doctest::Approx(680.0f - 32.0f - 32.0f));
    CHECK_EQ(scaled.titleRight + 16.0f, doctest::Approx(scaled.left));
}

TEST_CASE("AX1 icon extraction size follows the text factor and the monitor DPI") {
    using tapir::popup::iconPixelSize;
    CHECK_EQ(iconPixelSize(1.0f, 96), 32u);
    CHECK_EQ(iconPixelSize(1.5f, 96), 48u);
    CHECK_EQ(iconPixelSize(2.0f, 96), 64u);
    CHECK_EQ(iconPixelSize(1.0f, 144), 48u);
    CHECK_EQ(iconPixelSize(1.5f, 144), 72u);
    CHECK_EQ(iconPixelSize(2.0f, 192), 128u);
    // At 96 DPI the extracted square matches the drawn tile exactly, so the
    // shell bitmap is never upscaled into it.
    CHECK_EQ(static_cast<float>(iconPixelSize(1.5f, 96)),
             tapir::popup::iconTileSizeDip(1.5f));
    // Degenerate inputs clamp to a 1 px square; a zero DPI reads as 96.
    CHECK_EQ(iconPixelSize(0.0f, 96), 1u);
    CHECK_EQ(iconPixelSize(1.0f, 0), 32u);
}

TEST_CASE("W2 single-line clipboard title reserves the timestamp width") {
    // On the title line: title width gives up stamp + 8 DIP gap.
    CHECK_EQ(tapir::popup::titleWidthReservingTimestampDip(500.0f, 60.0f, true),
             doctest::Approx(432.0f));
    // On the subtitle line (two-line row): the title is untouched.
    CHECK_EQ(tapir::popup::titleWidthReservingTimestampDip(500.0f, 60.0f, false),
             doctest::Approx(500.0f));
    // No stamp: untouched; an over-wide stamp clamps at the 1 DIP minimum
    // the renderer already enforces on row text widths.
    CHECK_EQ(tapir::popup::titleWidthReservingTimestampDip(500.0f, 0.0f, true),
             doctest::Approx(500.0f));
    CHECK_EQ(tapir::popup::titleWidthReservingTimestampDip(500.0f, -10.0f, true),
             doctest::Approx(500.0f));
    CHECK_EQ(tapir::popup::titleWidthReservingTimestampDip(50.0f, 600.0f, true),
             doctest::Approx(1.0f));
    // AX5: the gap scales with the text factor (16 DIP at 2x), not fixed 8.
    CHECK_EQ(tapir::popup::titleWidthReservingTimestampDip(500.0f, 60.0f, true, 2.0f),
             doctest::Approx(500.0f - 60.0f - 16.0f));
}

TEST_CASE("AR9 timestamp column caps at a minimal title run and never starts left of it") {
    using tapir::popup::timestampColumnLayout;
    constexpr float textLeft = 136.0f;
    constexpr float stampRight = 304.0f;
    // A stamp that fits the available run keeps its full width, right-aligned.
    const auto fits = timestampColumnLayout(textLeft, stampRight, 60.0f, 1.0f);
    CHECK_EQ(fits.widthDip, doctest::Approx(60.0f));
    CHECK_EQ(fits.xDip, doctest::Approx(stampRight - 60.0f));
    // An over-wide stamp is capped so the text column keeps 32 DIP * factor
    // (the pin marker's floor) plus the title gap, which scales too (AX5:
    // 16 DIP at 2x).
    const auto capped = timestampColumnLayout(textLeft, stampRight, 220.0f, 2.0f);
    CHECK_EQ(capped.widthDip,
             doctest::Approx(stampRight - textLeft - 32.0f * 2.0f -
                             2.0f * tapir::popup::kTimestampTitleGapDip));
    CHECK_EQ(capped.xDip, doctest::Approx(textLeft + 32.0f * 2.0f +
                                          2.0f * tapir::popup::kTimestampTitleGapDip));
    CHECK(capped.xDip + capped.widthDip <= stampRight);
    // No room for the floor: the stamp is dropped instead of overlapping.
    const auto none = timestampColumnLayout(100.0f, 150.0f, 60.0f, 2.0f);
    CHECK_EQ(none.widthDip, 0.0f);
    // Degenerate inputs never produce a negative column.
    const auto degenerate = timestampColumnLayout(100.0f, 90.0f, -5.0f, 1.0f);
    CHECK_EQ(degenerate.widthDip, 0.0f);
}

TEST_CASE("AW1 pin beside the stamp yields instead of crushing the title") {
    using tapir::popup::pinLeftBesideStampDip;
    constexpr float titleLeft = 68.0f;
    // Room to spare: the pin sits 8 DIP left of the stamp.
    CHECK_EQ(pinLeftBesideStampDip(300.0f, 16.0f, titleLeft, 1.0f),
             doctest::Approx(276.0f));
    // Tight at 2x: the stamp already capped itself at the title floor, so
    // the 32 DIP pin would leave only 24 DIP of title - it drops instead.
    CHECK_EQ(pinLeftBesideStampDip(140.0f, 32.0f, titleLeft, 2.0f), 0.0f);
    // Exactly the floor (64 DIP at 2x) keeps the pin; the title gap is 16
    // DIP at 2x (AX5), so the stamp must start that much further right.
    CHECK_EQ(pinLeftBesideStampDip(196.0f, 32.0f, titleLeft, 2.0f),
             doctest::Approx(148.0f));
}

TEST_CASE("Y1 untailed status fit backs off to a word boundary") {
    // The untailed fit (armed prompt has no remedy tail) uses the same
    // word-boundary helper as the tailed head: no bare mid-word stub
    // where a boundary exists in the fitted run.
    const std::wstring_view armed = L"Press again to delete 12 unpinned items";
    const std::size_t fit = armed.find(L"unpinned") + 3; // mid-word
    CHECK_EQ(tapir::popup::wordBoundaryPrefixLength(armed, fit),
             armed.find(L" ", armed.find(L"12")));
    // Single long word: fitChars fallback unchanged.
    CHECK_EQ(tapir::popup::wordBoundaryPrefixLength(L"abcdefghij", 4), 4U);
}

TEST_CASE("AE6 wrap-on-yield: caps wrap only when the caps themselves overflow") {
    using tapir::popup::BarCapText;
    // Ordinary delete bar at 680 fits caps-only (AE6): no wrap, with or
    // without the sentence. The triple-state bar (offscreen primary)
    // overflows caps-only, so Pin yields and the bar wraps (Y2 kept for
    // cap-driven overflow).
    const std::array<BarCapText, 3> left{BarCapText{L"Del", L" Delete", 2},
                                         BarCapText{L"Ctrl+P", L" Pin", 1},
                                         BarCapText{L"Ctrl+Z", L" Undo", 3}};
    const std::array<BarCapText, 2> right{BarCapText{L"Enter", L" Paste"},
                                          BarCapText{L"Ctrl+K", L" Actions"}};
    CHECK_FALSE(commandBarWraps(680.0f, 1.0f, false, false, left, right,
                                L"Deleted \"abcdefghijklmnopqrstuvwx\" (Ctrl+Z to undo)"));
    const std::array<BarCapText, 2> tripleRight{
        BarCapText{L"Enter", L" Paste \"abcdefghijklmnopqrstuvwx\" (offscreen)"},
        BarCapText{L"Ctrl+K", L" Actions"}};
    // Caps alone fit at 680 under AE6; at 560 they overflow and wrap.
    CHECK(commandBarWraps(560.0f, 1.0f, false, false, left, tripleRight,
                          L"Deleted \"abcdefghijklmnopqrstuvwx\" (Ctrl+Z to undo)"));
}

TEST_CASE("Y7.12 undo promise is end-anchored, not a mid-string mention") {
    using tapir::popup::CaptureStatusAction;
    // Real undo sentences end with the tail (producers append it last).
    CHECK(tapir::popup::statusPromisesUndo(L"Deleted \"x\" (Ctrl+Z to undo)"));
    CHECK(tapir::popup::statusPromisesUndo(
        L"Deleted 3 clipboard items (Ctrl+Z to undo)"));
    // A quoted preview mentioning the literal tail mid-string is not a
    // promise the sentence itself makes.
    CHECK_FALSE(tapir::popup::statusPromisesUndo(
        L"Copied \"notes (Ctrl+Z to undo) draft\""));
    CHECK(tapir::popup::captureStatusAction(
              false, 0, 4, L"Copied \"notes (Ctrl+Z to undo) draft\"", false) ==
          CaptureStatusAction::Keep);
}

TEST_CASE("Y3 countLeadingLaunched counts the absolute launched prefix") {
    // Absolute results from index 0: the boundary is invariant under
    // scroll (the caller passes the full list, never a scrolled window).
    const std::array<std::uint32_t, 6> counts{5, 3, 2, 0, 4, 1};
    CHECK_EQ(tapir::popup::countLeadingLaunched(counts), 3U);
    CHECK_EQ(tapir::popup::countLeadingLaunched(
                 std::span<const std::uint32_t>{counts.data(), 0}), 0U);
    const std::array<std::uint32_t, 2> none{0, 7};
    CHECK_EQ(tapir::popup::countLeadingLaunched(none), 0U);
    const std::array<std::uint32_t, 2> all{1, 9};
    CHECK_EQ(tapir::popup::countLeadingLaunched(all), 2U);
}

TEST_CASE("Y4 AT point bands: pane, right bound, empty state, search") {
    using tapir::popup::AtPointBands;
    using tapir::popup::AtPointTarget;
    const AtPointBands pane{500.0f, 200.0f, 400.0f, 280.0f, 62.0f,
                            true, true, false, false};
    // Pane point maps to the selected row even with no visibility input
    // (an offscreen selection still shows in the pane by design).
    CHECK(tapir::popup::atPointTarget(pane) == AtPointTarget::PaneDisplayedRow);
    // Outside the window on the right -> Root, never the pane/row.
    AtPointBands outside = pane;
    outside.xDip = 680.0f; // == list+pane
    CHECK(tapir::popup::atPointTarget(outside) == AtPointTarget::Root);
    outside.xDip = -1.0f;
    CHECK(tapir::popup::atPointTarget(outside) == AtPointTarget::Root);
    // Empty state: the label point (inside the 1-row Results rect) -> Root.
    AtPointBands empty = pane;
    empty.emptyState = true;
    empty.xDip = 100.0f;
    CHECK(tapir::popup::atPointTarget(empty) == AtPointTarget::Root);
    // Menu open: no pane mapping (menu-closed details mapping only).
    AtPointBands menu = pane;
    menu.menuOpen = true;
    CHECK(tapir::popup::atPointTarget(menu) == AtPointTarget::Other);
    // Search band inside the list width -> Search (W6 preserved).
    AtPointBands search = pane;
    search.xDip = 100.0f;
    search.yDip = 10.0f;
    CHECK(tapir::popup::atPointTarget(search) == AtPointTarget::Search);
    // AR6: the search row is the top band across the full width - a point in
    // it over the pane column is Search, not the pane's displayed row.
    AtPointBands searchOverPane = pane;
    searchOverPane.xDip = 500.0f;
    searchOverPane.yDip = 10.0f;
    CHECK(tapir::popup::atPointTarget(searchOverPane) == AtPointTarget::Search);
    // Command-bar band inside the list -> Other (caller -> Root, W6).
    AtPointBands bar = pane;
    bar.xDip = 100.0f;
    bar.yDip = 600.0f;
    CHECK(tapir::popup::atPointTarget(bar) == AtPointTarget::Other);
    // Z8.4/K4: with a window bottom, points below it map to Root in both
    // APIs — never the pane's selected row or the search band. A zero
    // bottom (default) keeps the old unbounded behaviour above.
    AtPointBands below = pane;
    below.windowHeightDip = 400.0f;
    below.yDip = 450.0f; // below the window, inside the pane column
    CHECK(tapir::popup::atPointTarget(below) == AtPointTarget::Root);
    below.xDip = 100.0f;
    below.yDip = 500.0f; // below the window, inside the list column
    CHECK(tapir::popup::atPointTarget(below) == AtPointTarget::Root);
    below.yDip = 400.0f; // exactly at the bottom edge: outside
    CHECK(tapir::popup::atPointTarget(below) == AtPointTarget::Root);
    below.xDip = 500.0f;
    below.yDip = 399.0f; // still inside: pane mapping intact
    CHECK(tapir::popup::atPointTarget(below) == AtPointTarget::PaneDisplayedRow);
    // No selection: pane point is not a selected-row hit.
    AtPointBands nosel = pane;
    nosel.hasSelection = false;
    CHECK(tapir::popup::atPointTarget(nosel) == AtPointTarget::Other);
}

TEST_CASE("AL3 drawn cap labels carry the (hovered) suffix only on the hovered target") {
    CHECK_EQ(tapir::popup::hoveredCapLabel(L" Paste", true), L" Paste (hovered)");
    CHECK_EQ(tapir::popup::hoveredCapLabel(L" Paste", false), L" Paste");
    CHECK_EQ(tapir::popup::hoveredCapLabel(L"", true), L"");
    CHECK(tapir::popup::deleteCapIsEntryLabel(L" Delete"));
    CHECK(tapir::popup::deleteCapIsEntryLabel(L" Delete (hovered)"));
    CHECK_FALSE(tapir::popup::deleteCapIsEntryLabel(L" Delete text"));
    CHECK_FALSE(tapir::popup::deleteCapIsEntryLabel(L" Delete text (hovered)"));
    CHECK_FALSE(tapir::popup::deleteCapIsEntryLabel(L""));
}

TEST_CASE("AL13 details scroll snaps to whole lines, flush at the maximum") {
    CHECK_EQ(tapir::popup::snappedDetailsScrollDip(25.0f, 10.0f, 100.0f),
             doctest::Approx(20.0f));
    CHECK_EQ(tapir::popup::snappedDetailsScrollDip(93.0f, 10.0f, 95.0f),
             doctest::Approx(90.0f));
    CHECK_EQ(tapir::popup::snappedDetailsScrollDip(95.0f, 10.0f, 95.0f),
             doctest::Approx(95.0f));
    CHECK_EQ(tapir::popup::snappedDetailsScrollDip(120.0f, 10.0f, 95.0f),
             doctest::Approx(95.0f));
    CHECK_EQ(tapir::popup::snappedDetailsScrollDip(-5.0f, 10.0f, 95.0f),
             doctest::Approx(0.0f));
    CHECK_EQ(tapir::popup::snappedDetailsScrollDip(25.0f, 0.0f, 100.0f),
             doctest::Approx(25.0f));
}

TEST_CASE("Y5 details scroll clamp bounds the stored offset") {
    CHECK_EQ(tapir::popup::clampedDetailsScrollDip(120.0f, 80.0f),
             doctest::Approx(80.0f));
    CHECK_EQ(tapir::popup::clampedDetailsScrollDip(40.0f, 80.0f),
             doctest::Approx(40.0f));
    CHECK_EQ(tapir::popup::clampedDetailsScrollDip(-5.0f, 80.0f),
             doctest::Approx(0.0f));
    CHECK_EQ(tapir::popup::clampedDetailsScrollDip(10.0f, 0.0f),
             doctest::Approx(0.0f));
    CHECK_EQ(tapir::popup::clampedDetailsScrollDip(10.0f, -3.0f),
             doctest::Approx(0.0f));
}

TEST_CASE("Y7.5 whitespace-only text has no visible chars") {
    CHECK(tapir::popup::isWhitespaceOnlyText(L""));
    CHECK(tapir::popup::isWhitespaceOnlyText(L"  \t\r\n "));
    CHECK_FALSE(tapir::popup::isWhitespaceOnlyText(L" x "));
    CHECK_FALSE(tapir::popup::isWhitespaceOnlyText(L"a"));
}

TEST_CASE("AT6 character count label is singular at one") {
    using tapir::popup::charCountLabel;
    CHECK_EQ(charCountLabel(0), L"0 chars"); // whitespace-only "(empty)"
    CHECK_EQ(charCountLabel(1), L"1 char");
    CHECK_EQ(charCountLabel(2), L"2 chars");
    CHECK_EQ(charCountLabel(42), L"42 chars");
}

TEST_CASE("Y7.10 selection follows the same entry across a capture") {
    using tapir::popup::selectionFollowingCapture;
    const std::array<std::size_t, 3> before{10, 11, 12};
    // Capture moved entry 12 to the top in the new ranking.
    const std::array<std::size_t, 4> after{12, 10, 11, 13};
    CHECK_EQ(selectionFollowingCapture(after, true, 12), 0U);
    CHECK_EQ(selectionFollowingCapture(after, true, 11), 2U);
    // Entry gone (evicted/filtered): fall back to the top.
    CHECK_EQ(selectionFollowingCapture(after, true, 99), 0U);
    // No prior selection: top.
    CHECK_EQ(selectionFollowingCapture(after, false, 11), 0U);
    CHECK_EQ(selectionFollowingCapture(std::span<const std::size_t>{}, true, 11), 0U);
    (void)before;
}

TEST_CASE("Z2 measured bar verdict drives the wrap decision") {
    using tapir::popup::BarLayoutDecision;
    BarLayoutDecision fit{};
    CHECK_FALSE(tapir::popup::barLayoutNeedsWrap(fit));
    BarLayoutDecision yielded = fit;
    yielded.leftCapYielded = true;
    CHECK(tapir::popup::barLayoutNeedsWrap(yielded));
    BarLayoutDecision ellipsizedPrimary = fit;
    ellipsizedPrimary.primaryEllipsized = true;
    // AO9: the primary shrinks on line 1; alone it never needs line 2.
    CHECK_FALSE(tapir::popup::barLayoutNeedsWrap(ellipsizedPrimary));
    BarLayoutDecision ellipsizedStatus = fit;
    ellipsizedStatus.statusEllipsized = true;
    // AE6: a too-wide status middle-shortens on its own line; it never
    // wraps the caps.
    CHECK_FALSE(tapir::popup::barLayoutNeedsWrap(ellipsizedStatus));
    BarLayoutDecision hiddenRight = fit;
    hiddenRight.rightCount = 3;
    hiddenRight.rightShown[0] = true;
    hiddenRight.rightShown[1] = false;
    hiddenRight.rightShown[2] = true;
    CHECK(tapir::popup::barLayoutNeedsWrap(hiddenRight));
    // Height verdict vs drawn verdict mismatch (either direction).
    CHECK(tapir::popup::wrapVerdictMismatch(true, false));
    CHECK(tapir::popup::wrapVerdictMismatch(false, true));
    CHECK_FALSE(tapir::popup::wrapVerdictMismatch(true, true));
    CHECK_FALSE(tapir::popup::wrapVerdictMismatch(false, false));
}

TEST_CASE("Z5 ordinary-delete estimate trigger: unwrapped decision yields a left cap") {
    using tapir::popup::BarCapText;
    // The builder's Shift+Enter (right cap) estimate-drop fires on
    // exactly this trigger (unwrapped decision wraps on a left yield
    // under an undo-promising sentence); left caps are never dropped
    // (AA1) — they wrap to line 2 and the sentence stays whole on
    // line 1. Sentence = the shortened delete form.
    const std::array<BarCapText, 4> left{
        BarCapText{L"Del", L" Delete", 2}, BarCapText{L"Ctrl+P", L" Pin", 1},
        BarCapText{L"Ctrl+Z", L" Undo delete", 3}, BarCapText{L"Ctrl+D", L" Details", 1}};
    const std::array<BarCapText, 3> right{BarCapText{L"Enter", L" Paste"},
                                          BarCapText{L"Shift+Enter", L" Copy"},
                                          BarCapText{L"Ctrl+K", L" Actions"}};
    const std::wstring_view sentence = L"Deleted \"charl\u2026\" (Ctrl+Z to undo)";
    CHECK(tapir::popup::statusPromisesUndo(sentence));
    std::array<float, 4> leftW{};
    for (std::size_t i = 0; i < left.size(); ++i)
        leftW[i] = tapir::popup::estimatedCapBlockDip(left[i], 1.0f);
    std::array<float, 3> rightW{};
    for (std::size_t i = 0; i < right.size(); ++i)
        rightW[i] = tapir::popup::estimatedCapBlockDip(right[i], 1.0f);
    const BarLayoutDecision d = decideBarLayout(
        680.0f - tapir::popup::wrapSafetyMarginDip(1.0f), false, 16.0f, left, leftW,
        right, rightW, tapir::popup::estimatedStatusWidthDip(sentence, 1.0f),
        tapir::popup::estimatedStatusFloorDip(sentence, 1.0f), true, 16.0f, 12.0f);
    CHECK(d.leftCapYielded); // builder drops Shift+Enter here; left caps wrap (AA1)
}

TEST_CASE("Z4 Ctrl+Z precedence: text undo first, then delete undo, else wording") {
    using tapir::popup::CtrlZAction;
    // A text-undo step wins in every context (query, Apps, menu filter).
    CHECK(tapir::popup::ctrlZAction(false, false, true) == CtrlZAction::TextUndo);
    CHECK(tapir::popup::ctrlZAction(false, true, true) == CtrlZAction::TextUndo);
    CHECK(tapir::popup::ctrlZAction(true, false, true) == CtrlZAction::TextUndo);
    // Clipboard without a text step: restore the deletion.
    CHECK(tapir::popup::ctrlZAction(false, false, false) == CtrlZAction::UndoDelete);
    // Apps / menu without a text step: unavailable (wording says text undo).
    CHECK(tapir::popup::ctrlZAction(false, true, false) == CtrlZAction::UnavailableApps);
    CHECK(tapir::popup::ctrlZAction(true, false, false) == CtrlZAction::UnavailableMenu);
}

TEST_CASE("Z6 selection follows the entry-text key, not a positional index") {
    using tapir::popup::selectionFollowingEntryKey;
    const std::array<std::wstring_view, 4> after{L"delta", L"charlie", L"bravo", L"alpha"};
    CHECK_EQ(selectionFollowingEntryKey(after, true, L"bravo"), 2U);
    CHECK_EQ(selectionFollowingEntryKey(after, true, L"delta"), 0U);
    CHECK_EQ(selectionFollowingEntryKey(after, true, L"missing"), 0U);
    CHECK_EQ(selectionFollowingEntryKey(after, false, L"bravo"), 0U);
    CHECK_EQ(selectionFollowingEntryKey(after, true, L""), 0U);
    CHECK_EQ(selectionFollowingEntryKey(std::span<const std::wstring_view>{}, true, L"bravo"), 0U);
}

TEST_CASE("W3 clear-all confirm cap shows exactly while armed in the bar") {
    CHECK(tapir::popup::clearAllConfirmCapShown(true, false, false));
    CHECK_FALSE(tapir::popup::clearAllConfirmCapShown(false, false, false));
    // No bar in Apps mode or under the open More menu.
    CHECK_FALSE(tapir::popup::clearAllConfirmCapShown(true, true, false));
    CHECK_FALSE(tapir::popup::clearAllConfirmCapShown(true, false, true));
}

TEST_CASE("AA2 Delete key: text context edits text, empty field deletes entry") {
    using tapir::popup::DeleteKeyAction;
    // Text context (non-empty query or a selection) always edits text,
    // in both modes and in the menu filter.
    CHECK(tapir::popup::deleteKeyAction(false, false, false, true) ==
          DeleteKeyAction::TextForwardDelete);
    CHECK(tapir::popup::deleteKeyAction(true, false, false, true) ==
          DeleteKeyAction::TextForwardDelete);
    CHECK(tapir::popup::deleteKeyAction(false, true, false, true) ==
          DeleteKeyAction::TextForwardDelete);
    // Apps mode never deletes an entry.
    CHECK(tapir::popup::deleteKeyAction(true, false, false, false) ==
          DeleteKeyAction::TextForwardDelete);
    // Menu filter always edits its text.
    CHECK(tapir::popup::deleteKeyAction(false, true, false, false) ==
          DeleteKeyAction::TextForwardDelete);
    // Empty query + collapsed caret in Clipboard: the entry goes.
    CHECK(tapir::popup::deleteKeyAction(false, false, false, false) ==
          DeleteKeyAction::DeleteEntry);
    // The Ctrl+Shift+Delete chord keeps its clear-all meaning.
    CHECK(tapir::popup::deleteKeyAction(false, false, true, false) ==
          DeleteKeyAction::ClearAllUnpinned);
    CHECK(tapir::popup::deleteKeyAction(false, false, true, true) ==
          DeleteKeyAction::ClearAllUnpinned);
    // Context derivation: query text or a selection is text context.
    CHECK(tapir::popup::fieldHasDeleteTextContext(L"abc", false));
    CHECK(tapir::popup::fieldHasDeleteTextContext(L"", true));
    CHECK_FALSE(tapir::popup::fieldHasDeleteTextContext(L"", false));
}

TEST_CASE("AA3 undo cap names the NEXT undo step") {
    // Text step exists: Ctrl+Z will consume it first (precedence unchanged).
    CHECK_EQ(tapir::popup::undoCapLabel(false, false, true, true), L" Undo text");
    // No text step: the snapshot is next.
    CHECK_EQ(tapir::popup::undoCapLabel(false, false, false, true), L" Undo delete");
    // No snapshot: no cap, whatever the text step state.
    CHECK(tapir::popup::undoCapLabel(false, false, true, false).empty());
    CHECK(tapir::popup::undoCapLabel(false, false, false, false).empty());
    // Hidden in Apps mode and while the menu is open.
    CHECK(tapir::popup::undoCapLabel(false, true, false, true).empty());
    CHECK(tapir::popup::undoCapLabel(true, false, true, true).empty());
}

TEST_CASE("AA4 first Enter on an offscreen selection scrolls instead of activating") {
    CHECK(tapir::popup::selectionInWindow(1, 0, 3, 10));
    CHECK_FALSE(tapir::popup::selectionInWindow(5, 0, 3, 10));
    CHECK(tapir::popup::selectionInWindow(4, 3, 3, 10));
    CHECK_FALSE(tapir::popup::selectionInWindow(0, 0, 0, 10));
    CHECK(tapir::popup::enterShouldScrollSelectionIntoView(5, 0, 3, 10));
    CHECK(tapir::popup::enterShouldScrollSelectionIntoView(0, 3, 3, 10));
    CHECK_FALSE(tapir::popup::enterShouldScrollSelectionIntoView(1, 0, 3, 10));
    CHECK_FALSE(tapir::popup::enterShouldScrollSelectionIntoView(0, 0, 3, 0));
}

TEST_CASE("AA5 capture-follow key is derived once, never re-derived stale") {
    CHECK(tapir::popup::captureFollowKeyNeedsDerivation(false, true, L"bravo entry"));
    // A pending key from an earlier (hidden) capture must not be
    // overwritten from stale results[] indices.
    CHECK_FALSE(tapir::popup::captureFollowKeyNeedsDerivation(true, true, L"stale"));
    CHECK_FALSE(tapir::popup::captureFollowKeyNeedsDerivation(false, false, L"bravo"));
    CHECK_FALSE(tapir::popup::captureFollowKeyNeedsDerivation(false, true, L""));
}

TEST_CASE("AA7.8 caret offsets snap to a code-point boundary") {
    const std::wstring text = std::wstring{L"a"} + wchar_t{0xD83D} +
                              wchar_t{0xDE00} + L"b";
    CHECK_EQ(tapir::popup::snapToCodePointBoundary(text, 0), 0U);
    CHECK_EQ(tapir::popup::snapToCodePointBoundary(text, 1), 1U);
    // Offset 2 sits between the high and low surrogates: snap back.
    CHECK_EQ(tapir::popup::snapToCodePointBoundary(text, 2), 1U);
    CHECK_EQ(tapir::popup::snapToCodePointBoundary(text, 3), 3U);
    CHECK_EQ(tapir::popup::snapToCodePointBoundary(text, 4), 4U);
    // Past-the-end clamps; a lone high surrogate at the end is a boundary.
    CHECK_EQ(tapir::popup::snapToCodePointBoundary(text, 99), 4U);
    const std::wstring lone = std::wstring{L"x"} + wchar_t{0xD83D};
    CHECK_EQ(tapir::popup::snapToCodePointBoundary(lone, 2), 2U);
}

TEST_CASE("AQ1/AQ2 caret window fits the suffix beside the leading ellipsis") {
    // Fake DWrite metrics: every code unit is 10 DIP wide, so the expected
    // windows are exact and independent of the font.
    const auto unitWidth = [](std::size_t, std::size_t count) {
        return static_cast<float>(count) * 10.0f;
    };
    const std::wstring text = L"abcdefghij"; // 10 units
    // Caret at the end, 35 DIP of budget: the smallest suffix ending at the
    // caret is [7, 10) = 30 DIP; [6, 10) = 40 does not fit.
    CHECK_EQ(tapir::popup::caretWindowStart(text, 10, 35.0f, unitWidth), 7U);
    // A bigger budget keeps more context.
    CHECK_EQ(tapir::popup::caretWindowStart(text, 10, 75.0f, unitWidth), 3U);
    // Mid-text caret: the window ends at the caret, not the text end.
    CHECK_EQ(tapir::popup::caretWindowStart(text, 5, 25.0f, unitWidth), 3U);
    // Nothing fits: the window starts at the caret (empty suffix).
    CHECK_EQ(tapir::popup::caretWindowStart(text, 10, 0.0f, unitWidth), 10U);
    // Zero-width metrics fit everything.
    CHECK_EQ(tapir::popup::caretWindowStart(
                 text, 10, 0.0f,
                 [](std::size_t, std::size_t) { return 0.0f; }),
             0U);
    // AA7.8: the search runs in code units, so a raw start between a
    // surrogate pair snaps back to the pair's start: [2, 4) = 20 DIP fits a
    // 25 DIP budget but [1, 4) = 30 does not, and 2 is the low surrogate.
    const std::wstring pair =
        std::wstring{L"a"} + wchar_t{0xD83D} + wchar_t{0xDE00} + L"b";
    CHECK_EQ(tapir::popup::caretWindowStart(pair, 4, 25.0f, unitWidth), 1U);
}

TEST_CASE("AO11 matched offsets extend over the whole code point") {
    const std::wstring text = std::wstring{L"a"} + wchar_t{0xD83D} +
                              wchar_t{0xDE00} + L"b";
    // Ordinary chars extend one unit; a pair start extends over both.
    CHECK_EQ(tapir::popup::nextCodePointBoundary(text, 0), 1U);
    CHECK_EQ(tapir::popup::nextCodePointBoundary(text, 1), 3U);
    CHECK_EQ(tapir::popup::nextCodePointBoundary(text, 2), 3U);
    CHECK_EQ(tapir::popup::nextCodePointBoundary(text, 3), 4U);
    CHECK_EQ(tapir::popup::nextCodePointBoundary(text, 4), 4U);
    // Lone trailing high surrogate is one unit; past-the-end clamps.
    const std::wstring lone = std::wstring{L"x"} + wchar_t{0xD83D};
    CHECK_EQ(tapir::popup::nextCodePointBoundary(lone, 1), 2U);
    CHECK_EQ(tapir::popup::nextCodePointBoundary(lone, 99), 2U);
}

TEST_CASE("AB2 delete cap label names the text action under text context") {
    // AC1 truth table (label only; AA2 keyboard semantics unchanged):
    // empty query, collapsed caret -> entry Delete.
    CHECK_EQ(tapir::popup::deleteCapLabel(false, false, false, L"", 0, false),
             L" Delete");
    // Non-empty query, caret mid-text (forward delete would act).
    CHECK_EQ(tapir::popup::deleteCapLabel(false, false, false, L"abc", 1, false),
             L" Delete text");
    // Ranged selection at end of text: forward delete clears it.
    CHECK_EQ(tapir::popup::deleteCapLabel(false, false, false, L"abc", 3, true),
             L" Delete text");
    // AF2: caret at end, collapsed: cap stays VISIBLE (" Delete text")
    // but dimmed (deleteCapDimmed below) — forward delete would no-op.
    CHECK_EQ(tapir::popup::deleteCapLabel(false, false, false, L"abc", 3, false),
             L" Delete text");
    // Hidden in Apps mode, while the menu is open, and in the empty state.
    CHECK(tapir::popup::deleteCapLabel(true, false, false, L"", 0, false).empty());
    CHECK(tapir::popup::deleteCapLabel(true, false, false, L"abc", 1, false).empty());
    CHECK(tapir::popup::deleteCapLabel(false, true, false, L"", 0, false).empty());
    CHECK(tapir::popup::deleteCapLabel(false, true, false, L"abc", 1, true).empty());
    CHECK(tapir::popup::deleteCapLabel(false, false, true, L"", 0, false).empty());
}

TEST_CASE("AB3 rank-1 caps yield as a group so Details flows to line 2 with Pin") {
    using tapir::popup::BarCapText;
    const std::array<BarCapText, 3> left{
        BarCapText{L"Del", L" Delete", 2},
        BarCapText{L"Ctrl+P", L" Pin", 1},
        BarCapText{L"Ctrl+D", L" Details", 1}};
    const std::array<float, 3> leftW{50.0f, 50.0f, 50.0f};
    const std::array<BarCapText, 1> right{BarCapText{L"Enter", L" Paste"}};
    const std::array<float, 1> rightW{100.0f};
    // AE6: at 300 wide the caps alone overflow (avail -30). The rank-1
    // GROUP yields together (Pin + Details), so neither is orphaned
    // split across lines — regardless of any status sentence.
    const BarLayoutDecision d = decideBarLayout(
        300.0f, false, 16.0f, left, leftW, right, rightW, 200.0f, 60.0f, true, 16.0f, 12.0f);
    CHECK_FALSE(d.leftShown[1]); // Pin
    CHECK_FALSE(d.leftShown[2]); // Details flows with it
    CHECK(d.leftShown[0]);       // Del (rank 2) stays
    CHECK(d.leftCapYielded);
    CHECK_FALSE(d.statusEllipsized);
}

TEST_CASE("AE3 estimator cap padding scales with the text factor (painter truth)") {
    const tapir::popup::BarCapText cap{L"Del", L" Delete", 0};
    // At 1.0: key 3*5.15+12, gap 6, label 6*5.35. AE3 supersedes AB9e's
    // fixed padding: the painter's 12/6 DIP padding now scales with the
    // text factor too, and the estimator mirrors it exactly.
    CHECK_EQ(tapir::popup::estimatedCapBlockDip(cap, 1.0f), doctest::Approx(65.55f));
    CHECK_EQ(tapir::popup::estimatedCapBlockDip(cap, 2.0f), doctest::Approx(131.1f));
    CHECK_EQ(tapir::popup::ellipsizedPrimaryMinWidthDip(L"Enter", 2.0f),
             doctest::Approx((5.0f * 5.15f * 2.0f + 24.0f) + 12.0f + 5.35f * 2.0f));
}

TEST_CASE("AB4 statusPromisesUndo accepts the undo-text-first tail end-anchored") {
    CHECK(tapir::popup::statusPromisesUndo(L"Deleted \"x\" (Ctrl+Z undo text first)"));
    CHECK(tapir::popup::statusPromisesUndo(L"Deleted 3 clipboard items (Ctrl+Z undo text first)"));
    CHECK(tapir::popup::statusPromisesUndo(L"Deleted \"x\" (Ctrl+Z to undo)"));
    CHECK_FALSE(tapir::popup::statusPromisesUndo(
        L"Copied \"notes (Ctrl+Z undo text first) draft\""));
    CHECK_FALSE(tapir::popup::statusPromisesUndo(L"Restored \"x\""));
}

TEST_CASE("AB7 details cap labels the close action while the pane is open") {
    CHECK_EQ(tapir::popup::detailsCapLabel(false), L" Details");
    CHECK_EQ(tapir::popup::detailsCapLabel(true), L" Close details");
}

TEST_CASE("AB7 keyboard pane scroll clamps to the measured maximum") {
    CHECK_EQ(tapir::popup::detailsKeyboardScrollDip(0.0f, 1000.0f, 1), doctest::Approx(240.0f));
    CHECK_EQ(tapir::popup::detailsKeyboardScrollDip(900.0f, 1000.0f, 1), doctest::Approx(1000.0f));
    CHECK_EQ(tapir::popup::detailsKeyboardScrollDip(100.0f, 1000.0f, -1), doctest::Approx(0.0f));
    CHECK_EQ(tapir::popup::detailsKeyboardScrollDip(500.0f, 1000.0f, -1), doctest::Approx(260.0f));
    CHECK_EQ(tapir::popup::detailsKeyboardScrollDip(500.0f, 0.0f, 1), doctest::Approx(0.0f));
}

TEST_CASE("AB8 widths and insets scale with the text factor at factor 1 unchanged") {
    CHECK_EQ(tapir::popup::searchTextColumnDip(1.0f), 52.0f);
    // AO20: the column is the scaled 52 DIP base alone (16 + box + 16):
    // the glyph box is already inside it, so it is not added again.
    CHECK_EQ(tapir::popup::searchTextColumnDip(2.0f), 104.0f);
    CHECK_EQ(tapir::popup::resultTileLeftDip(1.0f), 24.0f);
    CHECK_EQ(tapir::popup::resultTileLeftDip(2.0f), 48.0f);
    CHECK_EQ(tapir::popup::resultRowRightInsetDip(1.0f), 16.0f);
    CHECK_EQ(tapir::popup::resultRowRightInsetDip(2.0f), 32.0f);
    CHECK_EQ(tapir::popup::commandBarMarginDip(1.0f), 16.0f);
    CHECK_EQ(tapir::popup::commandBarMarginDip(2.0f), 32.0f);
    // Footer: below the threshold the two columns stack instead of crushing.
    CHECK_FALSE(tapir::popup::detailsFooterStacksColumns(0.0f));
    CHECK_FALSE(tapir::popup::detailsFooterStacksColumns(180.0f));
    CHECK(tapir::popup::detailsFooterStacksColumns(179.0f));
    CHECK(tapir::popup::detailsFooterStacksColumns(120.0f));
}

TEST_CASE("AY7 hairline rules snap to whole device pixels") {
    using tapir::popup::snapHairline;
    // 96 DPI (scale 1.0): the edge rounds to a whole DIP, one DIP thick.
    const auto at96 = snapHairline(10.4f, 1.0f);
    CHECK_EQ(at96.start, doctest::Approx(10.0f));
    CHECK_EQ(at96.thickness, doctest::Approx(1.0f));
    // 144 DPI (150%): a whole pixel is 2/3 DIP, so a rule covering whole
    // pixels is 4/3 DIP instead of straddling two at half intensity.
    const auto at144 = snapHairline(10.0f, 1.5f);
    CHECK_EQ(at144.start, doctest::Approx(10.0f));
    CHECK_EQ(at144.thickness, doctest::Approx(4.0f / 3.0f));
    const auto off144 = snapHairline(10.5f, 1.5f); // 15.75 px -> 16 px
    CHECK_EQ(off144.start, doctest::Approx(32.0f / 3.0f));
    // 192 DPI (200%): one DIP is already two whole pixels (14.6 px -> 15 px).
    const auto at192 = snapHairline(7.3f, 2.0f);
    CHECK_EQ(at192.start, doctest::Approx(7.5f));
    CHECK_EQ(at192.thickness, doctest::Approx(1.0f));
    // 120 DPI (125%): a whole pixel is thinner than a DIP.
    const auto at120 = snapHairline(5.2f, 1.25f); // 6.5 px -> 7 px
    CHECK_EQ(at120.start, doctest::Approx(5.6f));
    CHECK_EQ(at120.thickness, doctest::Approx(0.8f));
    // Degenerate scale degrades to the unsnapped 1 DIP rule.
    const auto degenerate = snapHairline(9.5f, 0.0f);
    CHECK_EQ(degenerate.start, doctest::Approx(9.5f));
    CHECK_EQ(degenerate.thickness, doctest::Approx(1.0f));
}

TEST_CASE("AB8 pin marker layout uses the scaled right inset") {
    const auto at1 = tapir::popup::pinMarkerLayout(680.0f, 100.0f, 1.0f);
    // titleRight = 680 - inset - markerWidth - 8 DIP title gap.
    CHECK_EQ(at1.titleRight, doctest::Approx(680.0f - 16.0f - 16.0f - 8.0f));
    const auto at2 = tapir::popup::pinMarkerLayout(680.0f, 100.0f, 2.0f);
    // AX5: the title gap scales with the factor too (16 DIP at 2x).
    CHECK_EQ(at2.titleRight, doctest::Approx(680.0f - 32.0f - 32.0f - 16.0f));
    CHECK_EQ(at2.width, doctest::Approx(32.0f));
}

TEST_CASE("AC5 measure boxes and header indent scale with the text factor") {
    CHECK_EQ(tapir::popup::pillMeasureBoxDip(1.0f), 120.0f);
    CHECK_EQ(tapir::popup::pillMeasureBoxDip(1.5f), 180.0f);
    CHECK_EQ(tapir::popup::pillMeasureBoxDip(2.0f), 240.0f);
    CHECK_EQ(tapir::popup::keycapMeasureBoxDip(1.0f), 160.0f);
    CHECK_EQ(tapir::popup::keycapMeasureBoxDip(2.0f), 320.0f);
    CHECK_EQ(tapir::popup::commandCapKeyMeasureDip(1.0f), 320.0f);
    CHECK_EQ(tapir::popup::commandCapKeyMeasureDip(2.0f), 640.0f);
    CHECK_EQ(tapir::popup::commandCapLabelMeasureDip(1.0f), 300.0f);
    CHECK_EQ(tapir::popup::commandCapLabelMeasureDip(2.0f), 600.0f);
    CHECK_EQ(tapir::popup::headerTextIndentDip(1.0f), 28.0f);
    CHECK_EQ(tapir::popup::headerTextIndentDip(2.0f), 56.0f);
}

TEST_CASE("AC6 wrapped line 2 order is fixed by yield rank across states") {
    using tapir::popup::BarCapText;
    // Builder order: Del(rank2), Pin(1), Undo(3), Complete(1), Confirm(0), Details(1).
    // AF5: Complete joins the rank-1 yield group.
    const std::array<BarCapText, 6> left{
        BarCapText{L"Del", L" Delete", 2},
        BarCapText{L"Ctrl+P", L" Pin", 1},
        BarCapText{L"Ctrl+Z", L" Undo", 3},
        BarCapText{L"Right", L" Complete", 1},
        BarCapText{L"Ctrl+Shift+Delete", L" Delete all", 0},
        BarCapText{L"Ctrl+D", L" Details", 1}};
    const std::array<float, 6> leftW{50.0f, 50.0f, 50.0f, 50.0f, 50.0f, 50.0f};
    const std::array<BarCapText, 1> right{BarCapText{L"Enter", L" Paste"}};
    const std::array<float, 1> rightW{100.0f};
    // AE6: homes are driven by WIDTH (caps-only overflow), never by the
    // status sentence. State A (500 wide): only the rank-1 group yields.
    const BarLayoutDecision a = decideBarLayout(
        500.0f, true, 16.0f, left, leftW, right, rightW, 200.0f, 60.0f, true, 16.0f, 12.0f);
    REQUIRE_EQ(a.line2Count, 3U);
    CHECK_EQ(a.line2Order[0], 1U); // Pin
    CHECK_EQ(a.line2Order[1], 3U); // Complete (same rank: builder order)
    CHECK_EQ(a.line2Order[2], 5U); // Details
    // State B (320 wide): rank 1, then Del yields (Undo still fits).
    const BarLayoutDecision b = decideBarLayout(
        320.0f, true, 16.0f, left, leftW, right, rightW, 400.0f, 60.0f, true, 16.0f, 12.0f);
    REQUIRE_EQ(b.line2Count, 4U);
    // Rank order, not builder order: Pin, Complete, Details, Del.
    CHECK_EQ(b.line2Order[0], 1U);
    CHECK_EQ(b.line2Order[1], 3U);
    CHECK_EQ(b.line2Order[2], 5U);
    CHECK_EQ(b.line2Order[3], 0U);
    // Cross-state stability: the rank-1 group keeps its relative order.
    CHECK(b.leftCapYielded);
    CHECK(b.leftShown[4]); // Confirm (rank 0) never yields
    CHECK(b.leftShown[2]); // Undo fits in this state
    CHECK_FALSE(b.leftShown[3]); // Complete yields with its rank-1 group
}

TEST_CASE("AC7/AF7 clipboard section label: Recent empty, Best match filtered") {
    CHECK_EQ(tapir::popup::clipboardSectionLabel(true), L"Recent");
    CHECK_EQ(tapir::popup::clipboardSectionLabel(false), L"Best match");
}

TEST_CASE("AC9a keyboard selection moves announce even offscreen") {
    CHECK(tapir::popup::selectionAnnouncementAllowed(true, false));
    CHECK(tapir::popup::selectionAnnouncementAllowed(true, true));
    CHECK(tapir::popup::selectionAnnouncementAllowed(false, true));
    CHECK_FALSE(tapir::popup::selectionAnnouncementAllowed(false, false));
    CHECK_EQ(tapir::popup::announcedRowName(L"bravo", false), L"bravo");
    CHECK_EQ(tapir::popup::announcedRowName(L"bravo", true), L"bravo (offscreen)");
}

TEST_CASE("AC9b search node name follows the current surface") {
    CHECK_EQ(tapir::popup::searchNodeName(false, false, true), L"Search apps");
    CHECK_EQ(tapir::popup::searchNodeName(false, false, false), L"Search clipboard");
    CHECK_EQ(tapir::popup::searchNodeName(true, false, true), L"Filter actions");
    CHECK_EQ(tapir::popup::searchNodeName(true, true, false), L"Filter help");
}

TEST_CASE("AC11 B(h) bar right reserve is a caller-scaled margin") {
    using tapir::popup::BarCapText;
    const std::array<BarCapText, 1> left{BarCapText{L"Del", L" Delete", 2}};
    const std::array<float, 1> leftW{62.0f};
    const std::array<BarCapText, 1> right{BarCapText{L"Enter", L" Paste"}};
    const std::array<float, 1> rightW{100.0f};
    // AE6: the reserve competes with the CAPS alone now (status owns
    // its line). A 16 DIP reserve fits (avail 462); a 640 DIP reserve
    // overflows caps-only (avail -162) and Del yields by rank.
    const BarLayoutDecision small = decideBarLayout(
        680.0f, false, 16.0f, left, leftW, right, rightW, 380.0f, 60.0f, true, 16.0f, 12.0f);
    CHECK(small.leftShown[0]);
    const BarLayoutDecision large = decideBarLayout(
        680.0f, false, 16.0f, left, leftW, right, rightW, 380.0f, 60.0f, true, 640.0f, 12.0f);
    CHECK_FALSE(large.leftShown[0]);
}

TEST_CASE("AH2 caps target the hovered visible row, keys always the selection") {
    using tapir::popup::capTargetIndex;
    using tapir::popup::keyTargetIndex;
    // Hover active (visible row 2 under scroll offset 10) binds caps/pane.
    CHECK_EQ(capTargetIndex(2, 10, 0, 20, false), 12);
    // No hover: keyboard selection targets.
    CHECK_EQ(capTargetIndex(-1, 10, 3, 20, false), 3);
    // Menu open: hover never binds (the menu targets the selection).
    CHECK_EQ(capTargetIndex(2, 10, 3, 20, true), 3);
    // Hover past the end falls back to a valid selection.
    CHECK_EQ(capTargetIndex(9, 15, 3, 20, false), 3);
    // No valid selection and no hover: none.
    CHECK_EQ(capTargetIndex(-1, 0, 0, 0, false), -1);
    CHECK_EQ(capTargetIndex(0, 0, 0, 0, false), -1);
    // AE1: a hovered row outside the visible window (stale after a
    // scroll/shrink) never binds — activation falls back to selection.
    CHECK_EQ(capTargetIndex(5, 10, 3, 20, false, 4), 3);
    CHECK_EQ(capTargetIndex(3, 10, 0, 20, false, 4), 13);
    // AH2: keys ignore the hover entirely.
    CHECK_EQ(keyTargetIndex(3, 20), 3);
    CHECK_EQ(keyTargetIndex(0, 0), -1);
    CHECK_EQ(keyTargetIndex(19, 20), 19);
    CHECK_EQ(keyTargetIndex(20, 20), -1);
}

TEST_CASE("AD2 forward delete no-ops only at caret end with collapsed selection") {
    using tapir::popup::deleteForwardWouldNoOp;
    CHECK(deleteForwardWouldNoOp(L"abc", 3, false));
    CHECK_FALSE(deleteForwardWouldNoOp(L"abc", 1, false)); // caret mid-text acts
    CHECK_FALSE(deleteForwardWouldNoOp(L"abc", 3, true));  // ranged selection acts
    CHECK_FALSE(deleteForwardWouldNoOp(L"", 0, false));    // empty field deletes entry
}

TEST_CASE("AD3 undo tail rebuild follows the next-undo truth table") {
    using tapir::popup::rebuildUndoStatusTail;
    // Text step consumed: text-first tail becomes the delete tail.
    CHECK_EQ(rebuildUndoStatusTail(L"Deleted \"x\" (Ctrl+Z undo text first)", false),
             L"Deleted \"x\" (Ctrl+Z to undo)");
    // A text step is (again) next: delete tail becomes text-first.
    CHECK_EQ(rebuildUndoStatusTail(L"Deleted 2 clipboard items (Ctrl+Z to undo)", true),
             L"Deleted 2 clipboard items (Ctrl+Z undo text first)");
    // Already-correct tail is unchanged; non-undo sentences pass through.
    CHECK_EQ(rebuildUndoStatusTail(L"Deleted \"x\" (Ctrl+Z to undo)", false),
             L"Deleted \"x\" (Ctrl+Z to undo)");
    CHECK_EQ(rebuildUndoStatusTail(L"Copied \"x\"", true), L"Copied \"x\"");
}

TEST_CASE("AD4 primary cap label is a scroll cue while the selection is offscreen") {
    using tapir::popup::primaryCapLabel;
    CHECK_EQ(primaryCapLabel(true, false), L" Scroll to entry");
    CHECK_EQ(primaryCapLabel(true, true), L" Scroll to entry");
    CHECK_EQ(primaryCapLabel(false, false), L" Paste");
    CHECK_EQ(primaryCapLabel(false, true), L" Open");
}

TEST_CASE("AD9 pane point target kind is the displayed row") {
    using tapir::popup::AtPointTarget;
    tapir::popup::AtPointBands pane;
    pane.xDip = 700.0f;
    pane.yDip = 200.0f;
    pane.listWidthDip = 680.0f;
    pane.paneWidthDip = 280.0f;
    pane.searchHeightDip = 62.0f;
    pane.detailsShown = true;
    pane.hasSelection = true;
    CHECK(tapir::popup::atPointTarget(pane) == AtPointTarget::PaneDisplayedRow);
    // No displayed entry (no selection/hover target): pane point is Other.
    pane.hasSelection = false;
    CHECK(tapir::popup::atPointTarget(pane) == tapir::popup::AtPointTarget::Other);
}

TEST_CASE("AD10 menu visible rows and height clamp are pure and bounded") {
    using tapir::popup::clampToWorkAreaDip;
    using tapir::popup::menuVisibleRowCount;
    CHECK_EQ(menuVisibleRowCount(360.0f, 36.0f, 16), 10U);
    CHECK_EQ(menuVisibleRowCount(360.0f, 36.0f, 5), 5U);
    CHECK_EQ(menuVisibleRowCount(10.0f, 36.0f, 16), 1U); // at least one row
    CHECK_EQ(menuVisibleRowCount(360.0f, 36.0f, 0), 0U);
    CHECK_EQ(menuVisibleRowCount(360.0f, 0.0f, 16), 16U); // degenerate row height
    CHECK_EQ(clampToWorkAreaDip(981, 720), 720);
    CHECK_EQ(clampToWorkAreaDip(500, 720), 500);
    CHECK_EQ(clampToWorkAreaDip(500, 0), 500); // 0 work area = unbounded
}

TEST_CASE("AE6 line-2 membership and order are stable across status presence") {
    using tapir::popup::BarCapText;
    // AE6 supersedes AD5's partial stabilization: membership itself is
    // status-independent (caps-only overflow by width), and the
    // relative line-2 order never changes with sentence length.
    const std::array<BarCapText, 6> left{
        BarCapText{L"Del", L" Delete", 2},
        BarCapText{L"Ctrl+P", L" Pin", 1},
        BarCapText{L"Ctrl+Z", L" Undo", 3},
        BarCapText{L"Right", L" Complete", 1},
        BarCapText{L"Ctrl+Shift+Delete", L" Delete all", 0},
        BarCapText{L"Ctrl+D", L" Details", 1}};
    const std::array<float, 6> leftW{50.0f, 50.0f, 50.0f, 50.0f, 50.0f, 50.0f};
    const std::array<BarCapText, 1> right{BarCapText{L"Enter", L" Paste"}};
    const std::array<float, 1> rightW{100.0f};
    const BarLayoutDecision shorty = decideBarLayout(
        500.0f, true, 16.0f, left, leftW, right, rightW, 200.0f, 60.0f, true, 16.0f, 12.0f);
    const BarLayoutDecision longy = decideBarLayout(
        320.0f, true, 16.0f, left, leftW, right, rightW, 400.0f, 60.0f, true, 16.0f, 12.0f);
    REQUIRE_EQ(shorty.line2Count, 3U);
    REQUIRE_EQ(longy.line2Count, 4U);
    // The heavier state's line 2 starts with the lighter state's whole
    // line 2, in the same order (Pin, Complete, Details, then Del).
    CHECK_EQ(longy.line2Order[0], shorty.line2Order[0]);
    CHECK_EQ(longy.line2Order[1], shorty.line2Order[1]);
    CHECK_EQ(longy.line2Order[2], shorty.line2Order[2]);
    CHECK_EQ(longy.line2Order[3], 0U); // Del
}

TEST_CASE("AD10 menu hit-test accounts for the scroll offset") {
    const float search = 62.0f;
    const float rowH = 36.0f;
    // Offset 5: the first drawn row is absolute row 5.
    CHECK_EQ(moreMenuRowAtPoint(30.0f, search + 14.0f, 680.0f, 16, search, rowH,
                                0.0f, 8.0f, 6.0f, 5),
             5);
    CHECK_EQ(moreMenuRowAtPoint(30.0f, search + 14.0f + rowH, 680.0f, 16, search, rowH,
                                0.0f, 8.0f, 6.0f, 5),
             6);
    // A point past the drawn window (offset + visible span we pass as
    // rowCount is the absolute count; the window caller bounds it) — here
    // offset beyond the count hits nothing.
    CHECK_EQ(moreMenuRowAtPoint(30.0f, search + 14.0f, 680.0f, 16, search, rowH,
                                0.0f, 8.0f, 6.0f, 16),
             -1);
}

TEST_CASE("AE10 menu hit-test is bounded to the painted slice") {
    const float search = 62.0f;
    const float rowH = 36.0f;
    // 16 rows total, viewport shows 4 starting at offset 5: drawn
    // absolute rows are 5..8. A point on the 5th viewport slot (which
    // would be undrawn absolute row 9) hits nothing, as does any point
    // below the painted slice.
    CHECK_EQ(moreMenuRowAtPoint(30.0f, search + 14.0f + 3 * rowH, 680.0f, 16,
                                search, rowH, 0.0f, 8.0f, 6.0f, 5, 4),
             8);
    CHECK_EQ(moreMenuRowAtPoint(30.0f, search + 14.0f + 4 * rowH, 680.0f, 16,
                                search, rowH, 0.0f, 8.0f, 6.0f, 5, 4),
             -1);
    CHECK_EQ(moreMenuRowAtPoint(30.0f, search + 14.0f + 10 * rowH, 680.0f, 16,
                                search, rowH, 0.0f, 8.0f, 6.0f, 5, 4),
             -1);
    // visibleCount 0 paints nothing.
    CHECK_EQ(moreMenuRowAtPoint(30.0f, search + 14.0f, 680.0f, 16, search, rowH,
                                0.0f, 8.0f, 6.0f, 0, 0),
             -1);
}

TEST_CASE("AE6 status presence never changes cap homes") {
    using tapir::popup::BarCapText;
    const std::array<BarCapText, 3> left{BarCapText{L"Del", L" Delete", 2},
                                         BarCapText{L"Ctrl+P", L" Pin", 1},
                                         BarCapText{L"Ctrl+Z", L" Undo", 3}};
    const std::array<float, 3> leftW{80.0f, 70.0f, 60.0f};
    const std::array<BarCapText, 2> right{BarCapText{L"Enter", L" Paste"},
                                          BarCapText{L"Ctrl+K", L" Actions"}};
    const std::array<float, 2> rightW{90.0f, 80.0f};
    // Same width, with vs without a status sentence: identical caps
    // placement; only barLines/statusOwnLine differ.
    const BarLayoutDecision noStatus = decideBarLayout(
        400.0f, false, 16.0f, left, leftW, right, rightW, 0.0f, 0.0f, false, 16.0f, 12.0f);
    const BarLayoutDecision withStatus = decideBarLayout(
        400.0f, false, 16.0f, left, leftW, right, rightW, 300.0f, 60.0f, true, 16.0f, 12.0f);
    for (std::size_t i = 0; i < 3; ++i) {
        CHECK_EQ(noStatus.leftShown[i], withStatus.leftShown[i]);
    }
    for (std::size_t i = 0; i < 2; ++i) {
        CHECK_EQ(noStatus.rightShown[i], withStatus.rightShown[i]);
    }
    CHECK_EQ(noStatus.line2Count, withStatus.line2Count);
    CHECK_FALSE(noStatus.statusOwnLine);
    CHECK_EQ(noStatus.barLines, 2); // caps overflow only
    CHECK(withStatus.statusOwnLine);
    CHECK_EQ(withStatus.barLines, 3); // status + caps overflow
}

TEST_CASE("AE10 menu selection viewport predicate gates scroll-first confirmation") {
    using tapir::popup::menuSelectionInViewport;
    CHECK(menuSelectionInViewport(5, 5, 4));
    CHECK(menuSelectionInViewport(8, 5, 4));
    CHECK_FALSE(menuSelectionInViewport(9, 5, 4));
    CHECK_FALSE(menuSelectionInViewport(4, 5, 4));
    CHECK_FALSE(menuSelectionInViewport(5, 5, 0));
}

// AN1 regression: buildCommandBar used to ask menuVisibleCountFor (which
// builds the bar) whether the menu highlight was offscreen, recursing
// without bound with the menu open. The offscreen/bar-lines decision now
// goes through these pure count-only helpers, which terminate by
// construction for every menu-open input (the live menu-open proof is the
// F1/Ctrl+K capture; this pins the estimator the bar label relies on).
TEST_CASE("AN1 menu offscreen from counts only, visible count from bar lines") {
    using tapir::popup::menuSelectionOffscreen;
    using tapir::popup::menuVisibleCountFromBarLines;
    // Menu closed / empty / no valid selection: never offscreen.
    CHECK_FALSE(menuSelectionOffscreen(false, 27, 20, 0, 4));
    CHECK_FALSE(menuSelectionOffscreen(true, 0, 0, 0, 4));
    CHECK_FALSE(menuSelectionOffscreen(true, 27, 27, 0, 4));
    // Menu open: inside the painted slice is onscreen, past it (or above
    // the scroll offset) is offscreen - the AM14 scroll-first cue.
    CHECK_FALSE(menuSelectionOffscreen(true, 27, 3, 0, 4));
    CHECK(menuSelectionOffscreen(true, 27, 20, 0, 4));
    CHECK(menuSelectionOffscreen(true, 27, 2, 5, 4));
    // Visible count from bar lines only (scale 1: fixed bands are
    // search 62 + top gap 8 + card padding 12 + bar 40/line).
    CHECK_EQ(menuVisibleCountFromBarLines(600.0f, 1.0f, false, 1.0f, 27), 13U);
    CHECK_EQ(menuVisibleCountFromBarLines(600.0f, 1.0f, true, 1.0f, 27), 12U);
    CHECK_EQ(menuVisibleCountFromBarLines(600.0f, 1.0f, false, 2.0f, 27), 12U);
    CHECK_EQ(menuVisibleCountFromBarLines(600.0f, 1.0f, false, 1.0f, 5), 5U);
    // No live work area: unbounded, every row fits.
    CHECK_EQ(menuVisibleCountFromBarLines(0.0f, 1.0f, false, 1.0f, 27), 27U);
    // Scaled text scales every band and the row height together.
    CHECK_EQ(menuVisibleCountFromBarLines(1200.0f, 2.0f, false, 1.0f, 27), 13U);
}

TEST_CASE("AE3 rows fitting the work area clamp the list like the menu viewport") {
    using tapir::popup::rowsFittingWorkArea;
    // Work 1000, fixed bands 200, rows of 100: 8 fit.
    CHECK_EQ(rowsFittingWorkArea(1000.0f, 200.0f, 100.0f, 20), 8U);
    // No live window (0) or degenerate row height: unbounded (wanted).
    CHECK_EQ(rowsFittingWorkArea(0.0f, 200.0f, 100.0f, 20), 20U);
    CHECK_EQ(rowsFittingWorkArea(1000.0f, 200.0f, 0.0f, 20), 20U);
    // Fixed bands eat the whole work area: still one row (empty state).
    CHECK_EQ(rowsFittingWorkArea(150.0f, 200.0f, 100.0f, 20), 1U);
    CHECK_EQ(rowsFittingWorkArea(1000.0f, 200.0f, 100.0f, 0), 0U);
    // Wanted below the fit: wanted wins.
    CHECK_EQ(rowsFittingWorkArea(1000.0f, 200.0f, 100.0f, 3), 3U);
}

TEST_CASE("AF1 acting-on-hovered is true only for a hovered non-selected row") {
    using tapir::popup::actingOnHoveredRow;
    // Hovered visible row != keyboard selection (menu closed): acting.
    CHECK(actingOnHoveredRow(2, 0, 0, false, 8));
    CHECK(actingOnHoveredRow(1, 10, 0, false, 8)); // scrolled window
    CHECK_FALSE(actingOnHoveredRow(0, 0, 0, false, 8)); // hover == selection
    CHECK_FALSE(actingOnHoveredRow(-1, 0, 3, false, 8)); // no hover
    CHECK_FALSE(actingOnHoveredRow(2, 0, 0, true, 8)); // menu open: no bind
    // D3: a stale hover outside the visible window no longer claims the
    // caps act on it (same revalidation as capTargetIndex).
    CHECK_FALSE(actingOnHoveredRow(9, 0, 0, false, 8));
}

TEST_CASE("AF2 delete cap is dimmed exactly where forward delete no-ops") {
    using tapir::popup::deleteCapDimmed;
    // Caret end, collapsed, non-empty query: dimmed (visible).
    CHECK(deleteCapDimmed(false, false, false, L"abc", 3, false));
    // Active delete-text cases are not dimmed.
    CHECK_FALSE(deleteCapDimmed(false, false, false, L"abc", 1, false));
    CHECK_FALSE(deleteCapDimmed(false, false, false, L"abc", 3, true));
    // Entry delete from empty field is not dimmed.
    CHECK_FALSE(deleteCapDimmed(false, false, false, L"", 0, false));
    // Hidden contexts (Apps/menu/empty) are never dimmed-visible.
    CHECK_FALSE(deleteCapDimmed(true, false, false, L"abc", 3, false));
    CHECK_FALSE(deleteCapDimmed(false, true, false, L"abc", 3, false));
    CHECK_FALSE(deleteCapDimmed(false, false, true, L"abc", 3, false));
}

TEST_CASE("AF4 status persistence: failures and undo promises survive edits") {
    using tapir::popup::StatusPersistence;
    using tapir::popup::statusPersistence;
    // Failure class (✕ prefix, AE9): persists.
    CHECK(statusPersistence(L"\u2715 Could not paste: clipboard locked \u2014 close its app, retry") ==
          StatusPersistence::PersistOnEdit);
    // AG8g: a pure context notice (unavailable here / nothing to act on)
    // clears on an unrelated edit - only failures with a remedy and
    // undo promises outlive the edit.
    CHECK(statusPersistence(L"\u2715 Nothing to undo here \u2014 Ctrl+Z undoes text") ==
          StatusPersistence::ClearOnEdit);
    CHECK(statusPersistence(L"\u2715 Ctrl+P is unavailable in Apps") ==
          StatusPersistence::ClearOnEdit);
    CHECK(statusPersistence(L"\u2715 No action matches the filter") ==
          StatusPersistence::ClearOnEdit);
    CHECK(statusPersistence(L"\u2715 Copy too large to save \u2014 copy something smaller") ==
          StatusPersistence::PersistOnEdit);
    // Undo-promising sentences (both tails): persist.
    CHECK(statusPersistence(L"Deleted \"x\" (Ctrl+Z to undo)") ==
          StatusPersistence::PersistOnEdit);
    CHECK(statusPersistence(L"Deleted 3 clipboard items (Ctrl+Z undo text first)") ==
          StatusPersistence::PersistOnEdit);
    // Pending-on-show capture notice (AD8, plain text): failure class.
    CHECK(statusPersistence(L"New copy \u2014 the deletion can no longer be undone") ==
          StatusPersistence::PersistOnEdit);
    // Plain confirmations/notices/prompts: clear on a query edit.
    CHECK(statusPersistence(L"Copied \"abc\"") == StatusPersistence::ClearOnEdit);
    CHECK(statusPersistence(L"Pinned \"abc\"") == StatusPersistence::ClearOnEdit);
    CHECK(statusPersistence(L"Restored clipboard item") == StatusPersistence::ClearOnEdit);
    CHECK(statusPersistence(L"Nothing after the cursor") == StatusPersistence::ClearOnEdit);
    CHECK(statusPersistence(L"Press again to delete 3 unpinned items") ==
          StatusPersistence::ClearOnEdit);
    CHECK(statusPersistence(L"Scrolled to \"abc\" \u2014 Enter again to paste") ==
          StatusPersistence::ClearOnEdit);
    CHECK(statusPersistence(L"Clipboard is empty") == StatusPersistence::ClearOnEdit);
    CHECK(statusPersistence(L"") == StatusPersistence::ClearOnEdit);
}

TEST_CASE("AF11(iii) engaged-empty paste blocked only with a selection") {
    using tapir::popup::emptyPasteWouldDestroySelection;
    CHECK(emptyPasteWouldDestroySelection(true));
    CHECK_FALSE(emptyPasteWouldDestroySelection(false));
}
