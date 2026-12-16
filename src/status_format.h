#pragma once

#include "paste_flow.h"

#include <cstddef>
#include <string>
#include <string_view>

namespace tapir::status {

// The visible half of the status sentences below. `paste::failureText`
// stays the log format (`tapir: paste failed - <reason>`); these strings
// are what the command bar shows: one short sentence, no codes, no paths.
// Failure and did-nothing sentences carry a leading ✕ marker (see the
// did-nothing group below); successes and the clear-all arm prompt do
// not, so severity reads at a glance. A failure is never silent: the same
// event writes the log line and sets the status line, and the line
// clears via clearStatus on query-changing edits (typing,
// Backspace/Delete repairs, ghost completion), mode switch, Esc-clear
// or hide.
std::wstring pasteFailure(paste::Failure failure);

// ShellExecuteEx refused, or the launch target went away between index and
// click. Deliberately vague: the reason is in the log as the Win32 error.
std::wstring launchFailure();
// Per-cause launch failures (the detailed reason stays in the log):
// the target is gone (file-not-found family) vs the shell refused it.
std::wstring launchFailureGone();
std::wstring launchFailureRefused();

// Past-tense confirmation for a clipboard removal, shown through the same
// status line as the failures above. `deletedEntry` names the removed entry
// by its preview, truncated to one short line, and carries the undo hint
// (a snapshot always exists after one of these); `clearedUnpinned` names how
// many entries a clear-all removed. Empty when nothing was removed.
// AB4: `textUndoNext` follows the popup::undoCapLabel/ctrlZAction truth
// table — while a text-undo step would be consumed first, the tail says
// "(Ctrl+Z undo text first)" instead of the static "(Ctrl+Z to undo)".
std::wstring deletedEntry(std::wstring_view preview, bool textUndoNext = false);
std::wstring clearedUnpinned(std::size_t removed, bool textUndoNext = false);
// AB5: scroll-first Enter confirmation (`Scrolled to '<name>' — Enter
// again to paste/open`), name truncated at 24 chars like the offscreen
// label; unnamed when the name is empty. AC11 B(e): the copy-only path
// (Shift+Enter / Copy cap, which routes through the same scroll-first
// funnel) names its own verb — `copy` — instead of `paste`.
std::wstring scrolledToEntry(std::wstring_view name, bool appsMode, bool copyOnly = false);
// AM14: the More-menu twin of scrolledToEntry - the first Enter on an
// offscreen menu highlight only scrolls it into view (AE10), and this
// sentence confirms it, naming the item like the list path does. The
// verb stays generic ("press Enter again") because the highlighted
// row's own action (run it / close the help list) is what runs next.
std::wstring scrolledToMenuItem(std::wstring_view label);

// The matching undo confirmations (`Restored …`), same truncation and
// counting as the deletion forms, without the hint. Empty when nothing was
// restored.
std::wstring restoredEntry(std::wstring_view preview);
std::wstring restoredCleared(std::size_t restored);

// Pin-toggle confirmations, same quoted-preview truncation: `Pinned "…"`,
// `Unpinned "…"`.
std::wstring pinnedEntry(std::wstring_view preview);
std::wstring unpinnedEntry(std::wstring_view preview);

// Actions that used to be silent, now one short sentence each through the
// same status line: Shift+Enter has no Apps-mode action, a pin was refused
// because the pinned-size budget (ADR-0005) is full, a clipboard write was
// refused, and Ctrl+Z had no deletion to undo. Failure sentences that
// state a cause append the next action after an em dash, kept within the
// one line the command bar can show; the did-nothing / unavailable-in-mode
// family (`Nothing…`, `Ctrl+P/Ctrl+Z/Shift+Enter is unavailable…`,
// `No action matches the filter`) deliberately carries NO em-dash
// prescription — there is no next action to prescribe. `nothingSelected` covers a
// menu action invoked with no row selected.
std::wstring shiftEnterUnavailableOnApps();
std::wstring pinSizeLimitReached();
std::wstring copyFailure();
// AE9 uniform severity rule: ✕ marks a FAILED INVOCATION — the action
// could not be performed (a failure with a remedy, a chord unavailable
// in this mode/context, or nothing to act on). Plain sentences are
// notices: confirmations, prompts, cancellations, and no-op location
// explanations (`Nothing after the cursor`). The did-nothing "Nothing…"
// family (selected/copy/cut/to-undo) and the mode-unavailable notices
// carry ✕ via `failureSentence`, so the accent failure color selected
// by the ✕ prefix at draw covers them too.
// AE12: Ctrl+V found no usable clipboard text (locked, or no
// CF_UNICODETEXT) — the edit is a no-op and this sentence says why.
std::wstring pasteUnavailable();
// AF11(iii): Ctrl+V with a present-but-empty clipboard text while a
// selection is live — replacing would silently delete the selection,
// so the edit is a no-op and this plain notice says why (no ✕, like
// nothingAfterCursor: a no-op location explanation, not a failure).
std::wstring clipboardEmpty();
// AE13: a copy exceeded the per-entry cap and was not saved.
std::wstring copyTooLarge();
// AH6: a non-text copy (image, files) was not saved - one plain notice per
// run, never for privacy-blocked copies.
std::wstring nonTextCopySkipped();
// AD2: Delete at the caret end of a non-empty query deleted nothing.
// A notice (no ✕), like the capture-invalidation sentence.
std::wstring nothingAfterCursor();
// AD6: Ctrl+D (and the details toggle) is Clipboard-only. In Apps the
// chord is unavailable in this mode, so under the AE9 rule it carries
// ✕ like pinUnavailableOnApps; the menu-open form mirrors it.
std::wstring detailsClipboardOnly();
std::wstring detailsUnavailableInMenu();
// AD11: typing disarmed a live clear-all arm.
std::wstring clearAllCancelled();
std::wstring nothingToUndo();
std::wstring nothingSelected();
std::wstring nothingToCopy();
std::wstring nothingToCut();
std::wstring pinUnavailableOnApps();
std::wstring pinUnavailableInMenu();
std::wstring ctrlZUnavailableOnApps();
std::wstring ctrlZUnavailableInMenu();
// Menu Enter with a filter that matched no actions (the selection exists;
// the filter is what came up empty).
std::wstring noActionMatchesFilter();
// Menu Enter with no actions at all and no filter typed (e.g. the
// Apps empty state, whose menu lists no actions) - distinct from the
// filter-matched-nothing sentence above.
std::wstring noActionsAvailable();
// AG8g: pure context notice - a chord unavailable in this mode/context or
// nothing to act on (`Nothing ...`, `No action ...`, unavailable-in-mode).
// These explain the current context, not a failed operation with a remedy,
// so an unrelated edit clears them like any plain notice. Exact
// comparisons against the generators above keep the class in sync with
// the wording. Undo-promising and remedy-bearing failures are NOT
// context notices and persist (popup::statusPersistence).
bool isContextNotice(std::wstring_view sentence);
// Z4: replacing sentence when a clipboard capture invalidates the undo
// snapshot a live "(Ctrl+Z to undo)" promise depended on.
std::wstring undoInvalidatedByCapture();
// Failure sentences for the remaining silent paths, same cause +
// prescription shape as the failure sentences above: a paste with no
// item selected, a refused removal, and a clear-all with nothing
// unpinned to remove.
std::wstring pasteNothingSelected();
std::wstring deleteFailure();
std::wstring clearUnpinnedFailure();
// Clear-all arm prompt (first invocation): a plain confirmation prompt,
// deliberately unmarked — neither a failure nor a success. The count
// abbreviates above 9999 ("12k+") so the sentence stays inside the
// one-line budget at any history size.
std::wstring clearAllArmSentence(std::size_t unpinnedCount);
// Confirm-cap label while armed (leading space per the label convention):
// ` Delete all (N)` with the same >9999 abbreviation as the arm prompt,
// so the count survives even where the sentence itself truncates (X3).
std::wstring clearAllConfirmLabel(std::size_t unpinnedCount);

// Copy confirmations (`Copied …`), naming what was copied with the same
// quoted-preview truncation: a clipboard entry by its preview, an app by
// its target path, and selected search-field text as typed. `cutText` is
// the Ctrl+X counterpart (`Cut …`): it names the removed search text and
// carries no undo hint — a cut bypasses the history undo snapshot and is
// not restorable.
std::wstring copiedEntry(std::wstring_view preview);
std::wstring copiedPath(std::wstring_view path);
std::wstring copiedText(std::wstring_view text);
std::wstring cutText(std::wstring_view text);

}  // namespace tapir::status
