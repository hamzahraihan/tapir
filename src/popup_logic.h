#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace tapir::input {
class TextBuffer;
}

namespace tapir::popup {

enum class EnterAction { None, Launch, Paste, CopyOnly };

enum class MoreAction {
  Open, RunAsAdmin, OpenFileLocation, CopyPath,
  Paste, CopyOnly, TogglePin, DeleteItem,
  ClearAllUnpinned, ToggleDetails,
  // AL8: opens the Settings window (the tray Settings command's surface,
  // reachable from the popup keyboard-only via Ctrl+K).
  Settings,
  // AB1: opens the help list (the menu surface itself, entries = chord
  // explanations); HelpText rows are those explanations (non-actionable:
  // Enter/click just closes the menu).
  Help, HelpText,
  // AG8e: a non-selectable group caption inside the help list ("Keyboard",
  // "Mouse", ...). Drawn as a section-style row; arrows/paging/hover/click
  // skip it, and filtering never matches it.
  HelpHeader
};

struct MoreItem {
  MoreAction action;
  std::wstring_view label;
};

// AM3: production capacity of the More-menu item buffers
// (AppState::moreItems, the painter's menu rows). Must fit the largest
// list ever filtered into them: the unfiltered help list (27 items:
// 22 explanations + 5 group captions, helpItems()). At 24 the last
// three help rows (Settings route, Offscreen caption, Enter-offscreen
// line) were silently dropped by filterHelpItems' output cap.
inline constexpr std::size_t kMaxMoreActions = 32;

// Apps launched through an AppsFolder AUMID (packaged and UWP apps) have no
// file path and cannot be elevated by ShellExecuteEx, so their menu collapses
// to Open: an action that can only fail is not offered. Clipboard mode ignores
// the flag. With no valid selection (`hasSelection` false) every
// row-dependent action is withheld — only context actions that do not act
// on a row remain (clipboard: clear-all and details toggle; apps: none).
std::span<const MoreItem> moreActions(bool appsMode, bool packagedApp,
                                         bool hasSelection) noexcept;
std::size_t filterMoreActions(bool appsMode, bool packagedApp, bool hasSelection,
                              std::wstring_view query,
                              std::span<MoreItem> out) noexcept;

// AB1: the help list shown in the More menu after activating Help -
// entries are the core chord/mode explanations, filterable like actions.
// AG8e: grouped under HelpHeader captions (Modes/Keyboard/Editing/Mouse/
// Offscreen); the captions are skipped by selection and filtering.
std::span<const MoreItem> helpItems() noexcept;
std::size_t filterHelpItems(std::wstring_view query,
                            std::span<MoreItem> out) noexcept;
// AG8e: whether a menu row can take the highlight. HelpHeader captions
// cannot - every selection path (keys, paging, hover, click, opening the
// list) resolves through this predicate and menuStepIndex below.
bool menuRowSelectable(const MoreItem& item) noexcept;
// AG8e: `from + delta` clamped into [0, count) and then walked past any
// HelpHeader caption in the direction of travel (falling back to the
// nearest selectable row at the other end when the walk runs out).
int menuStepIndex(std::span<const MoreItem> items, int from, int delta) noexcept;

// AG6: how long a first app-index build may run before the empty state
// stops saying `Loading apps...` and admits the load may have failed
// (15 s: a cold AppsFolder enumeration is seconds, not minutes).
inline constexpr std::int64_t kAppsSlowLoadMs = 15'000;
// AG6: the Apps empty-state sentence, from index state instead of the
// query alone. A build in flight past the threshold admits a failure even
// when an empty cached snapshot already marks the index ready (AH
// verifier: ready is not enough); within it, or not ready at all ->
// building; ready with no build in flight and empty -> `No apps found`
// (never `try fewer letters` for a query that is empty or an index that
// has nothing to match); only a ready, non-empty index with a non-empty
// query that matched nothing blames the query. `buildAgeMs` < 0 means
// unknown (treat as building). The threshold is strict: exactly 15 s
// still loads, the flip happens past it.
std::wstring_view appsEmptyLabel(bool indexReady, std::size_t appCount,
                                 bool hasQuery,
                                 std::int64_t buildAgeMs) noexcept;

EnterAction enterAction(bool appsMode, bool shift) noexcept;
// Bar-cap and menu labels that name the pin toggle's resulting action, so
// the state is visible before acting: the cap flips Pin/Unpin with the
// selected entry, and the menu item names what it will do. (Filtering
// still matches the static "Pin / Unpin" label, so both spellings find it.)
std::wstring_view pinCapLabel(bool pinned) noexcept;
std::wstring_view pinMenuLabel(bool pinned) noexcept;
// Menu PageUp/PageDown target: `current + delta` clamped into the item
// range (0 when there are no items), mirroring list paging.
int pageClampedIndex(int current, int delta, std::size_t count) noexcept;
// AF11(viii)/AJ6: bounds text appended to a result ROW's accessibility
// subtitle only: at most 160 characters kept, plus a single ellipsis
// when longer, so a 1 MB entry cannot flood a row announcement. The
// details pane's document node (AE2) carries the FULL uncapped entry
// text separately — this cap does not apply there.
std::wstring cappedFullText(std::wstring_view text);
// True when the selection sits inside the scrolled viewport
// [scrollOffset, scrollOffset+visibleCount) — the guard for raising
// selection announcements (an absolute index compared against the window
// size alone would silence every selection past page 1).
bool selectionAnnounceable(std::size_t selected, std::size_t scrollOffset,
                           std::size_t visibleCount) noexcept;
// AC9a: whether a selection-changed raise may fire. Keyboard-driven
// moves always announce (even with the row offscreen, where the spoken
// name carries the "(offscreen)" marker via announcedRowName); every
// other raise (wheel-view scrolls, re-ranks) stays gated on the row
// being in the viewport, so view churn never spams announcements.
bool selectionAnnouncementAllowed(bool keyboardDriven, bool announceable) noexcept;
// AC9a: the row name as announced for the selected row; appends the
// "(offscreen)" marker (the same marker the primary cap label carries)
// when the selected row sits outside the viewport.
std::wstring announcedRowName(std::wstring_view name, bool selectedOffscreen);
// AC9b: the Search (Edit) node's name follows the current surface: the
// filter names while the More menu is open (help variant while the help
// list shows), else the mode's search name.
std::wstring_view searchNodeName(bool menuOpen, bool helpOpen, bool appsMode) noexcept;
// AC7/AF7: the clipboard section header label. `Recent` only for the
// empty query (launch-time order really is recency); a filtered list is
// in fuzzy-score order, so it carries the same truthful `Best match`
// header the Apps filtered list uses (never a false `Recent`).
std::wstring_view clipboardSectionLabel(bool queryEmpty) noexcept;
// Single source for menu naming-band presence: the band is drawn (and the
// window sized, and hit-testing offset) exactly when the menu is open and
// has a valid selection to name.
bool menuNamesItem(bool menuOpen, bool hasSelection) noexcept;
// Absolute entry index for the details pane, or -1 when there is no valid
// selection in range. Viewport-independent: a wheel-scrolled-offscreen
// selection still resolves (mirrors targetPinned's absolute resolution).
int detailsEntryIndex(std::size_t selected, std::size_t totalCount) noexcept;
// AH2: the one CAP-target resolution shared by the details pane and every
// entry-acting cap (Del/Pin/Details/primary/Shift+Enter labels and clicks):
// while the mouse hovers a visible row (menu closed) that row is the target;
// otherwise the keyboard selection is. Returns -1 when neither resolves in
// range. A hovered row is visible by construction, so the AD4 scroll-first
// funnel activates it directly.
int capTargetIndex(int hoveredRow, std::size_t scrollOffset,
                   std::size_t selected, std::size_t totalCount,
                   bool menuOpen,
                   // AE1: visible-row bound for revalidation — a
                   // hovered row at/past it is stale (scrolled or
                   // shrunk away) and never binds. Default unbounded.
                   std::size_t visibleRows =
                       static_cast<std::size_t>(-1)) noexcept;
// AH2: the KEY target (Enter, Shift+Enter, Delete, Ctrl+P, Ctrl+D) is always
// the keyboard selection; hover never re-binds a key. -1 when out of range.
int keyTargetIndex(std::size_t selected, std::size_t totalCount) noexcept;
// AD2: forward-delete would change nothing (non-empty query, collapsed
// selection, caret at the end) — the handler explains instead of no-oping.
bool deleteForwardWouldNoOp(std::wstring_view query, std::size_t caret,
                            bool hasSelection) noexcept;
// AD3: a delete-confirmation sentence rebuilt with the tail naming the
// NEXT Ctrl+Z step now (text-first while a text step remains, else the
// delete tail); a sentence carrying neither tail passes through unchanged.
std::wstring rebuildUndoStatusTail(std::wstring_view status, bool textUndoNext);
// AD4: primary cap label while the selection is offscreen is the scroll
// cue (" Scroll to entry", key Enter); onscreen it is the mode verb.
std::wstring_view primaryCapLabel(bool selectionOffscreen, bool appsMode) noexcept;
// True when an edit changed the query text — status sentences clear on
// query-changing edits (typing, Backspace/Delete repairs), not on
// navigation keys that leave the text alone.
bool queryChangedByEdit(std::wstring_view before, std::wstring_view now) noexcept;
// Visible-row position of the selection for the slide animation, or -1
// when it sits above the window (guards the size_t subtraction underflow).
int slideVisibleRow(std::size_t selected, std::size_t scrollOffset) noexcept;
// AO13: whether the selection slide animates this move at all. Only an
// adjacent-row move stays visible for the whole slide (the pill is clipped
// to the selected row's band); a multi-row jump snaps.
bool selectionSlideAdjacent(std::size_t fromRow, std::size_t toRow) noexcept;
// Row/bar heights at a text-scale factor (bases 62/48/40 DIP, rounded;
// identical to the bases at factor 1.0). Window sizing uses these so the
// popup geometry follows the scaled text tiers.
float searchRowHeightDip(float textScale) noexcept;
float resultRowHeightDip(float textScale) noexcept;
float commandBarHeightDip(float textScale) noexcept;
// Remaining fixed bands that must follow the same factor (bases in DIP,
// identical at factor 1.0): section header, menu row, menu gaps (top gap,
// row padding, card padding), keycap, mode pill, pin glyph, empty label,
// search/funnel glyph boxes, header text offset and the pin marker width.
float sectionHeaderHeightDip(float textScale) noexcept;
float menuRowHeightDip(float textScale) noexcept;
// AQ6: the help list wraps its explanations, so its rows are two action
// rows tall (72 DIP base); menuRowPitchDip picks the pitch the painter,
// hit-testing and the viewport math must all share.
float helpMenuRowHeightDip(float textScale) noexcept;
float menuRowPitchDip(bool help, float textScale) noexcept;
// AS1: one menu row's band height. A help group caption is structure, not a
// two-line explanation: it takes the compact section-header pitch, while
// explanation rows keep the two-line help pitch. Action menus are unchanged
// (they have no caption rows and their action pitch is untouched).
float menuRowBandDip(bool help, bool header, float textScale) noexcept;
// AS1: total band height of `count` rows starting at absolute row `first`.
// headerFlags[i] is row i's caption flag; missing entries read as false.
float menuRowsHeightDip(std::span<const bool> headerFlags, bool help,
                        float textScale, std::size_t first,
                        std::size_t count) noexcept;
// AS1: how many rows from `first` fit in `availableDip` at their own mixed
// heights (at least one when rows exist, all when unbounded/degenerate).
std::size_t menuVisibleMixedRowCount(float availableDip, float textScale,
                                     bool help,
                                     std::span<const bool> headerFlags,
                                     std::size_t first,
                                     std::size_t totalRows) noexcept;
float menuTopGapDip(float textScale) noexcept;
float menuRowPaddingDip(float textScale) noexcept;
float menuCardPaddingDip(float textScale) noexcept;
float keycapHeightDip(float textScale) noexcept;
float pillHeightDip(float textScale) noexcept;
float pinGlyphHeightDip(float textScale) noexcept;
float emptyLabelHeightDip(float textScale) noexcept;
// AV6: caret and IME composition underline thickness (bases 1 and 2 DIP):
// they follow the text tiers like the glyphs, rounded to whole DIP and
// floored at 1, so a 2x query keeps a proportional caret, not a hairline.
float textStrokeDip(float baseDip, float textScale) noexcept;
// Glyph boxes/offsets that scale with the text tier (bases 20/20/6 DIP,
// identical at factor 1.0): the search-row glyph box, the command-bar
// funnel box and the section-header text offset (W10).
float searchGlyphBoxDip(float textScale) noexcept;
float funnelGlyphBoxDip(float textScale) noexcept;
// Funnel advance past its glyph box (base 24 DIP, X8): tracks the scaled
// glyph box so the spelled-out "filter" word never overprints the glyph
// at textScale > 1. Renderer, wrap estimator and bar builder share it.
float funnelAdvanceDip(float textScale) noexcept;
float headerTextOffsetDip(float textScale) noexcept;
// Details-pane footer bands (bases: thirds row 24, stacked block 44, box
// 18) and the result-row icon tile (base 32), scaled by the same factor.
float detailsFooterBandDip(bool stacked, float textScale) noexcept;
float detailsFooterBoxDip(float textScale) noexcept;
// AS4: the details pane's fixed chrome below the search band (top pad,
// label band, label gap, footer band when present, bottom pad) and the
// minimum text viewport it may ask the window for (six body lines). The
// popup lets the pane set a floor so a short result list cannot squeeze it
// into chrome with two lines of text.
float detailsPaneChromeDip(bool hasFooter, float textScale) noexcept;
float detailsPaneMinTextHeightDip(float textScale) noexcept;
float iconTileSizeDip(float textScale) noexcept;
// AX1: square pixel edge the shell icon is extracted at for the icon tile:
// the 32 DIP base times the text factor and the monitor DPI, rounded. The
// icon cache keys on this size, so a text-size or DPI change re-extracts
// instead of stretching the old bitmap into the scaled tile.
unsigned iconPixelSize(float textScale, unsigned dpi) noexcept;
// Clear-all arm-and-confirm: the second invocation executes only while
// still armed with the identical unpinned count (the caller disarms on
// any status-clearing event; a changed count re-arms instead).
bool clearAllConfirmed(bool armed, std::size_t armedUnpinnedCount,
                       std::size_t currentUnpinnedCount) noexcept;
// X1/Y7.12: a status sentence promises undo only when it ENDS with the
// " (Ctrl+Z to undo)" tail (the deleted-entry / cleared-unpinned forms
// append it last). A quoted preview merely mentioning the literal tail
// mid-string ("Copied \"notes (Ctrl+Z to undo) draft\"") is not a promise.
bool statusPromisesUndo(std::wstring_view status) noexcept;
// AS2: split a teaching hint at its LAST " · " separator. The tail is the
// final hint (kept whole when the row narrows), the head everything before
// the separator (fitted with the ellipsis). No separator: head is the whole
// text and the tail is empty.
struct HintSegments {
    std::wstring_view head;
    std::wstring_view tail;
};
HintSegments lastHintSegment(std::wstring_view text) noexcept;
// AS5: whether the text contains a right-to-left script character. The title
// painter keeps such text in ONE layout instead of splitting it into
// repositioned left-to-right segments.
bool textHasRtl(std::wstring_view text) noexcept;
// What a clipboard capture (which invalidates the undo snapshot) must do
// to a live status sentence/arm: clear a now-false undo promise, re-arm
// the clear-all prompt at the fresh count, disarm it at zero, else keep.
enum class CaptureStatusAction { Keep, ClearStatus, RearmClearAll, DisarmClearAll };
CaptureStatusAction captureStatusAction(bool armed, std::size_t armedUnpinnedCount,
                                        std::size_t currentUnpinnedCount,
                                        std::wstring_view status,
                                        bool hasUndoSnapshot) noexcept;
// Confirm-cap visibility for the arm-and-confirm prompt (W3): the cap is
// part of the command bar, so it shows exactly while armed and the bar is
// drawn (Clipboard mode, More menu closed). The caller wires the cap's
// click to the same confirm handler as the keyboard chord.
bool clearAllConfirmCapShown(bool armed, bool appsMode, bool moreMenuOpen) noexcept;
// Menu naming-band label for a selected row: "For <name>", trimmed, with
// a plain fallback when the name/preview is empty or whitespace-only (so
// the band never renders as a bare "For ").
std::wstring forSelectedItemLabel(std::wstring_view nameOrPreview);
// Root accessibility description: a present status sentence wins; in the
// empty state the painted empty label is the description, so assistive
// tech announces it instead of silence.
std::wstring accessibleRootDescription(std::wstring_view status,
                                       std::wstring_view emptyLabel,
                                       bool showEmptyState);
// X4/Z1: the Search HelpText fold appends the status sentence
// (single-space joined) so pull-model UIA/MSAA clients can read it
// there too. The Root description keeps carrying it as well
// (intentional duplication for pull clients). setStatus/clearStatus
// raise UIA property-changed for both (Search HelpText, Root
// description-as-HelpText since accDescription has no UIA mapping);
// whether AT announces those raises unprompted remains probe-contingent
// (NVDA/Narrator) per ui-spec §4.5.
std::wstring withStatusSentence(std::wstring_view helpText,
                                std::wstring_view status);
// Menu-open announcement for assistive tech: names the target item (when
// the menu names one) and how many actions are offered.
std::wstring menuTargetAnnouncement(std::wstring_view itemName,
                                    std::size_t actionCount);
// Per-mode query retention across Tab/pill switches: the outgoing mode's
// live query is stored and the incoming mode's retained query becomes
// live (caret lands at the end, as `TextBuffer::assign` leaves it).
struct ModeQueryBuffers {
    std::wstring apps;
    std::wstring clipboard;
};
void retainingModeSwitch(ModeQueryBuffers& buffers, bool toApps,
                         std::wstring& liveQuery);
// Apps-row subtitle in plain words, shown only when the app differs from
// the common desktop case: packaged (Store) apps say so, and Start Menu
// shortcuts (no AUMID) keep their source label; every other app shows no
// subtitle. `packaged` is the AUMID-contains-'!' test, as elsewhere.
std::wstring_view appKindLabel(bool packaged, bool hasAumid,
                               std::wstring_view shortLabel) noexcept;
bool hasVisibleQuery(std::wstring_view query) noexcept;
bool listVisible(bool compact, bool appsMode, std::wstring_view query) noexcept;
bool needsEmptyState(bool visible, std::size_t rowCount) noexcept;
// Gates result-row hit-testing while the More menu or compact-collapsed list is not showing rows.
bool resultRowHitTestAllowed(bool moreMenuOpen, bool listVisible) noexcept;
// Number of result rows the accessibility tree should expose for the current view.
std::size_t accessibleRowCount(bool listVisible, bool moreMenuOpen,
                               std::size_t resultCount) noexcept;
// True when a result index falls inside the scroll window that is drawn on screen.
bool resultRowInViewport(std::size_t resultIndex, std::size_t scrollOffset,
                         std::size_t visibleRows) noexcept;
// True when the selected row has been wheel-scrolled out of the window
// (selection independence is deliberate; callers cue it instead of acting).
bool selectionOffscreen(std::size_t selected, std::size_t scrollOffset,
                        std::size_t visibleRows, std::size_t totalRows) noexcept;
// Undo-cap visibility: shown exactly while a deletion snapshot exists
// (the two-line wrap, not suppression, now makes the room for it).
bool showUndoHint(bool hasSnapshot) noexcept;
// Z4: what Ctrl+Z means at the key site. A text-undo step in the active
// edit buffer (query, or the menu filter while the menu is open) wins in
// every context; otherwise Clipboard restores the deletion, while Apps
// and the open menu report unavailable (their sentences say Ctrl+Z
// undoes text here). `hasTextUndo` is the active buffer's hasUndo().
enum class CtrlZAction { TextUndo, UndoDelete, UnavailableApps, UnavailableMenu };
CtrlZAction ctrlZAction(bool menuOpen, bool appsMode, bool hasTextUndo) noexcept;
// AA3: the Ctrl+Z cap label names the NEXT undo step Ctrl+Z will take
// (precedence unchanged): " Undo text" while the active buffer holds a
// text-undo step, else " Undo delete" — shown only while a deletion
// snapshot lives, in Clipboard mode with the menu closed; empty
// otherwise. `hasTextUndo` is the active buffer's hasUndo().
std::wstring_view undoCapLabel(bool menuOpen, bool appsMode, bool hasTextUndo,
                               bool hasDeleteSnapshot) noexcept;
// AA2: what plain Delete does. Text context (non-empty query or a
// selection in the active field) always forward-deletes text, in both
// modes and in the menu filter; only an empty field with a collapsed
// caret deletes the selected Clipboard entry. Ctrl+Shift+Delete keeps
// its clear-all meaning in Clipboard mode with the menu closed.
enum class DeleteKeyAction { TextForwardDelete, DeleteEntry, ClearAllUnpinned };
bool fieldHasDeleteTextContext(std::wstring_view query,
                               bool hasSelection) noexcept;
// AB2/AC1/AF2: the Del cap label names what plain Delete will do NOW
// (AA2 keyboard semantics unchanged — label only): " Delete text" when a
// forward delete would act (a ranged selection, or the caret before the
// end of the query) AND at the caret end with a collapsed selection —
// there the cap stays VISIBLE but dimmed (deleteCapDimmed), so the cue
// never vanishes where pressing Del explains "Nothing after the
// cursor"; " Delete" for the entry from an empty field. Empty only in
// Apps mode, while the menu is open, and in the empty state — the
// builder shows the cap exactly when this is non-empty, so the label,
// the spoken hint and the Z2 signature all carry it, and the cap-click
// handler branches on this same label for exact parity (a dimmed click
// runs the same no-op explanation as the Del key).
std::wstring_view deleteCapLabel(bool appsMode, bool menuOpen, bool emptyState,
                                 std::wstring_view query, std::size_t caret,
                                 bool hasSelection) noexcept;
// AF2: true exactly where the Delete-text cap is visible-but-dimmed:
// Clipboard mode, menu closed, non-empty state, non-empty query, caret
// at the end, collapsed selection (forward delete would no-op). The
// painter draws it dimmed; spoken hints never present it as actionable.
bool deleteCapDimmed(bool appsMode, bool menuOpen, bool emptyState,
                     std::wstring_view query, std::size_t caret,
                     bool hasSelection) noexcept;
// AF1: while the mouse hovers a visible row (menu closed) that row is
// the action target, but it is "acting on hovered" only when it differs
// from the keyboard selection — when they agree the caps act on the
// selection the user already sees highlighted, so no marker is owed.
bool actingOnHoveredRow(int hoveredRow, std::size_t scrollOffset,
                        std::size_t selected, bool menuOpen,
                        std::size_t visibleRows) noexcept;
// AL3 (user decision, superseding AH5's drawn-suffix removal): cap label
// with the explicit acting-on-hovered marker appended (" Paste
// (hovered)"); unchanged when not acting on hovered or empty. The suffix
// is part of the DRAWN label (caps keep the AH2 split: caps target the
// hovered entry, keys the selection), so it flows builder -> painter ->
// spoken hints, and the Z2 signature covers it through the label text
// itself (the acting-hovered flag stays signature input too).
std::wstring hoveredCapLabel(std::wstring_view label, bool actingOnHovered);
// AL3: whether a (possibly suffixed) Del cap label names the ENTRY action
// (" Delete" / " Delete (hovered)") rather than forward text deletion
// (" Delete text", with or without the suffix shape).
bool deleteCapIsEntryLabel(std::wstring_view label) noexcept;
// AF11(iii): a present-but-empty clipboard text would destroy the
// field's selected text if replaced in — blocked as a no-op with a
// plain notice instead (a collapsed caret replace("") is already a
// no-op in TextBuffer, so only a live selection is at risk).
bool emptyPasteWouldDestroySelection(bool hasSelection) noexcept;
// AF4: whether a status sentence survives a query-changing edit.
// Failure class (✕-prefixed, AE9), undo-promising sentences (both
// Ctrl+Z tails), and the capture-invalidated pending notice persist
// until the next action attempt/Esc/dismiss replaces or clears them;
// plain confirmations, prompts and no-op notices clear on edit. The
// capture path itself (X1) still replaces a dead undo promise at once.
enum class StatusPersistence { ClearOnEdit, PersistOnEdit };
StatusPersistence statusPersistence(std::wstring_view status) noexcept;
// AH8/AH13: what one Esc press means, in priority order. The query is never
// destroyed by the first press: the menu closes, a live status sentence is
// dismissed, a recalled query (re-shown after an Esc hide) is cleared as the
// explicit second intent, and only otherwise does the popup hide.
enum class EscAction { CloseMenu, DismissStatus, ClearRecalledQuery, Hide };
EscAction escAction(bool menuOpen, bool statusLive, bool recalledQuery) noexcept;
// AH8/AI6: whether a retained query is being recalled (re-shown selected
// after an Esc hide) - the shared predicate of the Esc ladder and the cap.
bool escRecallActive(bool armed, std::wstring_view query,
                     std::wstring_view recallQuery) noexcept;
// AI6: the Esc cap names the action the press will actually take
// (" Close menu" / " Dismiss" / " Clear query" / " Hide") instead of a
// generic " Close" that lies three times out of four.
std::wstring_view escCapLabel(bool menuOpen, bool statusLive,
                              bool recalledQuery) noexcept;
// AI10: in-popup first-run teaching. The compact cold-open placeholder
// cycles these while the first-run marker is absent, so onboarding does
// not depend on a tray balloon the shell may suppress.
inline constexpr int kFirstRunTipCount = 3;
std::wstring_view firstRunTip(int step) noexcept;
// AB7: the Details cap names its toggle from the pane state: " Details"
// while closed, " Close" while open (kind/click/chord unchanged).
std::wstring_view detailsCapLabel(bool paneOpen) noexcept;
DeleteKeyAction deleteKeyAction(bool appsMode, bool menuOpen, bool ctrlShift,
                                bool hasTextContext) noexcept;
// AA4: the selection sits inside the scrolled viewport
// [scrollOffset, scrollOffset+visibleRows) (and a list exists).
bool selectionInWindow(std::size_t selected, std::size_t scrollOffset,
                       std::size_t visibleRows, std::size_t totalRows) noexcept;
// AA4: a keyboard Enter / primary-cap activation on an offscreen
// selection scrolls it into view first instead of activating.
bool enterShouldScrollSelectionIntoView(std::size_t selected,
                                        std::size_t scrollOffset,
                                        std::size_t visibleRows,
                                        std::size_t totalRows) noexcept;
// AA5b: derive the capture-follow key only when none is pending — a
// key from an earlier hidden capture stays valid (full entry text),
// while results[] indices go stale after the first hidden Push.
bool captureFollowKeyNeedsDerivation(bool alreadyPending, bool hadSelection,
                                     std::wstring_view selectedKey) noexcept;
// AA7.8: clamp `offset` into [0, text.size()] and snap it back off a
// surrogate-pair split (never between a high and a low surrogate).
std::size_t snapToCodePointBoundary(std::wstring_view text,
                                    std::size_t offset) noexcept;
// AO11: the companion extension - the offset just past the code point at
// `offset` (clamped to the end), so a snapped match index can cover its
// whole surrogate pair.
std::size_t nextCodePointBoundary(std::wstring_view text,
                                  std::size_t offset) noexcept;

// AQ1/AQ2: the horizontal caret window for an over-long query - the smallest
// start index in [0, caretAt] whose [start, caretAt) suffix fits `budgetDip`
// under the caller's measured `widthOf(from, count)`, snapped back to a code
// point boundary (the search runs in code units). Pure: the caller supplies
// the DWrite measurements, so the window logic is unit-tested without a
// device, and the budget the caller passes already reserves the leading
// ellipsis the painter draws when the window scrolls.
template <typename WidthOf>
std::size_t caretWindowStart(std::wstring_view text, std::size_t caretAt,
                             float budgetDip, WidthOf&& widthOf) {
    if (caretAt > text.size()) caretAt = text.size();
    std::size_t lo = 0;
    std::size_t hi = caretAt;
    while (lo < hi) {
        const std::size_t mid = lo + (hi - lo) / 2;
        if (widthOf(mid, caretAt - mid) <= budgetDip) {
            hi = mid;
        } else {
            lo = mid + 1;
        }
    }
    return snapToCodePointBoundary(text, lo);
}

// One command-bar cap block's texts for the wrap estimator below.
// `yieldRank` mirrors the renderer's measured precedence net: when the
// CAPS alone overflow their line, left caps yield by rank - Pin/Details/
// Complete first as a group (rank 1, AF5), then Del (rank 2), then Undo
// (rank 3). Right caps use the same field: the primary is rank 0 and never
// yields, Help yields first (1, it is documentation), then Shift+Enter (2),
// then Actions (3) - so a secondary cap can never outlive the primary's
// verb at the width floor (AW3). A status sentence never triggers a yield
// (AE6: it owns its own line below the caps).
struct BarCapText {
    std::wstring_view key;
    std::wstring_view label;
    int yieldRank = 0;
};
// Whether the command bar needs a second CAPS line at `listWidthDip`:
// AE6 — caps only. The estimated total of margins, funnel extent and
// cap blocks (per-char estimates for the 11pt key/label tiers, scaled
// by `textScale`) exceeds the list width — after the precedence yields
// in decideBarLayout. The status sentence never enters this estimate
// (identical verdict with or without one; its own line below the caps
// is added by the builder's barLines, not by wrapping). Y2
// wrap-on-yield: when ANY left cap yields so the caps fit, the bar
// wraps so the yielded caps flow to caps line 2 instead of vanishing
// unwrapped (Z2's measured feedback decides the drawn height).
// This is an
// assembly-time ESTIMATE: the per-char constants are DirectWrite averages
// for the Segoe UI formats and assume those metrics (a configured
// theme.font can differ). desiredHeightDip shares this estimate via
// buildCommandBar (plus the status line from barLines); the renderer
// re-decides with measured widths at draw time, and Z2 feeds that
// measured verdict back into the window height (one bounded
// redraw/reposition when the verdicts disagree — see barLayoutNeedsWrap),
// so a custom theme.font is covered by construction.
bool commandBarWraps(float listWidthDip, float textScale, bool funnelShown,
                     bool funnelLabelShown,
                     std::span<const BarCapText> leftCaps,
                     std::span<const BarCapText> rightCaps,
                     std::wstring_view status) noexcept;
// Safety margin subtracted from the list width in the wrap estimate
// (base 10 DIP at textScale 1, scaled by the factor so the margin tracks
// the same error band as the per-char estimates it guards, W13).
float wrapSafetyMarginDip(float textScale) noexcept;

// The single bar-layout decision shared by the wrap estimator, the
// renderer and the spoken bar hints: given measured (or estimated) block
// widths, decide which caps show on caps line 1, how the status
// sentence is allocated, and whether the primary cap must ellipsize.
// AE6 stable cap homes: caps compete ONLY with the caps — the status
// sentence never enters the caps fit; when present it owns its own
// line below the caps lines (statusOwnLine, counted in barLines), so
// no cap changes line or home because a sentence appeared. Yield
// order mirrors the renderer precedence: Pin/Details/Complete (rank 1
// group, AF5 — contextual/non-destructive caps yield before the
// destructive Del and the undo cap), Del (2), Undo (3), then —
// unwrapped only — right caps by their own yield ranks (Help, then
// Shift+Enter, then Actions; the primary never yields). The primary is
// never hidden: when the caps alone still
// overflow after every yield, it ellipsizes. The status allocation is
// its wanted width clamped to the bar width on its own line (the
// renderer middle-shortens it there, remedy tail kept — W1/X3).
// Allocations are never negative. In wrapped mode right caps stay
// anchored on caps line 1 and caps not shown there flow to caps line
// 2 instead of vanishing. Widths are block widths excluding
// inter-cap gaps; `leadingWidthDip` covers margins + funnel.
inline constexpr std::size_t kMaxBarCaps = 8;
struct BarLayoutDecision {
    std::array<bool, kMaxBarCaps> leftShown{};
    std::size_t leftCount = 0;
    std::array<bool, kMaxBarCaps> rightShown{};
    std::size_t rightCount = 0;
    bool primaryEllipsized = false;
    bool statusEllipsized = false;
    // Y2: any left cap yielded off line 1 in this decision. The wrap
    // estimator wraps on it (wrap-on-yield) so yielded caps reach line 2.
    bool leftCapYielded = false;
    float statusAllocatedDip = 0.0f;
    // AC6: the yielded left caps in their stabilized line-2 order —
    // indices into the caller's left-caps span, sorted by yield rank
    // (then builder order), never by state. A cap kind therefore lands
    // at the same relative line-2 position in every wrapped state; only
    // which caps yielded (the yield itself) varies. Line 1 keeps builder
    // order. Rank-0 caps never yield, so they never appear here.
    std::array<std::size_t, kMaxBarCaps> line2Order{};
    std::size_t line2Count = 0;
    // AE6: the status sentence owns its line below the caps lines
    // whenever present; caps placement never depends on it.
    bool statusOwnLine = false;
    // AE6: total bar lines = (statusOwnLine ? 1 : 0) + caps lines
    // (2 when a cap flows to line 2, else 1 - AO9: an ellipsized primary
    // stays on one caps line).
    int barLines = 1;
};
BarLayoutDecision decideBarLayout(float listWidthDip, bool wrapped,
                                  float leadingWidthDip,
                                  std::span<const BarCapText> leftCaps,
                                  std::span<const float> leftWidthsDip,
                                  std::span<const BarCapText> rightCaps,
                                  std::span<const float> rightWidthsDip,
                                  float statusWidthDip, float statusFloorDip,
                                  bool hasStatus,
                                  // AC11 B(h): the right reserve (base 16 DIP
                                  // at factor 1.0) is a REQUIRED argument —
                                  // there is deliberately no default, so no
                                  // caller can silently reserve a fixed
                                  // 16 DIP at a scaled text factor. Every
                                  // production caller passes the scaled
                                  // commandBarMarginDip (commandBarWraps in
                                  // popup_logic.cpp, the bar builder in
                                  // window.cpp, the painter in render.cpp);
                                  // the factor-1.0 unit tests pass 16.0f.
                                  float rightReserveDip,
                                  // AW8: the inter-cap gap (base 12 DIP,
                                  // commandCapGapDip at the caller's factor).
                                  // Required for the same reason as the right
                                  // reserve: a fixed 12 at a scaled factor
                                  // under-budgets the caps line.
                                  float capGapDip) noexcept;
// Z2: whether a (measured or estimated) decision needs the second caps
// line: any left cap yielded off caps line 1 or a right cap is hidden.
// AO9: an ellipsized primary does NOT count - it shrinks on line 1 and
// never flows to line 2. A too-wide status sentence never wraps anything
// (AE6: it owns its line below the caps and middle-shortens there). The
// painter records this verdict from its measured decision; the window
// compares it with the height verdict.
bool barLayoutNeedsWrap(const BarLayoutDecision& decision) noexcept;
// Z2: height verdict (estimated, sizes the window) vs drawn verdict
// (measured by the painter) disagree — the bounded feedback case.
bool wrapVerdictMismatch(bool heightWrapped, bool drawnWrapped) noexcept;
// Per-character width estimates (DIP at textScale 1) shared by the wrap
// estimator and callers that need the same estimates to feed
// decideBarLayout.
float estimatedCapBlockDip(const BarCapText& cap, float textScale) noexcept;
float estimatedStatusWidthDip(std::wstring_view status, float textScale) noexcept;
// Tail-aware status floor estimate (W1/X3): floor prefix (first word, ✕
// prefix for failures, or through the count for the arm prompt) plus the
// remedy tail, at the status per-char estimate. The estimator form of
// statusFloorText's length.
float estimatedStatusFloorDip(std::wstring_view status, float textScale) noexcept;
// X11: length of the longest prefix of `text` within `fitChars` that ends
// at a word boundary (last space/tab in the fitted run, excluded), or
// `fitChars` itself when no boundary exists there (single long word).
// Lets status-head ellipsization avoid a mid-word stub where possible.
std::size_t wordBoundaryPrefixLength(std::wstring_view text,
                                     std::size_t fitChars) noexcept;
// The status sentence's floor prefix: "✕ " + first word for failure-marked
// sentences, the first word otherwise — except the clear-all arm prompt,
// whose floor runs through the count token (X3), so the count is
// protected before the remedy-less prompt clips. The renderer measures
// this prefix with the real status format for its failure-color sniff;
// the floor allocation itself is the tail-aware sum (see statusFloorText).
std::wstring_view statusFloorPrefix(std::wstring_view status) noexcept;
// The status sentence's remedy tail: the trailing parenthetical
// (" (Ctrl+Z to undo)") when present, else the em-dash prescription
// (" — try again") when present, else empty. The tail never overlaps
// the floor prefix.
std::wstring_view statusRemedyTail(std::wstring_view status) noexcept;
// The full floor text: floor prefix + remedy tail, joined (the middle —
// the quoted preview or the cause — is what gives). Measured-floor
// callers measure this one string; the estimator is its per-char form.
std::wstring statusFloorText(std::wstring_view status);
// Allocation clamped into [0, available]: the draw-side companion of the
// decision's non-negative guarantee, so extreme-narrow gaps emit an
// empty (never negative-width, never bare-overflow) draw (W9).
float clampedAllocationDip(float wantedDip, float availableDip) noexcept;
// Minimum width of an ellipsized primary cap: keycap (estimated key
// width + padding) + gap + one ellipsis character. Below this the
// renderer draws the keycap alone rather than the full label (W9).
float ellipsizedPrimaryMinWidthDip(std::wstring_view key, float textScale) noexcept;
// One mode pill's hit rect (DIPs, search-row band) and the mode it selects
// (0 = Apps, 1 = Clipboard).
struct ModePillHit {
    float left = 0.0f;
    float width = 0.0f;
    int mode = -1;
};
// Mode whose pill contains the point, or -1. Points outside the pill band
// (top/height) hit nothing.
int modePillAt(float xDip, float yDip, float pillTopDip, float pillHeightDip,
               std::span<const ModePillHit> pills) noexcept;
// AP11: a hit target at least `minTargetDip` square, centered on a drawn
// rect. The drawn rect stays as painted; only the tested area grows, so a
// small icon button stays visually small but is comfortably clickable.
struct HitRect {
    float left = 0.0f;
    float top = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
};
HitRect expandedHitRect(float left, float top, float width, float height,
                        float minTargetDip) noexcept;
// AU2: left edge of the More menu filter's clear button. It hugs the painted
// text's right edge (one gap), but never crosses into the slot group's
// reserved space, so it cannot paint over the menu's Actions pill even though
// its width stays reserved in the yield chain. The drawn box is the tested
// rect.
float filterClearLeftDip(float textRightDip, float slotLeftDip,
                         float clearWidthDip, float gapDip) noexcept;
// Proportional list scroll thumb within a track of `trackHeightDip`: shown
// only when rows overflow (`visibleRows < totalRows`), sized by the visible
// fraction (minimum 8 DIP, as on the details pane) and placed by the clamped
// scroll offset. Offsets/heights are relative to the track top.
struct ScrollThumbGeometry {
    bool show = false;
    float offsetDip = 0.0f;
    float heightDip = 0.0f;
    // AP6: affine drag coefficients of the mapping this geometry came from
    // (row units per DIP of thumb travel, plus the row-space bias at the
    // track top). Zero on the plain row-only mapping.
    float rowsPerDip = 0.0f;
    float rowBiasDip = 0.0f;
};
ScrollThumbGeometry listScrollThumb(std::size_t totalRows, std::size_t visibleRows,
                                    std::size_t scrollOffset,
                                    float trackHeightDip) noexcept;
// AP6: content layout for the list scroll thumb. Header bands occupy track
// space too, so the thumb is sized and placed against the CONTENT the track
// represents - rows plus headers - instead of treating the whole band as
// rows (which made the thumb too long and drifted it once a header showed).
// Counts are the headers in the whole list, above the window's first row and
// inside it; heights are the scaled band heights in DIP.
struct ThumbContentLayout {
    float rowHeightDip = 0.0f;
    float headerHeightDip = 0.0f;
    std::size_t headersTotal = 0;
    std::size_t headersBefore = 0;
    std::size_t headersVisible = 0;
};
// AP6: content-aware twin of listScrollThumb (same contract, header bands
// counted as content). A layout with rowHeightDip 1 and no headers is
// exactly listScrollThumb.
ScrollThumbGeometry listScrollThumbInContent(
    std::size_t totalRows, std::size_t visibleRows, std::size_t scrollOffset,
    float trackHeightDip, const ThumbContentLayout& content) noexcept;
// AS1: thumb geometry for a viewport of mixed-height rows given DIP heights:
// the whole content, the visible slice and the content above the viewport
// top. Only height/offset are meaningful (the menu thumb is not draggable).
ScrollThumbGeometry scrollThumbForBands(float totalContentDip,
                                        float visibleContentDip,
                                        float offsetContentDip,
                                        float trackHeightDip) noexcept;
// AH15: inverse of listScrollThumb for a thumb drag - the first visible row
// for a thumb top at `thumbTopDip` (relative to the track top), clamped to
// the valid range. Returns 0 when there is no overflow or no track.
std::size_t scrollOffsetForThumbTop(std::size_t totalRows, std::size_t visibleRows,
                                    float thumbTopDip, float trackHeightDip) noexcept;
// AP6: linear form of the drag inverse - the content mapping above is affine
// in the thumb top (`dragRowsPerDip` row units per DIP of travel, plus the
// row-space bias of the track top), so a drag needs only those two stored
// coefficients instead of the full header layout.
std::size_t scrollOffsetForThumbLinear(std::size_t totalRows,
                                       std::size_t visibleRows,
                                       float thumbTopDip, float rowsPerDip,
                                       float rowBiasDip) noexcept;
// Wheel-scroll offset after `notches`: clamped to the valid range only.
// The selection is not consulted — the view scrolls independently of it.
std::size_t wheelScrollOffset(std::size_t totalRows, std::size_t visibleRows,
                              std::size_t scrollOffset, int notches) noexcept;
// Keyboard-path offset: range-clamped, then adjusted just enough to keep
// `selected` inside the visible window.
std::size_t ensureSelectionVisible(std::size_t selected, std::size_t scrollOffset,
                                   std::size_t visibleRows,
                                   std::size_t totalRows) noexcept;
// `headerHeightDip` is the item-naming header band at the top of the menu
// card (0 when the menu names no item); points inside it hit no action row.
// `topGapDip`/`rowPaddingDip` are the menuTopGapDip/menuRowPaddingDip
// scaled bands (defaults = factor-1.0 bases) so hit-testing tracks the
// scaled draw at textScale > 1.
int moreMenuRowAtPoint(float xDip, float yDip, float listWidthDip, std::size_t rowCount,
                       float searchHeightDip, float menuRowHeightDip,
                       float headerHeightDip = 0.0f, float topGapDip = 8.0f,
                       float rowPaddingDip = 6.0f,
                       std::size_t scrollOffset = 0,
                       // AE10: rows actually painted in the viewport
                       // (menuVisibleCountFor). Points below the painted
                       // slice hit nothing, exactly like the AT rects;
                       // the default (unbounded) keeps older callers.
                       std::size_t visibleCount =
                           static_cast<std::size_t>(-1),
                       // AS1: per-row caption flags; a caption row is
                       // shorter than the explanation pitch, so hit bands
                       // must walk the same mixed heights the painter does.
                       // captionRowHeightDip is the caption's band
                       // (sectionHeaderHeightDip at this text factor; 0
                       // keeps the explanation pitch for older callers).
                       std::span<const bool> headerFlags = {},
                       float captionRowHeightDip = 0.0f,
                       // AY5: the card's side margin from the popup edge -
                       // the same scaled commandBarMarginDip the painter
                       // draws with (default = the 16 DIP factor-1.0 base).
                       float sideMarginDip = 16.0f) noexcept;
// AD10: how many menu rows fit in `availableDip` of row band (floor,
// at least 1 when rows exist, never more than the total). A degenerate
// row height returns the total (no viewport constraint).
std::size_t menuVisibleRowCount(float availableDip, float rowHeightDip,
                                std::size_t totalRows) noexcept;
// AD10: window height clamped to the monitor work area (<= 0 work area
// means unbounded — no live geometry supplied).
int clampToWorkAreaDip(int desiredDip, int workAreaDip) noexcept;
// AE3: rows fitting the work area after the fixed bands (see the
// definition; the list twin of menuVisibleRowCount).
std::size_t rowsFittingWorkArea(float workAreaDip, float fixedDip,
                                float rowHeightDip,
                                std::size_t wanted) noexcept;
// AE10: menu selection inside the painted viewport slice.
bool menuSelectionInViewport(std::size_t selected, std::size_t scrollOffset,
                             std::size_t visibleCount) noexcept;
// AN1: how many menu rows fit once the fixed bands (search row, top gap,
// naming header, card padding) and the command bar at `barLines` lines
// are reserved in the work area - computed from heights/counts ONLY.
// This is the estimator both menuVisibleCountFor (window.cpp, with the
// built bar's line count) and buildCommandBar's own offscreen cue (with an
// estimated line count) share; neither needs the other, so the pair can
// no longer recurse into each other (the AN1 hang). `workDip` <= 0 means
// unbounded (every row fits), matching menuVisibleCountFor's no-window
// fallback.
std::size_t menuVisibleCountFromBarLines(float workDip, float textScale,
                                         bool namesItem, float barLines,
                                         std::size_t totalRows,
                                         bool help = false,
                                         std::span<const bool> headerFlags = {},
                                         std::size_t firstRow = 0) noexcept;
// AN1/AM14: the menu highlight is offscreen for the bar's scroll cue -
// menu open, a valid selection, and that selection outside the painted
// slice. Pure counts only, so the bar builder can decide its primary
// label (" Scroll to entry" vs the action name) without asking the
// bar-building visible-count path (the unbounded AN1 cycle).
bool menuSelectionOffscreen(bool menuOpen, std::size_t totalRows,
                            std::size_t selected, std::size_t scrollOffset,
                            std::size_t visibleCount) noexcept;
// Length of the leading run of rows that were launched before. Empty-query
// ranking puts launched apps first, so the Frequent group - ranked by launch
// count, not by any timestamp - is always a prefix of the rows in display order.
std::size_t frequentRowCount(std::span<const std::uint32_t> launchCounts) noexcept;
// Y3: leading launched run over the ABSOLUTE result list (from index 0),
// independent of scroll. Callers pass launch counts for every result, never
// a scrolled window slice, so the Frequent/All-apps boundary (an absolute
// firstRow) does not shift by the scroll offset.
std::size_t countLeadingLaunched(
    std::span<const std::uint32_t> absoluteLaunchCounts) noexcept;
// Y7.10: selection position after a clipboard capture re-ranks the list:
// follow the previously selected entry (by its clipboard entry index) to
// its new result position when still present, else the top (0). No prior
// selection (hadSelection false) also yields the top.
std::size_t selectionFollowingCapture(
    std::span<const std::size_t> resultEntryIndices, bool hadSelection,
    std::size_t previousEntryIndex) noexcept;
// Z6: selection position after a capture re-ranks, resolved by a STABLE
// entry key captured BEFORE the Push (the selected entry's full text —
// Push dedupes by text, so text is unique among entries and survives
// insert/move-to-front and filetime refresh, unlike a positional index).
// `resultKeys` are the post-rank entry texts in result order. Falls back
// to the top (0) with no prior selection, an empty key, or no match.
std::size_t selectionFollowingEntryKey(
    std::span<const std::wstring_view> resultKeys, bool hadSelection,
    std::wstring_view previousKey) noexcept;
// Y5: stored details-pane scroll offset clamped to the measured maximum
// (and to 0 below), so wheel-up responds immediately after overscroll.
float clampedDetailsScrollDip(float wantedDip, float maxDip) noexcept;
// AL13: the DISPLAYED details scroll snapped down to a whole line (the
// pane never rests mid-glyph), except flush at the maximum so the last
// line can sit at the bottom edge. Degenerate line height/maximum
// degrade to the plain clamp.
float snappedDetailsScrollDip(float scrollDip, float lineHeightDip,
                              float maxDip) noexcept;
// AJ9: inverse of the details-pane thumb geometry for a drag - the scroll
// offset (DIP) for a thumb top at `thumbTopDip` (track-relative), clamped to
// [0, maxScrollDip]. 0 when the thumb fills the track or the inputs are
// degenerate.
float detailsScrollForThumbTop(float thumbTopDip, float trackHeightDip,
                               float thumbHeightDip, float maxScrollDip) noexcept;
// AB7: Ctrl+PageUp/PageDown pane scroll step (5 wheel notches of 48 DIP)
// and the clamped keyboard scroll against the measured maximum (Y5).
float detailsKeyboardScrollStepDip() noexcept;
float detailsKeyboardScrollDip(float currentDip, float maxDip, int direction) noexcept;
// AB8: widths/insets that scale with the text factor (bases 52/24/16/16
// DIP, identical at factor 1.0; AO20: the search text column is the scaled
// 52 DIP base, which already contains the glyph box and both 16 DIP gaps).
float searchTextColumnDip(float textScale) noexcept;
float resultTileLeftDip(float textScale) noexcept;
float resultRowRightInsetDip(float textScale) noexcept;
float commandBarMarginDip(float textScale) noexcept;
// AY7: an axis-aligned hairline snapped to whole device pixels. Layout is in
// DIPs while the target scales by dpi/96, so at 150% a 1 DIP rule straddles
// two device pixels at half intensity and blurs. `start` is the snapped
// leading edge and `thickness` a whole-pixel width (at least one pixel), both
// in DIP. dpiScale is dpi/96 (1.0 at 96 DPI); a non-positive value degrades to
// the unsnapped 1 DIP rule.
struct SnappedHairlineDip {
    float start;
    float thickness;
};
SnappedHairlineDip snapHairline(float edgeDip, float dpiScale) noexcept;
// AC5: fixed measure boxes and the section-header text indent, scaled by
// the text factor (bases 120/160/320/300/28 DIP, identical at factor 1.0)
// so a saturated box can never starve the painter's measure at 1.5x-2x
// text the way the fixed constants did (pill, keycap, command-cap key and
// label boxes; the header indent tracks the scaled tile column).
float pillMeasureBoxDip(float textScale) noexcept;
float keycapMeasureBoxDip(float textScale) noexcept;
float commandCapKeyMeasureDip(float textScale) noexcept;
float commandCapLabelMeasureDip(float textScale) noexcept;
float headerTextIndentDip(float textScale) noexcept;
// AB8 footer guard: below 180 DIP of content width the stacked footer's
// two columns (45/55%) would crush, so they stack instead (see render).
bool detailsFooterStacksColumns(float contentWidthDip) noexcept;
// Y7.5: true when the text carries no visible character (empty or only
// space/tab/CR/LF) — the details pane's "(empty)" condition, shared so
// counts/labels agree for whitespace-only entries.
bool isWhitespaceOnlyText(std::wstring_view text) noexcept;
// AT6: the details footer's character count, singular at one ("1 char",
// "2 chars", "0 chars") - the count itself is code points (AG8c).
std::wstring charCountLabel(std::size_t count);
// Y4: shared AT point-mapping bands for the MSAA and UIA point queries.
// Search band (inside the list width) -> Search; a details-pane point
// with a valid selection (menu closed) -> the selected row, whether or
// not that row is in the viewport (the pane shows it by design);
// outside the window (either edge) or an empty-state non-search point
// (the empty label sits in the Results rect) -> Root; anything else ->
// Other (the caller resolves rows/menu items/containers, and
// in-window points such as the command bar still land on Root, W6).
enum class AtPointTarget {
    Root,
    Search,
    PaneDisplayedRow,
    // AD9: the pane shows the DISPLAYED entry (hovered row while
    // hovering, else the selection); PaneSelectedRow is kept as an
    // alias of the displayed-row value for the older Y4 callers/tests.
    PaneSelectedRow = PaneDisplayedRow,
    Other
};
struct AtPointBands {
    float xDip = 0.0f;
    float yDip = 0.0f;
    float listWidthDip = 0.0f;
    float paneWidthDip = 0.0f;
    float searchHeightDip = 0.0f;
    bool detailsShown = false;
    bool hasSelection = false;
    bool emptyState = false;
    bool menuOpen = false;
    // Z8.4/K4: window bottom in DIP; points at or below it map to Root
    // (both APIs) instead of the pane/search bands. 0 = unbounded (the
    // pre-Z8.4 behaviour, kept for callers without live geometry).
    float windowHeightDip = 0.0f;
};
AtPointTarget atPointTarget(const AtPointBands& bands) noexcept;
// Maps a point inside the result list to the row under it. Section headers are
// drawn inline above each section's first row, so they shift every later row
// down. headerRows holds the row index of each header in ascending order.
int resultRowAtY(float yDip, std::size_t rowCount,
                 std::span<const std::size_t> headerRows, float searchHeightDip,
                 float headerHeightDip, float rowHeightDip) noexcept;
// Scroll-aware section-header planning (W4+Z8.6): section first-rows are
// absolute result indices; a header is reserved/drawn exactly when its
// section intersects the drawn window
// [scrollOffset, scrollOffset+visibleCount) — including the section that
// contains the first visible row when scrolled mid-section, whose header
// pins above that row (rebased 0) so visible rows are never unlabelled.
// All four consumers (height reservation, draw skip, hit-test rebase,
// UIA Results rect) must use these so a scrolled-off section's header
// reserves nothing anywhere. The empty state passes an empty section
// list (no header above the empty label).
std::size_t visibleSectionHeaderCount(std::span<const std::size_t> firstRows,
                                      std::size_t scrollOffset,
                                      std::size_t visibleCount) noexcept;
// The in-view headers rebased onto the visible window (firstRow -
// scrollOffset), in order, written to `outRebased` (truncated to its
// size); returns the count written. This is the hit-test header list.
std::size_t visibleSectionHeaderRows(std::span<const std::size_t> firstRows,
                                     std::size_t scrollOffset,
                                     std::size_t visibleCount,
                                     std::span<std::size_t> outRebased) noexcept;
// In-view headers at or above visible row `visibleIndex` (already
// rebased: resultIndex - scrollOffset) — the offset term of a row rect.
std::size_t sectionHeadersAboveRow(std::span<const std::size_t> firstRows,
                                   std::size_t scrollOffset,
                                   std::size_t visibleIndex) noexcept;
std::wstring_view ghostSuffix(std::wstring_view title, std::wstring_view query) noexcept;
// True while a ghost completion is actually drawn in the search row: a
// non-empty suffix over a non-empty query, a collapsed selection, and the
// caret at the end of the query. Mirrors the renderer's draw condition so
// callers can key transient hints on the ghost being on screen.
bool ghostVisible(std::wstring_view ghost, std::wstring_view query, std::size_t caret,
                  bool selectionCollapsed) noexcept;
bool tryAcceptGhost(input::TextBuffer& text, std::wstring_view completion) noexcept;

// First letter of an app name for the icon fallback tile: leading whitespace is
// skipped, the letter is upper-cased, and an empty name falls back to '?'.
wchar_t letterTileInitial(std::wstring_view name) noexcept;

// Gap kept between a title and a same-baseline timestamp (W2). Base value:
// consumers scale it with the text factor like every neighbouring measure.
inline constexpr float kTimestampTitleGapDip = 8.0f;
// Title width after reserving a timestamp that rides the title baseline
// (single-line clipboard rows): the title gives up the stamp width plus
// the gap, clamped at the 1 DIP minimum the renderer enforces. When the
// timestamp rides the subtitle line instead, the title is untouched.
float titleWidthReservingTimestampDip(float baseTitleWidthDip,
                                      float timestampWidthDip,
                                      bool timestampOnTitleLine,
                                      float textScale = 1.0f) noexcept;
// AR9: the timestamp's drawn column on a result row, in DIP. The stamp is a
// guest on the title/subtitle line: its width is capped so the text column
// keeps the same 32 DIP x textScale minimal run the pin marker guarantees
// (plus the text-scaled kTimestampTitleGapDip), and it never starts left of
// the text column. A zero width means the row is too narrow to show the stamp
// at all.
struct TimestampColumn {
    float xDip = 0.0f;
    float widthDip = 0.0f;
};
TimestampColumn timestampColumnLayout(float titleLeftDip, float stampRightDip,
                                      float stampWidthDip, float textScale) noexcept;
// Pin marker width at a text-scale factor (base 16 DIP, identical at
// factor 1.0): the marker box tracks the pin glyph's font size
// (16 x factor) instead of staying fixed while the glyph scales (W10).
float pinMarkerWidthDip(float textScale) noexcept;

// Pin marker slot on a clipboard result row, in DIP. The marker shares the
// timestamp's right inset, so the row's right edge stays free of any type label
// (ADR-0001), and `titleRight` is the furthest the title may run before it
// would collide with the marker. A zero `width` means the row is too narrow to
// show the marker without crowding the title. `textScale` scales the
// marker width (see pinMarkerWidthDip); the default keeps factor 1.0.
struct PinMarker {
    float left = 0.0f;
    float width = 0.0f;
    float titleRight = 0.0f;
};

// Right inset shared by every trailing value on a result row: the clipboard
// timestamp and the pin marker both stop here.
inline constexpr float kResultRowRightInsetDip = 16.0f;

PinMarker pinMarkerLayout(float listWidthDip, float titleLeftDip,
                          float textScale = 1.0f) noexcept;

// AW1: left edge of the pin marker when it shares the title line with the
// timestamp (it sits one title gap left of the stamp, AU13), or 0 when that
// would leave the title less than the same 32 DIP x textScale minimal run
// the stamp and the pin each keep alone. The pin is the marker, not content:
// it drops rather than crushing the title below its floor.
float pinLeftBesideStampDip(float stampLeftDip, float markerWidthDip,
                            float titleLeftDip, float textScale) noexcept;

// AW8: inter-control gaps that must follow the text factor like the pills,
// keycaps and insets they sit between (rounded to whole DIP like every other
// scaled band; identical to the bases at factor 1.0). controlGapDip is the
// search row's 8 DIP gap (clear box / pills / Tab hint, and the funnel
// glyph-to-word gap); commandCapGapDip is the command bar's 12 DIP cap gap
// shared by the wrap decision, the bar builder and the painter.
float controlGapDip(float textScale) noexcept;
float commandCapGapDip(float textScale) noexcept;
int interpolateHeight(int fromDip, int toDip, float progress) noexcept;
bool motionAllowed(bool configAnimations, bool clientAreaAnimations) noexcept;

}  // namespace tapir::popup
