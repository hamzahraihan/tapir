#include "status_format.h"

namespace tapir::status {

namespace {

// Failure sentences carry the ✕ marker so a failure reads as failure at a
// glance, not only word-by-word; successes and notices stay unmarked.
std::wstring failureSentence(std::wstring_view sentence) {
    return L"\u2715 " + std::wstring(sentence);
}

} // namespace

std::wstring pasteFailure(paste::Failure failure) {
    switch (failure) {
    case paste::Failure::InvalidTarget:
        return failureSentence(
            L"Could not paste: target window gone \u2014 reopen it, retry");
    case paste::Failure::RestoreFailed:
        return failureSentence(
            L"Could not paste: focus restore failed \u2014 try again");
    case paste::Failure::TimeoutBeforeWrite:
    case paste::Failure::TimeoutBeforeKeys:
        return failureSentence(
            L"Could not paste: that window did not take focus \u2014 try again");
    case paste::Failure::WriteFailed:
        return failureSentence(
            L"Could not paste: clipboard locked \u2014 close its app, retry");
    case paste::Failure::KeysFailed:
        return failureSentence(
            L"Could not paste: the keypress could not be sent \u2014 try again");
    case paste::Failure::None:
        break;
    }
    return {};
}

std::wstring launchFailure() {
    return failureSentence(
        L"Could not open the app: launch refused \u2014 try again");
}

std::wstring launchFailureGone() {
    return failureSentence(
        L"Could not open the app: target is gone \u2014 reinstall it");
}

std::wstring launchFailureRefused() {
    return failureSentence(
        L"Could not open the app: Windows refused it \u2014 try again");
}

namespace {

// One short line: the status text is stored, so a long entry must not be
// copied into it whole. The bar clips with an ellipsis beyond this too.
std::wstring quotedPreview(std::wstring_view preview, std::size_t maxChars = 40) {
    std::wstring_view shown = preview;
    bool truncated = false;
    if (preview.size() > maxChars) {
        shown = preview.substr(0, maxChars - 1);
        truncated = true;
    }
    std::wstring text = L"\"";
    text.append(shown);
    if (truncated) text.push_back(L'\u2026');
    text.push_back(L'"');
    return text;
}

// Count display shared by the arm prompt and the confirm cap (X3):
// exact up to 9999, abbreviated ("12k+") above so both stay in budget.
std::wstring abbreviatedCount(std::size_t count) {
    return count > 9999 ? std::to_wstring(count / 1000) + L"k+"
                        : std::to_wstring(count);
}

// AB4: the undo tail names the NEXT undo step (popup::ctrlZAction
// precedence): a pending text step is consumed first.
std::wstring undoTail(bool textUndoNext) {
    return textUndoNext ? L" (Ctrl+Z undo text first)" : L" (Ctrl+Z to undo)";
}

std::wstring countedSentence(const wchar_t* verb, std::size_t count, bool undoHint,
                             bool textUndoNext = false) {
    if (count == 0) return {};
    std::wstring text = verb;
    text.push_back(L' ');
    text.append(std::to_wstring(count));
    text.append(count == 1 ? L" clipboard item" : L" clipboard items");
    if (undoHint) text.append(undoTail(textUndoNext));
    return text;
}

} // namespace

std::wstring deletedEntry(std::wstring_view preview, bool textUndoNext) {
    if (preview.empty())
        return L"Deleted clipboard item" + undoTail(textUndoNext);
    // AJ12: 24 chars (the same budget scrolledToEntry uses) so the sentence
    // identifies WHICH entry was deleted. The old 6-char cap was sized for a
    // one-line bar; AE6 now gives the sentence its own line, where it
    // middle-shortens with the undo tail kept, so the tail is protected by
    // the bar decision's floor (popup::estimatedStatusFloorDip), not by
    // starving the preview.
    return L"Deleted " + quotedPreview(preview, 24) + undoTail(textUndoNext);
}

std::wstring clearedUnpinned(std::size_t removed, bool textUndoNext) {
    return countedSentence(L"Deleted", removed, true, textUndoNext);
}

std::wstring scrolledToEntry(std::wstring_view name, bool appsMode, bool copyOnly) {
    constexpr std::size_t kMaxNameChars = 24;
    std::wstring text = L"Scrolled to ";
    if (name.empty()) {
        text += L"selection";
    } else {
        std::wstring_view shown = name;
        bool truncated = false;
        if (name.size() > kMaxNameChars) {
            shown = name.substr(0, kMaxNameChars - 1);
            truncated = true;
        }
        text.push_back(L'"');
        text.append(shown);
        if (truncated) text.push_back(L'\u2026');
        text.push_back(L'"');
    }
    text += appsMode ? L" \u2014 Enter again to open"
                     : (copyOnly ? L" \u2014 Enter again to copy"
                                 : L" \u2014 Enter again to paste");
    return text;
}

std::wstring scrolledToMenuItem(std::wstring_view label) {
    // Same 24-char naming budget as scrolledToEntry.
    constexpr std::size_t kMaxNameChars = 24;
    std::wstring text = L"Scrolled to ";
    if (label.empty()) {
        text += L"selection";
    } else {
        std::wstring_view shown = label;
        bool truncated = false;
        if (label.size() > kMaxNameChars) {
            shown = label.substr(0, kMaxNameChars - 1);
            truncated = true;
        }
        text.push_back(L'"');
        text.append(shown);
        if (truncated) text.push_back(L'\u2026');
        text.push_back(L'"');
    }
    text += L" \u2014 press Enter again";
    return text;
}

std::wstring restoredEntry(std::wstring_view preview) {
    if (preview.empty()) return L"Restored clipboard item";
    return L"Restored " + quotedPreview(preview);
}

std::wstring restoredCleared(std::size_t restored) {
    return countedSentence(L"Restored", restored, false);
}

std::wstring pinnedEntry(std::wstring_view preview) {
    if (preview.empty()) return L"Pinned clipboard item";
    return L"Pinned " + quotedPreview(preview);
}

std::wstring unpinnedEntry(std::wstring_view preview) {
    if (preview.empty()) return L"Unpinned clipboard item";
    return L"Unpinned " + quotedPreview(preview);
}

std::wstring shiftEnterUnavailableOnApps() {
    return failureSentence(L"Shift+Enter is unavailable in Apps");
}

std::wstring pinSizeLimitReached() {
    return failureSentence(
        L"Could not pin: size limit reached \u2014 unpin an entry first");
}

std::wstring copyFailure() {
    return failureSentence(
        L"Could not copy: clipboard held by another app \u2014 try again");
}

std::wstring nothingSelected() {
    return failureSentence(L"Nothing selected");
}

std::wstring nothingAfterCursor() {
    return L"Nothing after the cursor";
}

std::wstring pasteUnavailable() {
    return failureSentence(
        L"Could not paste: clipboard unavailable \u2014 copy text first");
}

std::wstring copyTooLarge() {
    return failureSentence(
        L"Copy too large to save \u2014 copy something smaller");
}

std::wstring nonTextCopySkipped() {
    // AH6: a plain notice (no ✕) - nothing failed, tapir just does not save
    // non-text content. Shown once per run so images/files are not silent
    // and not nagging. Privacy-blocked copies stay silent by design.
    return L"Only text is saved to clipboard history";
}

std::wstring detailsClipboardOnly() {
    // AE9: a mode-unavailable chord is a failed invocation (✕), like
    // pinUnavailableOnApps — not a plain notice.
    return failureSentence(L"Details are for clipboard entries");
}

std::wstring detailsUnavailableInMenu() {
    return failureSentence(L"Ctrl+D is unavailable in the menu");
}

std::wstring clearAllCancelled() {
    return L"Clear-all cancelled";
}

std::wstring nothingToUndo() {
    return failureSentence(L"Nothing to undo");
}

std::wstring nothingToCopy() {
    return failureSentence(L"Nothing to copy");
}

std::wstring nothingToCut() {
    return failureSentence(L"Nothing to cut");
}

std::wstring pinUnavailableOnApps() {
    return failureSentence(L"Ctrl+P is unavailable in Apps");
}

std::wstring pinUnavailableInMenu() {
    return failureSentence(L"Ctrl+P is unavailable in the menu");
}

std::wstring clipboardEmpty() {
    return L"Clipboard is empty";
}

std::wstring ctrlZUnavailableOnApps() {
    // AF3: state what did NOT happen (nothing was undone — no deletion
    // snapshot acts here); the capability note stays as explanation.
    // Z4 text-first precedence is unchanged. ✕ per AE9 (failed
    // invocation: the chord had nothing to act on in this context).
    return failureSentence(
        L"Nothing to undo here \u2014 Ctrl+Z undoes text");
}

std::wstring ctrlZUnavailableInMenu() {
    return failureSentence(
        L"Nothing to undo here \u2014 Ctrl+Z undoes filter text");
}

std::wstring noActionMatchesFilter() {
    return failureSentence(L"No action matches the filter");
}

std::wstring noActionsAvailable() {
    return failureSentence(L"No actions available");
}

bool isContextNotice(std::wstring_view sentence) {
    if (sentence.empty()) return false;
    // AG8g: exact membership in the unavailable/nothing-to-act-on family.
    // Generated by the same functions that produce the shown sentence, so
    // rewording one keeps this table honest.
    return sentence == shiftEnterUnavailableOnApps() ||
           sentence == pinUnavailableOnApps() ||
           sentence == pinUnavailableInMenu() ||
           sentence == ctrlZUnavailableOnApps() ||
           sentence == ctrlZUnavailableInMenu() ||
           sentence == detailsClipboardOnly() ||
           sentence == detailsUnavailableInMenu() ||
           sentence == nothingToUndo() ||
           sentence == nothingToCopy() ||
           sentence == nothingToCut() ||
           sentence == nothingSelected() ||
           sentence == noActionMatchesFilter() ||
           sentence == noActionsAvailable();
}

std::wstring undoInvalidatedByCapture() {
    return L"New copy \u2014 the deletion can no longer be undone";
}

std::wstring pasteNothingSelected() {
    return failureSentence(
        L"Could not paste: nothing selected \u2014 select an item first");
}

std::wstring deleteFailure() {
    return failureSentence(
        L"Could not delete: the item could not be removed \u2014 try again");
}

std::wstring clearUnpinnedFailure() {
    return failureSentence(
        L"Could not clear: nothing unpinned \u2014 pinned items kept");
}

std::wstring clearAllArmSentence(std::size_t unpinnedCount) {
    // Y1: shortened — the repeated chord ("Ctrl+Shift+Delete") is dropped
    // (the keypress that armed and the confirm cap already name it), so
    // the sentence fits beside the count-carrying confirm cap at 680 DIP
    // instead of ellipsising mid-word. The count token is unchanged and
    // stays protected by the status floor (popup_logic.cpp).
    return L"Press again to delete " + abbreviatedCount(unpinnedCount) +
           (unpinnedCount == 1 ? L" unpinned item" : L" unpinned items");
}

std::wstring clearAllConfirmLabel(std::size_t unpinnedCount) {
    return L" Delete all (" + abbreviatedCount(unpinnedCount) + L")";
}

std::wstring copiedEntry(std::wstring_view preview) {
    if (preview.empty()) return L"Copied clipboard item";
    return L"Copied " + quotedPreview(preview);
}

std::wstring copiedPath(std::wstring_view path) {
    if (path.empty()) return L"Copied path";
    return L"Copied path " + quotedPreview(path);
}

std::wstring copiedText(std::wstring_view text) {
    if (text.empty()) return L"Copied text";
    return L"Copied " + quotedPreview(text);
}

std::wstring cutText(std::wstring_view text) {
    if (text.empty()) return L"Cut text";
    return L"Cut " + quotedPreview(text);
}

}  // namespace tapir::status
