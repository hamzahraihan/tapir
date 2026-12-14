#include "input.h"

#include <algorithm>

namespace tapir::input {
namespace {

bool isHighSurrogate(wchar_t c) noexcept {
    const auto v = static_cast<std::uint16_t>(c);
    return v >= 0xD800 && v <= 0xDBFF;
}

bool isLowSurrogate(wchar_t c) noexcept {
    const auto v = static_cast<std::uint16_t>(c);
    return v >= 0xDC00 && v <= 0xDFFF;
}

// AE8: previous/next code-point boundary stepping (one UTF-16 code
// point = one BMP unit, or a surrogate pair for astral characters).
std::size_t prevCodePointBoundary(std::wstring_view text, std::size_t pos) noexcept {
    if (pos == 0) return 0;
    if (pos > text.size()) pos = text.size();
    std::size_t p = pos - 1;
    if (p > 0 && isLowSurrogate(text[p]) && isHighSurrogate(text[p - 1])) --p;
    return p;
}

std::size_t nextCodePointBoundary(std::wstring_view text, std::size_t pos) noexcept {
    if (pos >= text.size()) return text.size();
    std::size_t p = pos + 1;
    if (p < text.size() && isHighSurrogate(text[p - 1]) && isLowSurrogate(text[p])) ++p;
    return p;
}

bool isSeparator(wchar_t c) noexcept {
    if (c <= 0x20) return true;
    return (c >= L'!' && c <= L'/') ||
           (c >= L':' && c <= L'@') ||
           (c >= L'[' && c <= L'`') ||
           (c >= L'{' && c <= L'~');
}

} // namespace

std::size_t snapCodePointBoundary(std::wstring_view text, std::size_t offset) noexcept {
    if (offset > text.size()) offset = text.size();
    if (offset == 0 || offset >= text.size()) return offset;
    if (isHighSurrogate(text[offset - 1]) && isLowSurrogate(text[offset]))
        return offset - 1;
    return offset;
}

std::size_t codePointCount(std::wstring_view text) noexcept {
    // AG8c: a well-formed surrogate pair is one code point, so subtract
    // one unit per pair. A lone surrogate counts as one unit (the count
    // stays a true upper bound on visible characters for malformed text).
    std::size_t count = text.size();
    for (std::size_t i = 1; i < text.size(); ++i) {
        if (isHighSurrogate(text[i - 1]) && isLowSurrogate(text[i])) --count;
    }
    return count;
}

std::wstring_view TextBuffer::value() const noexcept { return text_; }
std::size_t TextBuffer::caret() const noexcept { return caret_; }

bool TextBuffer::hasSelection() const noexcept { return caret_ != anchor_; }

std::pair<std::size_t, std::size_t> TextBuffer::selection() const noexcept {
    return caret_ < anchor_
        ? std::pair<std::size_t, std::size_t>{caret_, anchor_}
        : std::pair<std::size_t, std::size_t>{anchor_, caret_};
}

void TextBuffer::pushUndoState() {
    // One step per edit, newest last; cap the stack so a long typing
    // session cannot grow it without bound (oldest steps drop first).
    constexpr std::size_t kMaxUndoSteps = 100;
    if (undoStack_.size() >= kMaxUndoSteps) {
        undoStack_.erase(undoStack_.begin());
    }
    undoStack_.push_back(State{text_, caret_, anchor_});
}

bool TextBuffer::undo() {
    if (undoStack_.empty()) return false;
    State state = std::move(undoStack_.back());
    undoStack_.pop_back();
    text_ = std::move(state.text);
    caret_ = state.caret;
    anchor_ = state.anchor;
    return true;
}

bool TextBuffer::hasUndo() const noexcept {
    return !undoStack_.empty();
}

void TextBuffer::clearUndo() noexcept {
    undoStack_.clear();
}

void TextBuffer::assign(std::wstring_view text) {
    // Programmatic replacement (mode-switch retention):
    // not a user edit, and undo must never cross it into another query.
    // (Ghost accept uses assignPushingUndo instead — AF11(vi).)
    undoStack_.clear();
    text_.assign(text);
    caret_ = text_.size();
    anchor_ = caret_;
}

void TextBuffer::assignPushingUndo(std::wstring_view text) {
    if (text_ != text) pushUndoState();
    text_.assign(text);
    caret_ = text_.size();
    anchor_ = caret_;
}

void TextBuffer::clear() {
    if (!text_.empty()) pushUndoState();
    text_.clear();
    caret_ = 0;
    anchor_ = 0;
}

void TextBuffer::insert(std::wstring_view text) {
    replace(text);
}

void TextBuffer::replace(std::wstring_view text) {
    const auto [first, last] = selection();
    // No-op replacements (empty selection, empty insert) push no step.
    if (first == last && text.empty()) return;
    // AC11 B(d): replacing a span with its identical current text is a
    // true no-op — no undo step (an unchanged UIA SetValue, or an
    // identical Ctrl+V paste, must not leave a phantom undo step that
    // keeps a stale "(Ctrl+Z to undo)" tail alive). The caret still
    // collapses to the end of the replaced span, matching a real
    // replacement's caret placement.
    if (text == std::wstring_view(text_).substr(first, last - first)) {
        caret_ = first + text.size();
        anchor_ = caret_;
        return;
    }
    pushUndoState();
    text_.replace(first, last - first, text);
    caret_ = first + text.size();
    anchor_ = caret_;
}

void TextBuffer::backspace() {
    if (hasSelection()) {
        replace(L"");
        return;
    }
    if (caret_ == 0) return;
    pushUndoState();
    const std::size_t prev = prevCodePointBoundary(text_, caret_);
    text_.erase(prev, caret_ - prev);
    caret_ = prev;
    anchor_ = caret_;
}

void TextBuffer::deleteForward() {
    if (hasSelection()) {
        replace(L"");
        return;
    }
    if (caret_ >= text_.size()) return;
    pushUndoState();
    const std::size_t next = nextCodePointBoundary(text_, caret_);
    text_.erase(caret_, next - caret_);
    anchor_ = caret_;
}

void TextBuffer::moveLeft(bool extend) {
    caret_ = prevCodePointBoundary(text_, caret_);
    if (!extend) anchor_ = caret_;
}

void TextBuffer::moveRight(bool extend) {
    caret_ = nextCodePointBoundary(text_, caret_);
    if (!extend) anchor_ = caret_;
}

void TextBuffer::placeCaret(std::size_t pos) {
    caret_ = snapCodePointBoundary(text_, pos);
    anchor_ = caret_;
}

void TextBuffer::moveWordLeft(bool extend) {
    std::size_t i = caret_;
    while (i > 0 && isSeparator(text_[i - 1])) --i;
    while (i > 0 && !isSeparator(text_[i - 1])) --i;
    caret_ = i;
    if (!extend) anchor_ = caret_;
}

void TextBuffer::moveWordRight(bool extend) {
    std::size_t i = caret_;
    while (i < text_.size() && !isSeparator(text_[i])) ++i;
    while (i < text_.size() && isSeparator(text_[i])) ++i;
    caret_ = i;
    if (!extend) anchor_ = caret_;
}

void TextBuffer::moveHome(bool extend) {
    caret_ = 0;
    if (!extend) anchor_ = caret_;
}

void TextBuffer::moveEnd(bool extend) {
    caret_ = text_.size();
    if (!extend) anchor_ = caret_;
}

void TextBuffer::selectAll() {
    anchor_ = 0;
    caret_ = text_.size();
}

void TextBuffer::collapseSelection() {
    anchor_ = caret_;
}

std::wstring TextBuffer::selectedText() const {
    const auto [first, last] = selection();
    return text_.substr(first, last - first);
}

} // namespace tapir::input
