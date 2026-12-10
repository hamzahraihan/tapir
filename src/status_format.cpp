#include "status_format.h"

namespace tapir::status {

std::wstring_view pasteFailure(paste::Failure failure) noexcept {
    switch (failure) {
    case paste::Failure::InvalidTarget:
        return L"Could not paste: the previous window went away";
    case paste::Failure::RestoreFailed:
        return L"Could not paste: Windows did not give focus back to that window";
    case paste::Failure::TimeoutBeforeWrite:
    case paste::Failure::TimeoutBeforeKeys:
        return L"Could not paste: that window did not take focus";
    case paste::Failure::WriteFailed:
        return L"Could not paste: another app is holding the clipboard";
    case paste::Failure::KeysFailed:
        return L"Could not paste: the keypress could not be sent";
    case paste::Failure::None:
        break;
    }
    return {};
}

std::wstring_view launchFailure() noexcept {
    return L"Could not open the app: Windows refused the launch";
}

namespace {

// One short line: the status text is stored, so a long entry must not be
// copied into it whole. The bar clips with an ellipsis beyond this too.
std::wstring quotedPreview(std::wstring_view preview) {
    constexpr std::size_t kMaxPreviewChars = 40;
    std::wstring_view shown = preview;
    bool truncated = false;
    if (preview.size() > kMaxPreviewChars) {
        shown = preview.substr(0, kMaxPreviewChars - 1);
        truncated = true;
    }
    std::wstring text = L"\"";
    text.append(shown);
    if (truncated) text.push_back(L'\u2026');
    text.push_back(L'"');
    return text;
}

std::wstring countedSentence(const wchar_t* verb, std::size_t count, bool undoHint) {
    if (count == 0) return {};
    std::wstring text = verb;
    text.push_back(L' ');
    text.append(std::to_wstring(count));
    text.append(count == 1 ? L" clipboard item" : L" clipboard items");
    if (undoHint) text.append(L" (Ctrl+Z to undo)");
    return text;
}

} // namespace

std::wstring deletedEntry(std::wstring_view preview) {
    if (preview.empty()) return L"Deleted clipboard item (Ctrl+Z to undo)";
    return L"Deleted " + quotedPreview(preview) + L" (Ctrl+Z to undo)";
}

std::wstring clearedUnpinned(std::size_t removed) {
    return countedSentence(L"Deleted", removed, true);
}

std::wstring restoredEntry(std::wstring_view preview) {
    if (preview.empty()) return L"Restored clipboard item";
    return L"Restored " + quotedPreview(preview);
}

std::wstring restoredCleared(std::size_t restored) {
    return countedSentence(L"Restored", restored, false);
}

}  // namespace tapir::status
