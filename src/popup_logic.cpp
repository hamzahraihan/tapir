#include "popup_logic.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cwctype>

#include "fuzzy.h"
#include "input.h"
#include "status_format.h"

namespace tapir::popup {

std::span<const MoreItem> moreActions(bool appsMode, bool packagedApp,
                                         bool hasSelection) noexcept {
  // AB1: Help is last in every list (context action, always offered —
  // including the apps no-selection list, which is Help alone).
  static constexpr MoreItem kApps[]{
      {MoreAction::Open, L"Open"},
      {MoreAction::RunAsAdmin, L"Run as administrator"},
      {MoreAction::OpenFileLocation, L"Open file location"},
      {MoreAction::CopyPath, L"Copy path"},
      {MoreAction::Settings, L"Settings"},
      {MoreAction::Help, L"Help"},
  };
  // Packaged apps are started from their AUMID; there is no executable to
  // elevate and no path to reveal or copy.
  static constexpr MoreItem kPackagedApps[]{
      {MoreAction::Open, L"Open"},
      {MoreAction::Settings, L"Settings"},
      {MoreAction::Help, L"Help"},
  };
  static constexpr MoreItem kClipboard[]{
      {MoreAction::Paste, L"Paste"},
      {MoreAction::CopyOnly, L"Copy only"},
      {MoreAction::TogglePin, L"Pin / Unpin"},
      {MoreAction::DeleteItem, L"Delete"},
      {MoreAction::ClearAllUnpinned, L"Delete all unpinned"},
      {MoreAction::ToggleDetails, L"Toggle details"},
      {MoreAction::Settings, L"Settings"},
      {MoreAction::Help, L"Help"},
  };
  // Context actions act on the history/pane, not on a selected row, so
  // they remain with no selection; every apps action except Settings and
  // Help is row-dependent (AL8: Settings is a context action too).
  static constexpr MoreItem kClipboardContext[]{
      {MoreAction::ClearAllUnpinned, L"Delete all unpinned"},
      {MoreAction::ToggleDetails, L"Toggle details"},
      {MoreAction::Settings, L"Settings"},
      {MoreAction::Help, L"Help"},
  };
  static constexpr MoreItem kAppsContext[]{
      {MoreAction::Settings, L"Settings"},
      {MoreAction::Help, L"Help"},
  };
  if (!appsMode) {
    if (hasSelection) return kClipboard;
    return kClipboardContext;
  }
  if (!hasSelection) return kAppsContext;
  if (packagedApp) return kPackagedApps;
  return kApps;
}

std::span<const MoreItem> helpItems() noexcept {
  // AG8e: grouped with captions (AC10's wording unchanged) so the flat
  // run reads as a reference instead of a wall. Headers are
  // HelpHeader rows: skipped by selection/hover/click and never matched
  // by the filter (filterHelpItems).
  static constexpr MoreItem kHelp[]{
      {MoreAction::HelpHeader, L"Modes"},
      {MoreAction::HelpText, L"Tab — switch Apps / Clipboard"},
      {MoreAction::HelpHeader, L"Keyboard"},
      {MoreAction::HelpText, L"Enter — open / paste selected"},
      {MoreAction::HelpText, L"Shift+Enter — copy only (Clipboard)"},
      {MoreAction::HelpText, L"Ctrl+K — actions menu"},
      {MoreAction::HelpText, L"F1 — this help list"},
      {MoreAction::HelpText, L"Esc — close menu / dismiss / clear / hide"},
      // AJ3: the ladder behind the Esc line, in press order.
      {MoreAction::HelpText, L"Esc ladder — menu, then status, then hide; Esc again clears the kept query"},
      // AC10: previously omitted chords and mouse paths, one line each.
      {MoreAction::HelpText, L"PageUp/PageDown — move by page"},
      {MoreAction::HelpText, L"Ctrl+PageUp/PageDown — scroll details pane"},
      {MoreAction::HelpText, L"Ctrl+Shift+Delete — delete all unpinned"},
      {MoreAction::HelpText, L"Right — accept ghost completion"},
      {MoreAction::HelpHeader, L"Editing"},
      {MoreAction::HelpText, L"Del — delete entry or forward-delete text"},
      {MoreAction::HelpText, L"Ctrl+Z — undo text / deletion"},
      // AJ8: the edit chords act on the query, never on the highlighted entry.
      {MoreAction::HelpText, L"Ctrl+C/X/V — edit the query, not the entry"},
      {MoreAction::HelpText, L"Ctrl+D (clipboard) — toggle details pane"},
      // AD11: caret-end Delete sentence.
      {MoreAction::HelpText, L"Del at end — nothing after the cursor"},
      {MoreAction::HelpHeader, L"Mouse"},
      // AJ3: the one recitable rule behind the split targeting (AH2).
      {MoreAction::HelpText, L"Hover row — caps target it, keys stay on the selection"},
      {MoreAction::HelpText, L"Right-click row — actions menu"},
      {MoreAction::HelpText, L"Click a cap — run its action"},
      // AL6/AN5: Copy only / Toggle details also have bar caps again
      // (AN5 restored them) — the right-click actions menu is their
      // other mouse path; name it here.
      {MoreAction::HelpText, L"Right-click row — Copy only / Toggle details"},
      // AL8: Settings without the tray — the actions menu entry (Ctrl+K).
      {MoreAction::HelpText, L"Settings — actions menu entry or tray icon"},
      {MoreAction::HelpHeader, L"Offscreen"},
      // AD11: two-press offscreen Enter.
      {MoreAction::HelpText, L"Enter offscreen — scrolls first, press again"},
  };
  return kHelp;
}

bool menuRowSelectable(const MoreItem& item) noexcept {
  return item.action != MoreAction::HelpHeader;
}

int menuStepIndex(std::span<const MoreItem> items, int from, int delta) noexcept {
  const int count = static_cast<int>(items.size());
  if (count == 0) return 0;
  int i = from + delta;
  if (i < 0) i = 0;
  if (i >= count) i = count - 1;
  const int step = delta < 0 ? -1 : 1;
  while (i >= 0 && i < count && !menuRowSelectable(items[static_cast<std::size_t>(i)])) {
    i += step;
  }
  if (i < 0 || i >= count) {
    // Walk ran off the end: fall back to the nearest selectable row on the
    // other side (a clamped arrow should still land somewhere useful).
    i = from;
    while (i >= 0 && i < count &&
           !menuRowSelectable(items[static_cast<std::size_t>(i)])) {
      i -= step;
    }
    if (i < 0 || i >= count) return from;
  }
  return i;
}

std::size_t filterHelpItems(std::wstring_view query,
                            std::span<MoreItem> out) noexcept {
  const auto items = helpItems();
  std::size_t written = 0;
  for (const MoreItem& item : items) {
    if (written == out.size()) break;
    // AG8e: captions are structure, not matches - shown only on the
    // unfiltered list, never resurrected by a query.
    if (item.action == MoreAction::HelpHeader) {
      if (query.empty()) out[written++] = item;
      continue;
    }
    std::size_t queryIndex = 0;
    for (std::size_t i = 0; i < item.label.size() && queryIndex < query.size(); ++i) {
      if (fuzzy::Fold(item.label[i]) == fuzzy::Fold(query[queryIndex])) ++queryIndex;
    }
    if (queryIndex == query.size()) out[written++] = item;
  }
  return written;
}

std::wstring_view appsEmptyLabel(bool indexReady, std::size_t appCount,
                                 bool hasQuery,
                                 std::int64_t buildAgeMs) noexcept {
  // AG6/AH verifier: an in-flight build is judged before `ready` - a cached
  // but EMPTY snapshot marks the index ready long before the first real
  // build publishes, and must not mask the never-ready admission. Strict
  // threshold: exactly at 15 s still loads, the flip happens past it.
  if (appCount == 0 && buildAgeMs > kAppsSlowLoadMs) {
    // AH16: name the control, not just the place it lives in.
    return L"Apps did not load \u2014 use Refresh app index in the tray menu";
  }
  if (!indexReady || (appCount == 0 && buildAgeMs >= 0)) {
    // A build still in flight keeps the loading sentence even when a cached
    // snapshot already marked the index ready.
    return L"Loading apps...";
  }
  if (appCount == 0) return L"No apps found";
  // Only a real query against a populated index can rightly blame the
  // query; with an empty query an empty list would be a bug, and the
  // neutral sentence is still better than a false "no apps" claim.
  if (!hasQuery) return L"No results";
  return L"No results \u2014 try fewer letters";
}

std::size_t filterMoreActions(bool appsMode, bool packagedApp, bool hasSelection,
                              std::wstring_view query,
                              std::span<MoreItem> out) noexcept {
  const auto items = moreActions(appsMode, packagedApp, hasSelection);
  std::size_t written = 0;
  for (const MoreItem& item : items) {
    if (written == out.size()) break;
    std::size_t queryIndex = 0;
    for (std::size_t i = 0; i < item.label.size() && queryIndex < query.size(); ++i) {
      if (fuzzy::Fold(item.label[i]) == fuzzy::Fold(query[queryIndex])) ++queryIndex;
    }
    if (queryIndex == query.size()) out[written++] = item;
  }
  return written;
}

EnterAction enterAction(bool appsMode, bool shift) noexcept {
    if (appsMode) return shift ? EnterAction::None : EnterAction::Launch;
    return shift ? EnterAction::CopyOnly : EnterAction::Paste;
}

std::wstring_view pinCapLabel(bool pinned) noexcept {
    return pinned ? L" Unpin" : L" Pin";
}

std::wstring_view pinMenuLabel(bool pinned) noexcept {
    return pinned ? L"Unpin" : L"Pin";
}

int pageClampedIndex(int current, int delta, std::size_t count) noexcept {
    if (count == 0) return 0;
    const std::int64_t maxIndex = static_cast<std::int64_t>(count) - 1;
    const std::int64_t next = static_cast<std::int64_t>(current) + delta;
    if (next < 0) return 0;
    if (next > maxIndex) return static_cast<int>(maxIndex);
    return static_cast<int>(next);
}

bool selectionAnnounceable(std::size_t selected, std::size_t scrollOffset,
                           std::size_t visibleCount) noexcept {
    return selected >= scrollOffset && selected - scrollOffset < visibleCount;
}

bool selectionAnnouncementAllowed(bool keyboardDriven, bool announceable) noexcept {
    return keyboardDriven || announceable;
}

std::wstring announcedRowName(std::wstring_view name, bool selectedOffscreen) {
    std::wstring out(name);
    if (selectedOffscreen) out += L" (offscreen)";
    return out;
}

std::wstring_view searchNodeName(bool menuOpen, bool helpOpen, bool appsMode) noexcept {
    if (menuOpen) return helpOpen ? std::wstring_view(L"Filter help")
                                  : std::wstring_view(L"Filter actions");
    return appsMode ? std::wstring_view(L"Search apps")
                    : std::wstring_view(L"Search clipboard");
}

std::wstring_view clipboardSectionLabel(bool queryEmpty) noexcept {
    // AF7: filtered clipboard lists are fuzzy-score ordered like Apps,
    // so they carry the truthful Best match header (not Recent).
    return queryEmpty ? std::wstring_view(L"Recent") : std::wstring_view(L"Best match");
}

bool menuNamesItem(bool menuOpen, bool hasSelection) noexcept {
    return menuOpen && hasSelection;
}

int detailsEntryIndex(std::size_t selected, std::size_t totalCount) noexcept {
    return selected < totalCount ? static_cast<int>(selected) : -1;
}

int capTargetIndex(int hoveredRow, std::size_t scrollOffset,
                   std::size_t selected, std::size_t totalCount,
                   bool menuOpen, std::size_t visibleRows) noexcept {
  // AH2: caps (labels and clicks) target the hovered row when one is bound.
  // AD1: hover binds only with the menu closed (openMoreMenu clears the
  // hover anyway; the gate keeps the pure rule honest for any caller).
  // AE1: activation revalidates the hovered row is still visible.
  if (hoveredRow >= 0 && !menuOpen &&
      static_cast<std::size_t>(hoveredRow) < visibleRows) {
    const std::size_t absoluteHover =
        scrollOffset + static_cast<std::size_t>(hoveredRow);
    const int hoverIndex = detailsEntryIndex(absoluteHover, totalCount);
    if (hoverIndex >= 0) return hoverIndex;
  }
  return detailsEntryIndex(selected, totalCount);
}

int keyTargetIndex(std::size_t selected, std::size_t totalCount) noexcept {
  // AH2: keys (Enter, Shift+Enter, Delete, Ctrl+P, Ctrl+D) always act on the
  // keyboard selection - hover is a cap-only binding and never re-targets a
  // key.
  return detailsEntryIndex(selected, totalCount);
}

bool deleteForwardWouldNoOp(std::wstring_view query, std::size_t caret,
                            bool hasSelection) noexcept {
    return !query.empty() && !hasSelection && caret >= query.size();
}

std::wstring rebuildUndoStatusTail(std::wstring_view status, bool textUndoNext) {
    constexpr std::wstring_view kUndoTail = L" (Ctrl+Z to undo)";
    constexpr std::wstring_view kUndoTextTail = L" (Ctrl+Z undo text first)";
    const auto strip = [&](std::wstring_view tail) -> std::wstring {
        if (status.size() >= tail.size() &&
            status.substr(status.size() - tail.size()) == tail) {
            std::wstring out(status.substr(0, status.size() - tail.size()));
            out.append(textUndoNext ? kUndoTextTail : kUndoTail);
            return out;
        }
        return {};
    };
    if (std::wstring out = strip(kUndoTextTail); !out.empty()) return out;
    if (std::wstring out = strip(kUndoTail); !out.empty()) return out;
    return std::wstring(status);
}

std::wstring_view primaryCapLabel(bool selectionOffscreen, bool appsMode) noexcept {
    if (selectionOffscreen) return L" Scroll to entry";
    return appsMode ? std::wstring_view(L" Open") : std::wstring_view(L" Paste");
}

bool queryChangedByEdit(std::wstring_view before, std::wstring_view now) noexcept {
    return before != now;
}

int slideVisibleRow(std::size_t selected, std::size_t scrollOffset) noexcept {
    return selected >= scrollOffset ? static_cast<int>(selected - scrollOffset) : -1;
}

bool selectionSlideAdjacent(std::size_t fromRow, std::size_t toRow) noexcept {
    // AO13: the selection pill is clipped to the selected row's band, so only
    // a one-row move stays visible for the whole slide; a paging jump snaps.
    if (fromRow == toRow) return false;
    const std::size_t span = fromRow > toRow ? fromRow - toRow : toRow - fromRow;
    return span == 1;
}

namespace {
float scaledHeightDip(float baseDip, float textScale) noexcept {
    return std::round(baseDip * textScale);
}
} // namespace

float searchRowHeightDip(float textScale) noexcept {
    return scaledHeightDip(62.0f, textScale);
}

float resultRowHeightDip(float textScale) noexcept {
    return scaledHeightDip(48.0f, textScale);
}

float commandBarHeightDip(float textScale) noexcept {
    return scaledHeightDip(40.0f, textScale);
}

float sectionHeaderHeightDip(float textScale) noexcept {
    return scaledHeightDip(28.0f, textScale);
}

float menuRowHeightDip(float textScale) noexcept {
    return scaledHeightDip(36.0f, textScale);
}

float helpMenuRowHeightDip(float textScale) noexcept {
    // AQ6: help explanations wrap, so a help row is two action rows tall -
    // two 14pt lines fit at every text factor (the row and the text scale
    // together).
    return scaledHeightDip(72.0f, textScale);
}

float menuRowPitchDip(bool help, float textScale) noexcept {
    return help ? helpMenuRowHeightDip(textScale) : menuRowHeightDip(textScale);
}

float menuRowBandDip(bool help, bool header, float textScale) noexcept {
  // AS1: a help group caption is a compact section label, not a wrapped
  // two-line explanation - one shared height source for painter, viewport,
  // hit-testing and AT rects.
  return header ? sectionHeaderHeightDip(textScale)
                : menuRowPitchDip(help, textScale);
}

float menuRowsHeightDip(std::span<const bool> headerFlags, bool help,
                        float textScale, std::size_t first,
                        std::size_t count) noexcept {
  float total = 0.0f;
  for (std::size_t i = 0; i < count; ++i) {
    const std::size_t row = first + i;
    const bool header = row < headerFlags.size() && headerFlags[row];
    total += menuRowBandDip(help, header, textScale);
  }
  return total;
}

std::size_t menuVisibleMixedRowCount(float availableDip, float textScale,
                                     bool help,
                                     std::span<const bool> headerFlags,
                                     std::size_t first,
                                     std::size_t totalRows) noexcept {
  if (totalRows == 0 || first >= totalRows) return 0;
  const std::size_t remaining = totalRows - first;
  if (availableDip <= 0.0f) return 1;
  float used = 0.0f;
  std::size_t count = 0;
  while (count < remaining) {
    const std::size_t row = first + count;
    const bool header = row < headerFlags.size() && headerFlags[row];
    const float h = menuRowBandDip(help, header, textScale);
    if (h <= 0.0f) return remaining; // degenerate height: no constraint
    if (used + h > availableDip) break;
    used += h;
    ++count;
  }
  return count == 0 ? 1 : count;
}

float menuTopGapDip(float textScale) noexcept {
    return scaledHeightDip(8.0f, textScale);
}

float menuRowPaddingDip(float textScale) noexcept {
    return scaledHeightDip(6.0f, textScale);
}

float menuCardPaddingDip(float textScale) noexcept {
    return scaledHeightDip(12.0f, textScale);
}

float keycapHeightDip(float textScale) noexcept {
    return scaledHeightDip(22.0f, textScale);
}

float pillHeightDip(float textScale) noexcept {
    return scaledHeightDip(24.0f, textScale);
}

float pinGlyphHeightDip(float textScale) noexcept {
    return scaledHeightDip(20.0f, textScale);
}

float emptyLabelHeightDip(float textScale) noexcept {
    return scaledHeightDip(20.0f, textScale);
}

// AV6: caret and IME composition underline thickness (bases 1 and 2 DIP)
// follow the text tiers like the glyphs, so an enlarged query keeps a
// proportional caret instead of a hairline. Rounded to whole DIP, floored at 1.
float textStrokeDip(float baseDip, float textScale) noexcept {
    return std::max(1.0f, std::round(baseDip * textScale));
}

float detailsFooterBandDip(bool stacked, float textScale) noexcept {
    return scaledHeightDip(stacked ? 44.0f : 24.0f, textScale);
}

float detailsFooterBoxDip(float textScale) noexcept {
    return scaledHeightDip(18.0f, textScale);
}

float detailsPaneChromeDip(bool hasFooter, float textScale) noexcept {
  // Mirrors drawDetailsPane: 16 DIP pad above and below, the 20 DIP label
  // band, the 8 DIP gap under it, and the stacked footer band when drawn.
  return scaledHeightDip(16.0f, textScale) +
         scaledHeightDip(20.0f, textScale) +
         scaledHeightDip(8.0f, textScale) +
         (hasFooter ? detailsFooterBandDip(true, textScale) : 0.0f) +
         scaledHeightDip(16.0f, textScale);
}

float detailsPaneMinTextHeightDip(float textScale) noexcept {
  // Six 20 DIP body lines: enough to read a paragraph, not just a glimpse.
  return scaledHeightDip(120.0f, textScale);
}

float iconTileSizeDip(float textScale) noexcept {
    return scaledHeightDip(32.0f, textScale);
}

unsigned iconPixelSize(float textScale, unsigned dpi) noexcept {
    // The tile's device pixels: 32 DIP x text factor x DPI/96. Kept in step
    // with iconTileSizeDip so the bitmap is never upscaled into its tile.
    const float dip = 32.0f * textScale;
    const float px = dip * static_cast<float>(dpi == 0 ? 96 : dpi) / 96.0f;
    return px < 1.0f ? 1u : static_cast<unsigned>(std::lround(px));
}

float searchGlyphBoxDip(float textScale) noexcept {
    return scaledHeightDip(20.0f, textScale);
}

float funnelGlyphBoxDip(float textScale) noexcept {
    return scaledHeightDip(20.0f, textScale);
}

float funnelAdvanceDip(float textScale) noexcept {
    return scaledHeightDip(24.0f, textScale);
}

float headerTextOffsetDip(float textScale) noexcept {
    return scaledHeightDip(6.0f, textScale);
}

float pinMarkerWidthDip(float textScale) noexcept {
    return scaledHeightDip(16.0f, textScale);
}

bool clearAllConfirmCapShown(bool armed, bool appsMode, bool moreMenuOpen) noexcept {
    return armed && !appsMode && !moreMenuOpen;
}

bool clearAllConfirmed(bool armed, std::size_t armedUnpinnedCount,
                       std::size_t currentUnpinnedCount) noexcept {
    return armed && armedUnpinnedCount == currentUnpinnedCount;
}

bool statusPromisesUndo(std::wstring_view status) noexcept {
    // Y7.12: end-anchored. The undo producers (deletedEntry,
    // countedSentence) append the undo tail as the sentence tail;
    // a quoted preview mentioning it mid-string ends with the closing
    // quote instead, so it is not mistaken for a promise.
    // AB4: two tails, following the next-undo truth table — the classic
    // " (Ctrl+Z to undo)" (delete next) and " (Ctrl+Z undo text first)"
    // (a text step would be consumed first). Both promise the snapshot.
    constexpr std::wstring_view kUndoTail = L" (Ctrl+Z to undo)";
    constexpr std::wstring_view kUndoTextTail = L" (Ctrl+Z undo text first)";
    const auto endsWith = [&](std::wstring_view tail) noexcept {
        return status.size() >= tail.size() &&
               status.substr(status.size() - tail.size()) == tail;
    };
    return endsWith(kUndoTail) || endsWith(kUndoTextTail);
}

CaptureStatusAction captureStatusAction(bool armed, std::size_t armedUnpinnedCount,
                                        std::size_t currentUnpinnedCount,
                                        std::wstring_view status,
                                        bool hasUndoSnapshot) noexcept {
    if (armed) {
        if (currentUnpinnedCount == 0) return CaptureStatusAction::DisarmClearAll;
        if (currentUnpinnedCount != armedUnpinnedCount) {
            return CaptureStatusAction::RearmClearAll;
        }
        return CaptureStatusAction::Keep;
    }
    if (statusPromisesUndo(status) && !hasUndoSnapshot) {
        return CaptureStatusAction::ClearStatus;
    }
    return CaptureStatusAction::Keep;
}

std::wstring forSelectedItemLabel(std::wstring_view nameOrPreview) {
    constexpr std::size_t kMaxNameChars = 80;
    while (!nameOrPreview.empty() &&
           (nameOrPreview.front() == L' ' || nameOrPreview.front() == L'\t' ||
            nameOrPreview.front() == L'\r' || nameOrPreview.front() == L'\n')) {
        nameOrPreview.remove_prefix(1);
    }
    while (!nameOrPreview.empty() &&
           (nameOrPreview.back() == L' ' || nameOrPreview.back() == L'\t' ||
            nameOrPreview.back() == L'\r' || nameOrPreview.back() == L'\n')) {
        nameOrPreview.remove_suffix(1);
    }
    if (nameOrPreview.empty()) return L"For selected item";
    if (nameOrPreview.size() > kMaxNameChars) {
        nameOrPreview = nameOrPreview.substr(0, kMaxNameChars);
    }
    return L"For " + std::wstring(nameOrPreview);
}

std::wstring cappedFullText(std::wstring_view text) {
    // AJ6: rows announce a short excerpt; the full entry stays reachable
    // through the details-pane document node (AE2), so 4096-char row dumps
    // are not owed to AT.
    constexpr std::size_t kMaxChars = 160;
    if (text.size() <= kMaxChars) return std::wstring(text);
    std::wstring capped(text.substr(0, kMaxChars));
    capped.push_back(L'\u2026');
    return capped;
}

std::wstring withStatusSentence(std::wstring_view helpText,
                                std::wstring_view status) {
    if (status.empty()) return std::wstring(helpText);
    if (helpText.empty()) return std::wstring(status);
    std::wstring out(helpText);
    out.push_back(L' ');
    out.append(status);
    return out;
}

std::wstring accessibleRootDescription(std::wstring_view status,
                                       std::wstring_view emptyLabel,
                                       bool showEmptyState) {
    if (!status.empty()) return std::wstring(status);
    if (showEmptyState) return std::wstring(emptyLabel);
    return {};
}

std::wstring menuTargetAnnouncement(std::wstring_view itemName,
                                    std::size_t actionCount) {
    std::wstring text;
    if (!itemName.empty()) {
        text.append(L"For ");
        text.append(itemName);
        text.append(L", ");
    } else {
        text.append(L"More actions, ");
    }
    text.append(std::to_wstring(actionCount));
    text.append(actionCount == 1 ? L" action" : L" actions");
    return text;
}

void retainingModeSwitch(ModeQueryBuffers& buffers, bool toApps,
                         std::wstring& liveQuery) {
    if (toApps) {
        buffers.clipboard = liveQuery;
        liveQuery = buffers.apps;
    } else {
        buffers.apps = liveQuery;
        liveQuery = buffers.clipboard;
    }
}

std::wstring_view appKindLabel(bool packaged, bool hasAumid,
                               std::wstring_view shortLabel) noexcept {
  if (packaged) return L"Store app";
  if (!hasAumid && shortLabel == L"Start Menu") return shortLabel;
  return {};
}

bool hasVisibleQuery(std::wstring_view query) noexcept {
  return !query.empty();
}

bool listVisible(bool compact, bool appsMode, std::wstring_view query) noexcept {
  return !compact || !appsMode || hasVisibleQuery(query);
}

bool needsEmptyState(bool visible, std::size_t rowCount) noexcept {
  return visible && rowCount == 0;
}

bool resultRowHitTestAllowed(bool moreMenuOpen, bool listVisible) noexcept {
  return !moreMenuOpen && listVisible;
}

std::size_t accessibleRowCount(bool listVisible, bool moreMenuOpen,
                               std::size_t resultCount) noexcept {
  return (listVisible && !moreMenuOpen) ? resultCount : 0;
}

bool resultRowInViewport(std::size_t resultIndex, std::size_t scrollOffset,
                         std::size_t visibleRows) noexcept {
  return visibleRows != 0 && resultIndex >= scrollOffset &&
         resultIndex - scrollOffset < visibleRows;
}

bool selectionOffscreen(std::size_t selected, std::size_t scrollOffset,
                        std::size_t visibleRows, std::size_t totalRows) noexcept {
  if (totalRows == 0 || visibleRows == 0) return false;
  return !resultRowInViewport(selected, scrollOffset, visibleRows);
}

bool showUndoHint(bool hasSnapshot) noexcept {
  return hasSnapshot;
}

CtrlZAction ctrlZAction(bool menuOpen, bool appsMode, bool hasTextUndo) noexcept {
  if (hasTextUndo) return CtrlZAction::TextUndo;
  if (menuOpen) return CtrlZAction::UnavailableMenu;
  if (appsMode) return CtrlZAction::UnavailableApps;
  return CtrlZAction::UndoDelete;
}

std::wstring_view undoCapLabel(bool menuOpen, bool appsMode, bool hasTextUndo,
                               bool hasDeleteSnapshot) noexcept {
  if (menuOpen || appsMode || !hasDeleteSnapshot) return {};
  return hasTextUndo ? std::wstring_view(L" Undo text")
                     : std::wstring_view(L" Undo delete");
}

bool fieldHasDeleteTextContext(std::wstring_view query,
                               bool hasSelection) noexcept {
  return !query.empty() || hasSelection;
}

std::wstring_view deleteCapLabel(bool appsMode, bool menuOpen, bool emptyState,
                                 std::wstring_view query, std::size_t caret,
                                 bool hasSelection) noexcept {
  if (appsMode || menuOpen || emptyState) return {};
  // AC1 predicate unchanged (AA2 semantics): forward delete acts only
  // on a ranged selection or with the caret before the end. AF2: at the
  // caret end with a collapsed selection the cap stays visible but
  // DIMMED (deleteCapDimmed) instead of vanishing — the label text is
  // the same " Delete text". The empty field is the entry case.
  if (hasSelection || caret < query.size()) return L" Delete text";
  return query.empty() ? std::wstring_view(L" Delete")
                       : std::wstring_view(L" Delete text");
}

bool deleteCapDimmed(bool appsMode, bool menuOpen, bool emptyState,
                     std::wstring_view query, std::size_t caret,
                     bool hasSelection) noexcept {
  if (appsMode || menuOpen || emptyState) return false;
  return deleteForwardWouldNoOp(query, caret, hasSelection);
}

bool actingOnHoveredRow(int hoveredRow, std::size_t scrollOffset,
                        std::size_t selected, bool menuOpen,
                        std::size_t visibleRows) noexcept {
  // D3: the hover must still bind - same visibility revalidation as
  // capTargetIndex (a stale hoveredRow after a wheel scroll or a shrunken
  // list must not claim the caps act on it).
  if (hoveredRow < 0 || menuOpen ||
      static_cast<std::size_t>(hoveredRow) >= visibleRows) return false;
  return scrollOffset + static_cast<std::size_t>(hoveredRow) != selected;
}

bool emptyPasteWouldDestroySelection(bool hasSelection) noexcept {
  return hasSelection;
}

StatusPersistence statusPersistence(std::wstring_view status) noexcept {
  if (status.empty()) return StatusPersistence::ClearOnEdit;
  // Undo-promising sentences persist first: typing the fix must not
  // erase the sentence explaining undo (X1 capture still replaces).
  if (statusPromisesUndo(status)) return StatusPersistence::PersistOnEdit;
  // AF4/AD8: the pending-on-show capture notice is failure-class even
  // though it carries no ✕ — it must survive the first keystroke.
  if (status == L"New copy \u2014 the deletion can no longer be undone")
    return StatusPersistence::PersistOnEdit;
  // AG8g: a pure context notice (✕ sentence or not) explains the current
  // context - unavailable here / nothing to act on - so an unrelated edit
  // clears it like any plain notice. Failures with a remedy keep their
  // explanation: they persist below.
  if (status::isContextNotice(status)) return StatusPersistence::ClearOnEdit;
  // Failure class: every other ✕ sentence (AE9) persists across edits.
  if (status.size() >= 2 && status[0] == L'\u2715' && status[1] == L' ')
    return StatusPersistence::PersistOnEdit;
  return StatusPersistence::ClearOnEdit;
}

EscAction escAction(bool menuOpen, bool statusLive, bool recalledQuery) noexcept {
  // AH8: the first Esc never destroys the query. The menu is the topmost
  // surface, then a live sentence (AH13: Esc is its dismiss key), then a
  // recalled query - the explicit second intent after an Esc hide - and
  // only otherwise does the popup hide (the query stays retained).
  if (menuOpen) return EscAction::CloseMenu;
  if (statusLive) return EscAction::DismissStatus;
  if (recalledQuery) return EscAction::ClearRecalledQuery;
  return EscAction::Hide;
}

bool escRecallActive(bool armed, std::wstring_view query,
                     std::wstring_view recallQuery) noexcept {
  return armed && !query.empty() && query == recallQuery;
}

std::wstring_view escCapLabel(bool menuOpen, bool statusLive,
                              bool recalledQuery) noexcept {
  // AI6: one cap, four live meanings - name the one this press takes so
  // the bar never promises a generic Close it will not perform.
  switch (escAction(menuOpen, statusLive, recalledQuery)) {
  case EscAction::CloseMenu: return L" Close menu";
  case EscAction::DismissStatus: return L" Dismiss";
  case EscAction::ClearRecalledQuery: return L" Clear query";
  case EscAction::Hide: return L" Hide";
  }
  return L" Close";
}

std::wstring_view detailsCapLabel(bool paneOpen) noexcept {
  return paneOpen ? std::wstring_view(L" Close details")
                  : std::wstring_view(L" Details");
}

// AI10: a three-step teaching cycle for the first-run cold open. Short
// enough to sit in the placeholder beside the query text at 680 DIP.
std::wstring_view firstRunTip(int step) noexcept {
  static constexpr std::wstring_view kTips[kFirstRunTipCount] = {
      L"Search apps... \u00B7 Tab: clipboard",
      L"Type to search \u00B7 Enter: open",
      L"Ctrl+K: actions \u00B7 F1: help",
  };
  const int wrapped = ((step % kFirstRunTipCount) + kFirstRunTipCount) % kFirstRunTipCount;
  return kTips[wrapped];
}

DeleteKeyAction deleteKeyAction(bool appsMode, bool menuOpen, bool ctrlShift,
                                bool hasTextContext) noexcept {
  if (ctrlShift && !appsMode && !menuOpen) return DeleteKeyAction::ClearAllUnpinned;
  if (menuOpen || appsMode || hasTextContext)
    return DeleteKeyAction::TextForwardDelete;
  return DeleteKeyAction::DeleteEntry;
}

bool selectionInWindow(std::size_t selected, std::size_t scrollOffset,
                       std::size_t visibleRows, std::size_t totalRows) noexcept {
  return resultRowInViewport(selected, scrollOffset, visibleRows) &&
         selected < totalRows;
}

bool enterShouldScrollSelectionIntoView(std::size_t selected,
                                        std::size_t scrollOffset,
                                        std::size_t visibleRows,
                                        std::size_t totalRows) noexcept {
  if (totalRows == 0 || visibleRows == 0) return false;
  return !selectionInWindow(selected, scrollOffset, visibleRows, totalRows);
}

bool captureFollowKeyNeedsDerivation(bool alreadyPending, bool hadSelection,
                                     std::wstring_view selectedKey) noexcept {
  return !alreadyPending && hadSelection && !selectedKey.empty();
}

std::size_t snapToCodePointBoundary(std::wstring_view text,
                                    std::size_t offset) noexcept {
  // AE8: the canonical boundary rule lives in input (standalone); this
  // shared name delegates so every consumer snaps identically.
  return input::snapCodePointBoundary(text, offset);
}

std::size_t nextCodePointBoundary(std::wstring_view text,
                                 std::size_t offset) noexcept {
  // AO11: the other half of the snap rule - the offset just past the code
  // point starting at (or containing) `offset`, clamped to the end. Uses
  // the canonical snap rule instead of re-testing surrogates: when the
  // next unit would land mid-pair, snap pulls it back and we step two.
  if (offset >= text.size()) return text.size();
  std::size_t end = offset + 1;
  if (end < text.size() && input::snapCodePointBoundary(text, end) != end) {
    end = offset + 2;
  }
  return end < text.size() ? end : text.size();
}

namespace {
// Per-character estimates (DIP at textScale 1) for the key-cap (11pt),
// label (11pt) and status (12pt semibold) tiers, taken from DirectWrite
// measurements of the same strings in the same formats (Segoe UI):
// keys measured 4.96–5.38 DIP/char, labels mostly 5.0–5.3 (short
// wide-initial words up to 6.7), the 51-char delete sentence 5.82/char.
constexpr float kKeyCharDip = 5.15f;
constexpr float kLabelCharDip = 5.35f;
constexpr float kStatusCharDip = 5.82f;
// Safety margin against that documented error band (key-char spread plus
// wide-initial label chars are worth roughly 10 DIP at factor 1 of
// underestimate on a full bar, and the band widens with the text factor).
// Err toward wrapping: a false wrap costs one bar line, a false fit can
// ellipsize the status sentence away entirely. Z2's measured verdict
// feedback corrects a false wrap at draw time, so the estimate may err
// toward wrapping safely; the ordinary-delete sentence (Z5-shortened)
// fits whole on line 1 at factor 1 either way (post-yield).
constexpr float kWrapSafetyMarginBaseDip = 10.0f;

float capWidthAt(std::span<const float> widths, std::size_t i) noexcept {
  return i < widths.size() ? widths[i] : 0.0f;
}
} // namespace

float estimatedCapBlockDip(const BarCapText& cap, float textScale) noexcept {
  // AE3 supersedes AB9e/AD10c: the painter's key padding (12 DIP) and
  // key/label gap (6 DIP) now scale with the text factor (via
  // scaledHeightDip), so the estimator scales them identically —
  // estimator and painter agree at every factor (Z2's signature covers
  // the factor bits). At factor 1.0 both are byte-identical to before.
  const float keyW =
      static_cast<float>(cap.key.size()) * kKeyCharDip * textScale +
      scaledHeightDip(12.0f, textScale);
  std::wstring_view label = cap.label;
  if (!label.empty() && label.front() == L' ') label.remove_prefix(1);
  const float labelW = static_cast<float>(label.size()) * kLabelCharDip * textScale;
  return keyW + scaledHeightDip(6.0f, textScale) + labelW;
}

float estimatedStatusWidthDip(std::wstring_view status, float textScale) noexcept {
  return static_cast<float>(status.size()) * kStatusCharDip * textScale;
}

std::size_t wordBoundaryPrefixLength(std::wstring_view text,
                                     std::size_t fitChars) noexcept {
  if (fitChars >= text.size()) return text.size();
  const std::size_t space = text.substr(0, fitChars).find_last_of(L" \t");
  if (space == std::wstring_view::npos || space == 0) return fitChars;
  return space;
}

std::wstring_view statusFloorPrefix(std::wstring_view status) noexcept {
  // X3/Y1: the clear-all arm prompt floors through its count token
  // ("Press again to delete 12k+"), so the count — the number the
  // confirmation acts on — is protected before the prompt clips. The
  // repeated chord was dropped from the sentence (Y1); this prefix must
  // match clearAllArmSentence's opening verbatim.
  constexpr std::wstring_view kArmPrefix = L"Press again to delete ";
  if (status.rfind(kArmPrefix, 0) == 0) {
    std::size_t end = kArmPrefix.size();
    while (end < status.size() &&
           ((status[end] >= L'0' && status[end] <= L'9') || status[end] == L'k' ||
            status[end] == L'+')) {
      ++end;
    }
    return status.substr(0, end);
  }
  // Failure-marked sentences floor at "✕ " + first word (keeps the ✕-sniff
  // and the verb visible); other sentences floor at their first word.
  std::size_t end = 0;
  if (status.size() >= 2 && status[0] == L'\u2715' && status[1] == L' ') {
    end = 2;
  }
  while (end < status.size() && status[end] != L' ') ++end;
  return status.substr(0, end);
}

std::wstring_view statusRemedyTail(std::wstring_view status) noexcept {
  // Floor-prefix end (mirrors statusFloorPrefix): the tail separator must
  // sit at or after it, so first word and tail never double-count.
  std::size_t prefixEnd = 0;
  if (status.size() >= 2 && status[0] == L'\u2715' && status[1] == L' ') {
    prefixEnd = 2;
  }
  while (prefixEnd < status.size() && status[prefixEnd] != L' ') ++prefixEnd;

  std::size_t best = std::wstring_view::npos;
  // Trailing parenthetical remedy: the last " (" of a sentence ending ")".
  if (!status.empty() && status.back() == L')') {
    for (std::size_t i = 1; i < status.size(); ++i) {
      if (status[i] == L'(' && status[i - 1] == L' ') best = i - 1;
    }
  }
  // Em-dash prescription: the first " —" separator (the remedy clause
  // runs to the end of the sentence). An earlier dash wins over a later
  // parenthetical because its clause already contains the tail.
  for (std::size_t i = 1; i < status.size(); ++i) {
    if (status[i] == L'\u2014' && status[i - 1] == L' ') {
      if (best == std::wstring_view::npos || i - 1 < best) best = i - 1;
      break;
    }
  }
  if (best == std::wstring_view::npos || best < prefixEnd) return {};
  return status.substr(best);
}

HintSegments lastHintSegment(std::wstring_view text) noexcept {
  constexpr std::wstring_view kSeparator = L" \u00B7 ";
  const std::size_t at = text.rfind(kSeparator);
  if (at == std::wstring_view::npos) return {text, {}};
  return {text.substr(0, at), text.substr(at + kSeparator.size())};
}

bool textHasRtl(std::wstring_view text) noexcept {
  // Code-unit ranges of the right-to-left scripts the UI can meet (Hebrew,
  // Arabic and their presentation forms, Syriac, Thaana, NKo, Samaritan,
  // Mandaic, and the supplementary RTL blocks). A code unit inside a
  // surrogate pair still lands in its block's range, so no pair walking is
  // needed for this coarse test.
  const auto rtl = [](wchar_t c) noexcept {
    const unsigned value = static_cast<unsigned>(c);
    return (value >= 0x0590u && value <= 0x08FFu) ||
           (value >= 0xFB1Du && value <= 0xFDFFu) ||
           (value >= 0xFE70u && value <= 0xFEFFu) ||
           (value >= 0x10800u && value <= 0x10FFFu) ||
           (value >= 0x1E800u && value <= 0x1EFFFu);
  };
  for (const wchar_t c : text) {
    if (rtl(c)) return true;
  }
  return false;
}

std::wstring statusFloorText(std::wstring_view status) {
  std::wstring text(statusFloorPrefix(status));
  const std::wstring_view tail = statusRemedyTail(status);
  text.append(tail);
  return text;
}

float estimatedStatusFloorDip(std::wstring_view status, float textScale) noexcept {
  // Tail-aware floor (W1): prefix + remedy tail disjoint by construction
  // in statusRemedyTail, so the estimate is their summed char count.
  const float chars = static_cast<float>(statusFloorPrefix(status).size() +
                                         statusRemedyTail(status).size());
  return chars * kStatusCharDip * textScale;
}

float clampedAllocationDip(float wantedDip, float availableDip) noexcept {
  return std::min(std::max(0.0f, wantedDip), std::max(0.0f, availableDip));
}

float ellipsizedPrimaryMinWidthDip(std::wstring_view key, float textScale) noexcept {
  // Estimator conventions (see estimatedCapBlockDip): char widths and
  // the 12 DIP key padding / 6 DIP gap all scale with the factor (AE3);
  // the ellipsis is one label-tier character.
  const float keyW =
      static_cast<float>(key.size()) * kKeyCharDip * textScale +
      scaledHeightDip(12.0f, textScale);
  return std::max(0.0f, keyW + scaledHeightDip(6.0f, textScale) +
                            kLabelCharDip * textScale);
}

float wrapSafetyMarginDip(float textScale) noexcept {
  return scaledHeightDip(kWrapSafetyMarginBaseDip, textScale);
}

BarLayoutDecision decideBarLayout(float listWidthDip, bool wrapped,
                                  float leadingWidthDip,
                                  std::span<const BarCapText> leftCaps,
                                  std::span<const float> leftWidthsDip,
                                  std::span<const BarCapText> rightCaps,
                                  std::span<const float> rightWidthsDip,
                                  float statusWidthDip, float statusFloorDip,
                                  bool hasStatus, float rightReserveDip,
                                  float capGapDip) noexcept {
  // Non-negative guarantee (W9): a bogus caller floor/width can never
  // produce a negative allocation; the tail-aware floor the caller passes
  // is granted whole in the fallback below (primary ellipsizes for it).
  const float wantedStatusDip = std::max(0.0f, statusWidthDip);
  const float floorDip = std::max(0.0f, statusFloorDip);
  BarLayoutDecision decision;
  decision.leftCount = leftCaps.size() < kMaxBarCaps ? leftCaps.size() : kMaxBarCaps;
  decision.rightCount = rightCaps.size() < kMaxBarCaps ? rightCaps.size() : kMaxBarCaps;
  for (std::size_t i = 0; i < decision.leftCount; ++i) decision.leftShown[i] = true;
  for (std::size_t i = 0; i < decision.rightCount; ++i) decision.rightShown[i] = true;

  const auto available = [&]() {
    float leftExtent = leadingWidthDip;
    for (std::size_t i = 0; i < decision.leftCount; ++i) {
      if (decision.leftShown[i]) leftExtent += capWidthAt(leftWidthsDip, i) + capGapDip;
    }
    float rightExtent = 0.0f;
    std::size_t shownRight = 0;
    for (std::size_t i = 0; i < decision.rightCount; ++i) {
      if (!decision.rightShown[i]) continue;
      if (shownRight > 0) rightExtent += capGapDip;
      rightExtent += capWidthAt(rightWidthsDip, i);
      ++shownRight;
    }
    // AC11 B(h): the right reserve is the caller's scaled command-bar
    // margin (base 16 DIP), not a fixed 16 — the painter's right edge
    // sits at that same scaled margin.
    return listWidthDip - std::max(0.0f, rightReserveDip) - capGapDip - leftExtent -
           rightExtent;
  };

  // AE6 stable cap homes: caps compete ONLY with the caps. Yield left
  // caps in rank order (Pin/Details/Complete group, Del, Undo) until
  // the caps fit (AF5: contextual caps yield before destructive/undo);
  // unwrapped, secondary right caps yield next. Wrapped, right caps
  // stay anchored and yielded left caps flow to line 2. The status
  // sentence never enters available() — it owns its own line below.
  // AB3: a rank yields AS A GROUP — the check runs once per rank, so
  // Pin and Details (both rank 1) flow to line 2 together instead of
  // Pin orphaning alone while Details stays on line 1.
  for (int rank = 1; rank <= 4; ++rank) {
    if (available() >= 0.0f) break;
    for (std::size_t i = 0; i < decision.leftCount; ++i) {
      if (leftCaps[i].yieldRank == rank) {
        decision.leftShown[i] = false;
      }
    }
  }
  if (!wrapped) {
    // AW3: right caps yield by explicit rank, not array order - Help gives
    // way first (it is documentation), then Shift+Enter, then Actions, so
    // the primary's verb survives instead of a secondary cap outliving it
    // at the width floor. Rank 0 (the primary) never yields.
    for (int rank = 1; rank <= 3 && available() < 0.0f; ++rank) {
      for (std::size_t i = 1; i < decision.rightCount; ++i) {
        if (rightCaps[i].yieldRank == rank) decision.rightShown[i] = false;
      }
    }
    // Unranked callers keep the old array-order fallback; production
    // always ranks its right caps.
    for (std::size_t i = 1; i < decision.rightCount && available() < 0.0f; ++i) {
      if (rightCaps[i].yieldRank == 0) decision.rightShown[i] = false;
    }
  }
  // Y2: record any left-cap yield so the estimator can wrap on it.
  for (std::size_t i = 0; i < decision.leftCount; ++i) {
    if (!decision.leftShown[i]) decision.leftCapYielded = true;
  }
  // AC6: stabilized line-2 order — yielded caps sorted by yield rank
  // (stable in builder order within a rank), independent of state. The
  // painter and the spoken hints consume this order so a cap kind keeps
  // the same relative line-2 position in every wrapped state.
  for (std::size_t i = 0; i < decision.leftCount; ++i) {
    if (decision.leftShown[i]) continue;
    const int rank = leftCaps[i].yieldRank;
    std::size_t pos = decision.line2Count;
    while (pos > 0 && leftCaps[decision.line2Order[pos - 1]].yieldRank > rank) {
      decision.line2Order[pos] = decision.line2Order[pos - 1];
      --pos;
    }
    decision.line2Order[pos] = i;
    ++decision.line2Count;
  }

  const float room = available();
  // AE6: the primary ellipsizes only when the CAPS alone still overflow
  // after every yield (never because of the status sentence).
  decision.primaryEllipsized = room < 0.0f && decision.rightCount > 0;
  // AE6: the status owns its line below the caps, so it is allocated
  // its wanted width clamped to the full bar width; ellipsized only
  // when the sentence itself is wider than the bar (the renderer
  // middle-shortens it there, remedy tail kept — W1).
  decision.statusOwnLine = hasStatus;
  if (hasStatus) {
    decision.statusAllocatedDip =
        std::min(wantedStatusDip, std::max(0.0f, listWidthDip));
    decision.statusEllipsized = wantedStatusDip > listWidthDip;
  } else {
    decision.statusAllocatedDip = 0.0f;
    decision.statusEllipsized = false;
  }
  (void)floorDip; // AE6: the floor no longer gates caps; kept for API shape.
  // AO9: the second caps line exists only when a cap actually flows to it
  // (shared verdict with barLayoutNeedsWrap); an ellipsized primary alone
  // stays a one-line bar.
  decision.barLines =
      (hasStatus ? 1 : 0) + (barLayoutNeedsWrap(decision) ? 2 : 1);
  return decision;
}

bool commandBarWraps(float listWidthDip, float textScale, bool funnelShown,
                     bool funnelLabelShown,
                     std::span<const BarCapText> leftCaps,
                     std::span<const BarCapText> rightCaps,
                     std::wstring_view status) noexcept {
  float leading = commandBarMarginDip(textScale); // left margin (AB8)
  if (funnelShown) {
    leading += funnelAdvanceDip(textScale);
    if (funnelLabelShown) {
      // The literal "filter" measured 22.1 DIP at 11pt (lowercase, narrow).
      // AW8: the glyph-to-word gap follows the same scaled control gap the
      // painter uses.
      leading += 22.1f * textScale + controlGapDip(textScale);
    }
  }
  std::array<float, kMaxBarCaps> leftWidths{};
  for (std::size_t i = 0; i < leftCaps.size() && i < kMaxBarCaps; ++i) {
    leftWidths[i] = estimatedCapBlockDip(leftCaps[i], textScale);
  }
  std::array<float, kMaxBarCaps> rightWidths{};
  for (std::size_t i = 0; i < rightCaps.size() && i < kMaxBarCaps; ++i) {
    rightWidths[i] = estimatedCapBlockDip(rightCaps[i], textScale);
  }
  // AE6: the estimator decides CAPS ONLY — identical with or without a
  // status sentence (stable homes). The sentence's own line is added
  // by the builder's barLines, not by wrapping the caps.
  (void)status;
  const float statusW = 0.0f;
  const float floorW = 0.0f;
  const float effectiveWidth = listWidthDip;
  const BarLayoutDecision decision =
      decideBarLayout(effectiveWidth, false, leading, leftCaps,
                      std::span<const float>(leftWidths.data(),
                                             leftCaps.size() < kMaxBarCaps ? leftCaps.size()
                                                                            : kMaxBarCaps),
                      rightCaps,
                      std::span<const float>(rightWidths.data(),
                                             rightCaps.size() < kMaxBarCaps ? rightCaps.size()
                                                                             : kMaxBarCaps),
                      statusW, floorW, false,
                      commandBarMarginDip(textScale),
                      commandCapGapDip(textScale));
  // Y2 wrap-on-yield + Z2: the shared needs-wrap verdict (a yielded left
  // cap flows to line 2 when wrapped, so wrap instead of vanishing
  // unwrapped on one line).
  return barLayoutNeedsWrap(decision);
}

bool barLayoutNeedsWrap(const BarLayoutDecision& decision) noexcept {
  // AE6: wrap = caps overflow line 1 ONTO line 2. A primary that ellipsizes
  // shrinks its label on line 1 (AO9: it used to count as a wrap and grow an
  // empty second caps line); only a yielded left cap or a hidden right cap
  // actually flows somewhere else.
  if (decision.leftCapYielded) return true;
  for (std::size_t i = 0; i < decision.rightCount; ++i) {
    if (!decision.rightShown[i]) return true;
  }
  return false;
}

bool wrapVerdictMismatch(bool heightWrapped, bool drawnWrapped) noexcept {
  return heightWrapped != drawnWrapped;
}

int modePillAt(float xDip, float yDip, float pillTopDip, float pillHeightDip,
               std::span<const ModePillHit> pills) noexcept {
  if (yDip < pillTopDip || yDip >= pillTopDip + pillHeightDip) return -1;
  for (const ModePillHit& pill : pills) {
    if (xDip >= pill.left && xDip < pill.left + pill.width) return pill.mode;
  }
  return -1;
}

HitRect expandedHitRect(float left, float top, float width, float height,
                        float minTargetDip) noexcept {
  if (width < minTargetDip) {
    left -= (minTargetDip - width) * 0.5f;
    width = minTargetDip;
  }
  if (height < minTargetDip) {
    top -= (minTargetDip - height) * 0.5f;
    height = minTargetDip;
  }
  return HitRect{left, top, width, height};
}

float filterClearLeftDip(float textRightDip, float slotLeftDip,
                         float clearWidthDip, float gapDip) noexcept {
  // AU2: beside the filter text when it fits, else pinned just left of the slots.
  const float besideText = textRightDip + gapDip;
  const float beforeSlots = slotLeftDip - gapDip - clearWidthDip;
  return std::min(besideText, beforeSlots);
}

namespace {
// AP6: shared geometry of the content-aware thumb (rows plus header bands).
struct ThumbContentMetrics {
    bool valid = false;
    float maxTopDip = 0.0f;
    float heightDip = 0.0f;
    float travelDip = 0.0f;
};

ThumbContentMetrics thumbContentMetrics(std::size_t totalRows,
                                        std::size_t visibleRows,
                                        float trackHeightDip,
                                        const ThumbContentLayout& content) noexcept {
    constexpr float kMinThumbHeightDip = 8.0f;
    ThumbContentMetrics out;
    if (totalRows == 0 || visibleRows == 0 || visibleRows >= totalRows ||
        trackHeightDip <= 0.0f || content.rowHeightDip <= 0.0f) {
        return out;
    }
    const float totalDip =
        static_cast<float>(totalRows) * content.rowHeightDip +
        static_cast<float>(content.headersTotal) * content.headerHeightDip;
    const float visibleDip =
        static_cast<float>(visibleRows) * content.rowHeightDip +
        static_cast<float>(content.headersVisible) * content.headerHeightDip;
    if (totalDip <= 0.0f || visibleDip <= 0.0f) return out;
    float height = trackHeightDip * (visibleDip / totalDip);
    if (height < kMinThumbHeightDip) height = kMinThumbHeightDip;
    if (height > trackHeightDip) height = trackHeightDip;
    out.valid = true;
    out.maxTopDip = totalDip - visibleDip;
    out.heightDip = height;
    out.travelDip = trackHeightDip - height;
    return out;
}
} // namespace

ScrollThumbGeometry listScrollThumb(std::size_t totalRows, std::size_t visibleRows,
                                    std::size_t scrollOffset,
                                    float trackHeightDip) noexcept {
  // AP6: the row-only contract is the content mapping with one DIP per row
  // and no header bands.
  return listScrollThumbInContent(totalRows, visibleRows, scrollOffset,
                                  trackHeightDip,
                                  ThumbContentLayout{1.0f, 0.0f, 0, 0, 0});
}

ScrollThumbGeometry listScrollThumbInContent(
    std::size_t totalRows, std::size_t visibleRows, std::size_t scrollOffset,
    float trackHeightDip, const ThumbContentLayout& content) noexcept {
  const ThumbContentMetrics metrics =
      thumbContentMetrics(totalRows, visibleRows, trackHeightDip, content);
  if (!metrics.valid) return {};
  const float topDip =
      static_cast<float>(scrollOffset) * content.rowHeightDip +
      static_cast<float>(content.headersBefore) * content.headerHeightDip;
  const float clampedTop = std::clamp(topDip, 0.0f, metrics.maxTopDip);
  const float fraction =
      metrics.maxTopDip > 0.0f ? clampedTop / metrics.maxTopDip : 0.0f;
  ScrollThumbGeometry geometry{true, metrics.travelDip * fraction,
                               metrics.heightDip};
  if (metrics.travelDip > 0.0f && content.rowHeightDip > 0.0f) {
    geometry.rowsPerDip =
        metrics.maxTopDip / (metrics.travelDip * content.rowHeightDip);
    geometry.rowBiasDip =
        -static_cast<float>(content.headersBefore) * content.headerHeightDip /
        content.rowHeightDip;
  }
  return geometry;
}

ScrollThumbGeometry scrollThumbForBands(float totalContentDip,
                                        float visibleContentDip,
                                        float offsetContentDip,
                                        float trackHeightDip) noexcept {
  constexpr float kMinThumbHeightDip = 8.0f;
  if (totalContentDip <= 0.0f || visibleContentDip <= 0.0f ||
      visibleContentDip >= totalContentDip || trackHeightDip <= 0.0f) {
    return {};
  }
  const float maxTopDip = totalContentDip - visibleContentDip;
  float height = trackHeightDip * (visibleContentDip / totalContentDip);
  if (height < kMinThumbHeightDip) height = kMinThumbHeightDip;
  if (height > trackHeightDip) height = trackHeightDip;
  const float travelDip = trackHeightDip - height;
  const float clampedTop = std::clamp(offsetContentDip, 0.0f, maxTopDip);
  const float fraction = maxTopDip > 0.0f ? clampedTop / maxTopDip : 0.0f;
  return ScrollThumbGeometry{true, travelDip * fraction, height};
}

std::size_t scrollOffsetForThumbTop(std::size_t totalRows, std::size_t visibleRows,
                                    float thumbTopDip, float trackHeightDip) noexcept {
  constexpr float kMinThumbHeightDip = 8.0f;
  if (totalRows == 0 || visibleRows == 0 || visibleRows >= totalRows ||
      trackHeightDip <= 0.0f) {
    return 0;
  }
  const float total = static_cast<float>(totalRows);
  const float visible = static_cast<float>(visibleRows);
  float height = trackHeightDip * (visible / total);
  if (height < kMinThumbHeightDip) height = kMinThumbHeightDip;
  if (height > trackHeightDip) height = trackHeightDip;
  const float travel = trackHeightDip - height;
  const std::size_t maxOffset = totalRows - visibleRows;
  if (travel <= 0.0f) return 0;
  float fraction = thumbTopDip / travel;
  if (fraction < 0.0f) fraction = 0.0f;
  if (fraction > 1.0f) fraction = 1.0f;
  const std::size_t offset = static_cast<std::size_t>(
      std::lround(fraction * static_cast<float>(maxOffset)));
  return offset < maxOffset ? offset : maxOffset;
}

std::size_t scrollOffsetForThumbLinear(std::size_t totalRows,
                                       std::size_t visibleRows,
                                       float thumbTopDip, float rowsPerDip,
                                       float rowBiasDip) noexcept {
  if (totalRows == 0 || visibleRows == 0 || visibleRows >= totalRows ||
      rowsPerDip <= 0.0f) {
    return 0;
  }
  if (thumbTopDip < 0.0f) thumbTopDip = 0.0f;
  const float topDip = thumbTopDip * rowsPerDip + rowBiasDip;
  if (topDip <= 0.0f) return 0;
  const std::size_t offset =
      static_cast<std::size_t>(std::lround(topDip));
  const std::size_t maxOffset = totalRows - visibleRows;
  return offset < maxOffset ? offset : maxOffset;
}

std::size_t wheelScrollOffset(std::size_t totalRows, std::size_t visibleRows,
                              std::size_t scrollOffset, int notches) noexcept {
  if (totalRows == 0 || visibleRows == 0 || visibleRows >= totalRows) return 0;
  const std::int64_t maxOffset = static_cast<std::int64_t>(totalRows - visibleRows);
  const std::int64_t next = static_cast<std::int64_t>(scrollOffset) + notches;
  if (next < 0) return 0;
  if (next > maxOffset) return static_cast<std::size_t>(maxOffset);
  return static_cast<std::size_t>(next);
}

std::size_t ensureSelectionVisible(std::size_t selected, std::size_t scrollOffset,
                                   std::size_t visibleRows,
                                   std::size_t totalRows) noexcept {
  const std::size_t maxOffset =
      totalRows > visibleRows ? totalRows - visibleRows : 0;
  std::size_t offset = scrollOffset < maxOffset ? scrollOffset : maxOffset;
  if (selected < offset) {
    offset = selected;
  } else if (visibleRows > 0 && selected >= offset + visibleRows) {
    offset = selected - visibleRows + 1;
  }
  return offset;
}

int moreMenuRowAtPoint(float xDip, float yDip, float listWidthDip, std::size_t rowCount,
                       float searchHeightDip, float menuRowHeightDip,
                       float headerHeightDip, float topGapDip,
                       float rowPaddingDip, std::size_t scrollOffset,
                       std::size_t visibleCount,
                       std::span<const bool> headerFlags,
                       float captionRowHeightDip, float sideMarginDip) noexcept {
  constexpr float kMenuRowInsetDip = 4.0f;
  constexpr float kMenuRowBottomInsetDip = 2.0f;
  if (rowCount == 0) return -1;
  // AY5: one side margin from the popup edge (the painter's scaled
  // commandBarMarginDip), so the card and its hit bands agree with the bar.
  const float menuWidth = listWidthDip - 2.0f * sideMarginDip;
  const float left = sideMarginDip + kMenuRowInsetDip;
  const float right = sideMarginDip + menuWidth - kMenuRowInsetDip;
  if (xDip < left || xDip >= right) return -1;
  // AC10/AD10: no fixed row-count cap — the help list hit-tests by the
  // same geometry as the action lists. AD10: `scrollOffset` is the menu
  // viewport's first absolute row; drawn row i is absolute offset+i, and
  // a point past the last absolute row hits nothing. AE10: the loop is
  // bounded to the PAINTED slice (`visibleCount` rows from the offset),
  // so a point below the last drawn row never resolves to an undrawn
  // action — the same bound the painter and the AT rects use.
  const float top = searchHeightDip + topGapDip + headerHeightDip + rowPaddingDip;
  const std::size_t painted =
      visibleCount < rowCount ? visibleCount : rowCount;
  float rowTop = top;
  for (std::size_t i = 0; i < painted; ++i) {
    const std::size_t absolute = scrollOffset + i;
    // AS1: each row's band comes from the shared height source (a caption is
    // compact), so a point maps to the row actually painted under it.
    const bool header =
        absolute < headerFlags.size() && headerFlags[absolute];
    const float h = header && captionRowHeightDip > 0.0f
                        ? captionRowHeightDip
                        : menuRowHeightDip;
    if (yDip >= rowTop && yDip < rowTop + h - kMenuRowBottomInsetDip) {
      return absolute < rowCount ? static_cast<int>(absolute) : -1;
    }
    rowTop += h;
  }
  return -1;
}

std::size_t menuVisibleRowCount(float availableDip, float rowHeightDip,
                                std::size_t totalRows) noexcept {
  if (totalRows == 0) return 0;
  if (rowHeightDip <= 0.0f || availableDip <= 0.0f) {
    // Degenerate height: no constraint when the row height is bogus; a
    // zero-height band still shows one row (never an invisible menu).
    if (rowHeightDip <= 0.0f) return totalRows;
    return 1;
  }
  const std::size_t fit =
      static_cast<std::size_t>(availableDip / rowHeightDip);
  if (fit == 0) return 1;
  return fit < totalRows ? fit : totalRows;
}

int clampToWorkAreaDip(int desiredDip, int workAreaDip) noexcept {
  if (workAreaDip <= 0) return desiredDip;
  return desiredDip < workAreaDip ? desiredDip : workAreaDip;
}

// AE3: rows that fit the work area once the fixed bands (search row,
// section headers, command bar) are reserved — the list twin of
// menuVisibleRowCount. No live window (workAreaDip <= 0) or a
// degenerate row height means unbounded (wanted). At least one row
// whenever rows were wanted (the empty state still occupies one).
std::size_t rowsFittingWorkArea(float workAreaDip, float fixedDip,
                                float rowHeightDip,
                                std::size_t wanted) noexcept {
  if (wanted == 0 || workAreaDip <= 0.0f || rowHeightDip <= 0.0f) return wanted;
  const float avail = workAreaDip - fixedDip;
  if (avail <= 0.0f) return 1;
  const std::size_t fit = static_cast<std::size_t>(avail / rowHeightDip);
  const std::size_t bounded = fit < 1 ? 1 : fit;
  return bounded < wanted ? bounded : wanted;
}

// AE10: is `selected` inside the painted menu viewport slice? Enter on
// an offscreen selection scrolls first (the list's AA4 funnel) instead
// of executing an undrawn action blind.
bool menuSelectionInViewport(std::size_t selected, std::size_t scrollOffset,
                             std::size_t visibleCount) noexcept {
  return visibleCount > 0 && selected >= scrollOffset &&
         selected - scrollOffset < visibleCount;
}

std::size_t menuVisibleCountFromBarLines(float workDip, float textScale,
                                         bool namesItem, float barLines,
                                         std::size_t totalRows,
                                         bool help,
                                         std::span<const bool> headerFlags,
                                         std::size_t firstRow) noexcept {
  // AS1: mixed row heights (help captions are compact), all from the one
  // menuRowHeightDip source the painter and hit-testing use.
  const float fixed = searchRowHeightDip(textScale) + menuTopGapDip(textScale) +
                      (namesItem ? sectionHeaderHeightDip(textScale) : 0.0f) +
                      menuCardPaddingDip(textScale) +
                      commandBarHeightDip(textScale) * barLines;
  if (workDip <= 0.0f) return totalRows;
  const float available = std::max(0.0f, workDip - fixed);
  return menuVisibleMixedRowCount(available, textScale, help, headerFlags,
                                  firstRow, totalRows);
}

bool menuSelectionOffscreen(bool menuOpen, std::size_t totalRows,
                            std::size_t selected, std::size_t scrollOffset,
                            std::size_t visibleCount) noexcept {
  return menuOpen && totalRows > 0 && selected < totalRows &&
         !menuSelectionInViewport(selected, scrollOffset, visibleCount);
}

std::size_t frequentRowCount(std::span<const std::uint32_t> launchCounts) noexcept {
  std::size_t count = 0;
  for (const std::uint32_t launchCount : launchCounts) {
    if (launchCount == 0) break;
    ++count;
  }
  return count;
}

std::size_t countLeadingLaunched(
    std::span<const std::uint32_t> absoluteLaunchCounts) noexcept {
  // Y3: the same leading-run rule, over the absolute list from index 0.
  return frequentRowCount(absoluteLaunchCounts);
}

std::size_t selectionFollowingCapture(
    std::span<const std::size_t> resultEntryIndices, bool hadSelection,
    std::size_t previousEntryIndex) noexcept {
  if (!hadSelection) return 0;
  for (std::size_t i = 0; i < resultEntryIndices.size(); ++i) {
    if (resultEntryIndices[i] == previousEntryIndex) return i;
  }
  return 0;
}

std::size_t selectionFollowingEntryKey(
    std::span<const std::wstring_view> resultKeys, bool hadSelection,
    std::wstring_view previousKey) noexcept {
  if (!hadSelection || previousKey.empty()) return 0;
  for (std::size_t i = 0; i < resultKeys.size(); ++i) {
    if (resultKeys[i] == previousKey) return i;
  }
  return 0;
}

float clampedDetailsScrollDip(float wantedDip, float maxDip) noexcept {
  return std::clamp(wantedDip, 0.0f, std::max(0.0f, maxDip));
}

float snappedDetailsScrollDip(float scrollDip, float lineHeightDip,
                              float maxDip) noexcept {
  const float clamped = clampedDetailsScrollDip(scrollDip, maxDip);
  if (!(lineHeightDip > 0.0f) || !(maxDip > 0.0f) || clamped >= maxDip) {
    return clamped;
  }
  const float lines = clamped / lineHeightDip;
  return std::floor(lines) * lineHeightDip;
}

std::wstring hoveredCapLabel(std::wstring_view label, bool actingOnHovered) {
  std::wstring out(label);
  if (actingOnHovered && !label.empty()) out += L" (hovered)";
  return out;
}

bool deleteCapIsEntryLabel(std::wstring_view label) noexcept {
  constexpr std::wstring_view kEntry = L" Delete";
  constexpr std::wstring_view kEntryHovered = L" Delete (hovered)";
  return label == kEntry || label == kEntryHovered;
}

float detailsScrollForThumbTop(float thumbTopDip, float trackHeightDip,
                               float thumbHeightDip, float maxScrollDip) noexcept {
  const float travel = trackHeightDip - thumbHeightDip;
  if (!(travel > 0.0f) || !(maxScrollDip > 0.0f)) return 0.0f;
  const float fraction = std::clamp(thumbTopDip / travel, 0.0f, 1.0f);
  return fraction * maxScrollDip;
}

float detailsKeyboardScrollStepDip() noexcept {
  return 240.0f; // 5 wheel notches of 48 DIP (the wheel step)
}

float detailsKeyboardScrollDip(float currentDip, float maxDip, int direction) noexcept {
  const float delta = direction < 0 ? -detailsKeyboardScrollStepDip()
                                    : detailsKeyboardScrollStepDip();
  return clampedDetailsScrollDip(currentDip + delta, maxDip);
}

float searchTextColumnDip(float textScale) noexcept {
  // AO20: 16 DIP gap + scaled glyph box + 16 DIP gap = scaled 52 DIP base,
  // which already contains both gaps and the box; the old extra glyph-box
  // growth past 20 DIP double-counted the box at factors > 1.
  return scaledHeightDip(52.0f, textScale);
}

float resultTileLeftDip(float textScale) noexcept {
  return scaledHeightDip(24.0f, textScale);
}

float resultRowRightInsetDip(float textScale) noexcept {
  return scaledHeightDip(kResultRowRightInsetDip, textScale);
}

float commandBarMarginDip(float textScale) noexcept {
  return scaledHeightDip(16.0f, textScale);
}

SnappedHairlineDip snapHairline(float edgeDip, float dpiScale) noexcept {
  // AY7: round the leading edge to a device-pixel boundary and give the rule
  // a whole number of device pixels, so a 1 DIP separator stays crisp at
  // fractional DPI (150% = 1.5 px per DIP) instead of straddling two pixels.
  if (!(dpiScale > 0.0f)) return SnappedHairlineDip{edgeDip, 1.0f};
  const float startPx = std::round(edgeDip * dpiScale);
  const float thicknessPx = std::max(1.0f, std::round(dpiScale));
  return SnappedHairlineDip{startPx / dpiScale, thicknessPx / dpiScale};
}

float controlGapDip(float textScale) noexcept {
  // AW8: the one gap between neighbouring search-row controls (clear box,
  // pills, Tab hint) and between the funnel glyph and its spelled-out word.
  // The pill insets and keycap paddings beside it already scale, so a fixed
  // 8 DIP left the controls touching at 2x.
  return scaledHeightDip(8.0f, textScale);
}

float commandCapGapDip(float textScale) noexcept {
  // AW8: the inter-cap gap of the command bar. The shared decision and every
  // painter advance must use this one value - a fixed 12 DIP at a scaled
  // factor under-budgeted the bar, so the wrap verdict stopped matching the
  // drawn caps.
  return scaledHeightDip(12.0f, textScale);
}

float pillMeasureBoxDip(float textScale) noexcept {
  return scaledHeightDip(120.0f, textScale);
}

float keycapMeasureBoxDip(float textScale) noexcept {
  return scaledHeightDip(160.0f, textScale);
}

float commandCapKeyMeasureDip(float textScale) noexcept {
  return scaledHeightDip(320.0f, textScale);
}

float commandCapLabelMeasureDip(float textScale) noexcept {
  return scaledHeightDip(300.0f, textScale);
}

float headerTextIndentDip(float textScale) noexcept {
  return scaledHeightDip(28.0f, textScale);
}

bool detailsFooterStacksColumns(float contentWidthDip) noexcept {
  // 180 DIP: below it the 45/55% columns leave <81 DIP each — less than
  // a timestamp needs — so line 1 carries the type alone and line 2 the
  // copied time with the char count (render).
  return contentWidthDip > 0.0f && contentWidthDip < 180.0f;
}

bool isWhitespaceOnlyText(std::wstring_view text) noexcept {
  for (const wchar_t ch : text) {
    if (ch != L' ' && ch != L'\t' && ch != L'\r' && ch != L'\n') return false;
  }
  return true;
}

std::wstring charCountLabel(std::size_t count) {
  if (count == 1) return L"1 char";
  return std::to_wstring(count) + L" chars";
}

AtPointTarget atPointTarget(const AtPointBands& bands) noexcept {
  const float totalWidthDip = bands.listWidthDip + bands.paneWidthDip;
  // Outside the window on either edge (Y4b): Root, never a row/pane hit.
  if (totalWidthDip <= 0.0f || bands.xDip < 0.0f || bands.yDip < 0.0f ||
      bands.xDip >= totalWidthDip) {
    return AtPointTarget::Root;
  }
  // Z8.4/K4: below the window bottom is outside too (both APIs' Root
  // entry), never the pane's selected row or a row band. A zero bottom
  // means the caller supplied no live geometry: unbounded, as before.
  if (bands.windowHeightDip > 0.0f && bands.yDip >= bands.windowHeightDip) {
    return AtPointTarget::Root;
  }
  // AR6: the search row is the popup's top band and spans the full width
  // (the details pane starts below it), so any x in that band is Search.
  if (bands.yDip < bands.searchHeightDip) {
    return AtPointTarget::Search;
  }
  // Y4d: the empty-state label sits inside the Results rect; its points
  // are the Root's, not an (empty) Results child's.
  if (bands.emptyState) return AtPointTarget::Root;
  // Y4a: pane -> selected row with no visibility gate — the pane shows
  // an offscreen selection by design. Menu-closed only (W6).
  if (!bands.menuOpen && bands.detailsShown && bands.hasSelection &&
      bands.xDip > bands.listWidthDip) {
    return AtPointTarget::PaneDisplayedRow;
  }
  return AtPointTarget::Other;
}

int resultRowAtY(float yDip, std::size_t rowCount,
                 std::span<const std::size_t> headerRows, float searchHeightDip,
                 float headerHeightDip, float rowHeightDip) noexcept {
  if (rowCount == 0 || yDip < searchHeightDip) return -1;
  float y = searchHeightDip;
  std::size_t nextHeader = 0;
  for (std::size_t row = 0; row < rowCount; ++row) {
    if (nextHeader < headerRows.size() && headerRows[nextHeader] == row) {
      y += headerHeightDip;
      ++nextHeader;
      if (yDip < y) return -1;  // the point sits in the header band
    }
    if (yDip < y + rowHeightDip) return static_cast<int>(row);
    y += rowHeightDip;
  }
  return -1;
}

namespace {

// Z8.6: does section `i` intersect the drawn window? Its rows span
// [firstRows[i], firstRows[i+1]) (to the end for the last section), so it
// intersects iff it starts inside the window or contains its first row.
bool sectionIntersectsWindow(std::span<const std::size_t> firstRows, std::size_t i,
                             std::size_t scrollOffset, std::size_t visibleCount) noexcept {
  if (visibleCount == 0 || i >= firstRows.size()) return false;
  if (firstRows[i] >= scrollOffset + visibleCount) return false;
  if (i + 1 < firstRows.size() && firstRows[i + 1] <= scrollOffset) return false;
  return true;
}

// Rebased header position within the window: a section that starts above
// the window pins its header at the top (visible row 0).
std::size_t rebasedHeaderRow(std::size_t firstRow, std::size_t scrollOffset) noexcept {
  return firstRow >= scrollOffset ? firstRow - scrollOffset : 0;
}

} // namespace

std::size_t visibleSectionHeaderCount(std::span<const std::size_t> firstRows,
                                      std::size_t scrollOffset,
                                      std::size_t visibleCount) noexcept {
  std::size_t count = 0;
  for (std::size_t i = 0; i < firstRows.size(); ++i) {
    if (sectionIntersectsWindow(firstRows, i, scrollOffset, visibleCount)) {
      ++count;
    }
  }
  return count;
}

std::size_t visibleSectionHeaderRows(std::span<const std::size_t> firstRows,
                                     std::size_t scrollOffset,
                                     std::size_t visibleCount,
                                     std::span<std::size_t> outRebased) noexcept {
  std::size_t written = 0;
  for (std::size_t i = 0; i < firstRows.size(); ++i) {
    if (!sectionIntersectsWindow(firstRows, i, scrollOffset, visibleCount)) continue;
    const std::size_t rebased = rebasedHeaderRow(firstRows[i], scrollOffset);
    if (rebased < visibleCount && written < outRebased.size()) {
      outRebased[written++] = rebased;
    }
  }
  return written;
}

std::size_t sectionHeadersAboveRow(std::span<const std::size_t> firstRows,
                                   std::size_t scrollOffset,
                                   std::size_t visibleIndex) noexcept {
  std::size_t count = 0;
  for (std::size_t i = 0; i < firstRows.size(); ++i) {
    const std::size_t firstRow = firstRows[i];
    std::size_t pos = 0;
    if (firstRow >= scrollOffset) {
      pos = firstRow - scrollOffset;
    } else {
      // Above the window: only the section containing the first visible
      // row contributes (pinned at rebased 0); earlier sections are gone.
      if (i + 1 < firstRows.size() && firstRows[i + 1] <= scrollOffset) continue;
      pos = 0;
    }
    if (pos <= visibleIndex) ++count;
  }
  return count;
}

std::wstring_view ghostSuffix(std::wstring_view title, std::wstring_view query) noexcept {
  if (query.empty()) return {};
  std::size_t last = 0;
  std::size_t queryIndex = 0;
  for (std::size_t i = 0; i < title.size() && queryIndex < query.size(); ++i) {
    if (fuzzy::Fold(title[i]) == fuzzy::Fold(query[queryIndex])) {
      last = i;
      ++queryIndex;
    }
  }
  if (queryIndex != query.size() || last + 1 >= title.size()) return {};
  return title.substr(last + 1);
}

bool ghostVisible(std::wstring_view ghost, std::wstring_view query, std::size_t caret,
                  bool selectionCollapsed) noexcept {
  return !ghost.empty() && !query.empty() && selectionCollapsed && caret == query.size();
}

bool tryAcceptGhost(input::TextBuffer& text, std::wstring_view completion) noexcept {
  if (completion.empty() || text.hasSelection() || text.caret() != text.value().size()) return false;
  // AF11(vi): push an undo step first so Ctrl+Z reverts the completion
  // (assign alone would clear the stacks and destroy text-undo).
  text.assignPushingUndo(completion);
  return true;
}

float titleWidthReservingTimestampDip(float baseTitleWidthDip,
                                      float timestampWidthDip,
                                      bool timestampOnTitleLine,
                                      float textScale) noexcept {
  // AX5: the gap scales with the text factor like the stamp, pin and every
  // neighbouring measure (a fixed 8 DIP read cramped at 200% text).
  const float reserve =
      (timestampOnTitleLine && timestampWidthDip > 0.0f)
          ? timestampWidthDip + scaledHeightDip(kTimestampTitleGapDip, textScale)
          : 0.0f;
  return std::max(1.0f, baseTitleWidthDip - reserve);
}

TimestampColumn timestampColumnLayout(float titleLeftDip, float stampRightDip,
                                      float stampWidthDip,
                                      float textScale) noexcept {
  // The same minimal title run pinMarkerLayout keeps (32 DIP at factor
  // 1.0), plus the title/stamp gap.
  const float kMinTitleWidthDip = 32.0f * textScale;
  const float availableDip = stampRightDip - titleLeftDip;
  const float maxStampDip =
      std::max(0.0f, availableDip - kMinTitleWidthDip -
                        scaledHeightDip(kTimestampTitleGapDip, textScale));
  TimestampColumn column;
  column.widthDip = std::min(std::max(0.0f, stampWidthDip), maxStampDip);
  column.xDip = std::max(titleLeftDip, stampRightDip - column.widthDip);
  return column;
}

PinMarker pinMarkerLayout(float listWidthDip, float titleLeftDip,
                          float textScale) noexcept {
  const float kMarkerSizeDip = pinMarkerWidthDip(textScale);
  const float kTitleGapDip = scaledHeightDip(8.0f, textScale);
  // The marker also carries the pinned state the Pin/Unpin cap names, so
  // it yields only when the title cannot keep even a minimal run (32 DIP,
  // a few characters before the tail-ellipsis) — not vanished at 80 DIP
  // while the cap still says Unpin. AQ12: the floor scales with the text
  // factor like every other title measure, or at 2x it demanded half the
  // title run it does at 1x.
  const float kMinTitleWidthDip = 32.0f * textScale;

  const float left = listWidthDip - resultRowRightInsetDip(textScale) - kMarkerSizeDip;
  const float titleRight = left - kTitleGapDip;
  if (titleRight < titleLeftDip + kMinTitleWidthDip) return {};
  return {left, kMarkerSizeDip, titleRight};
}

float pinLeftBesideStampDip(float stampLeftDip, float markerWidthDip,
                            float titleLeftDip, float textScale) noexcept {
  // AW1: when the pin shares the title line with the timestamp (AU13) it
  // sits just left of it. The stamp's own cap and the pin's floor each pass
  // alone, but together (320 DIP at 2x text) they could leave the title a
  // single glyph. The pin is the marker, not content: when the title run
  // before it would fall below the same 32 DIP * factor minimum, it drops
  // (returns 0) instead of crushing the title. AX5: the title gap scales
  // with the text factor like the marker.
  const float kTitleGapDip = scaledHeightDip(8.0f, textScale);
  const float left = stampLeftDip - kTitleGapDip - markerWidthDip;
  if (left - kTitleGapDip - titleLeftDip < 32.0f * textScale) return 0.0f;
  return left;
}

int interpolateHeight(int fromDip, int toDip, float progress) noexcept {
  return fromDip + static_cast<int>(std::lround((toDip - fromDip) * progress));
}

bool motionAllowed(bool configAnimations, bool clientAreaAnimations) noexcept {
  return configAnimations && clientAreaAnimations;
}

wchar_t letterTileInitial(std::wstring_view name) noexcept {
  for (wchar_t ch : name) {
    if (std::iswspace(static_cast<wint_t>(ch)) != 0) continue;
    const wint_t upper = std::towupper(static_cast<wint_t>(ch));
    return upper == WEOF ? ch : static_cast<wchar_t>(upper);
  }
  return L'?';
}

}  // namespace tapir::popup
