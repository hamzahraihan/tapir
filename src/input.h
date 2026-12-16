#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>
#include <utility>

namespace tapir::input {

// AE8: clamp `offset` into [0, text.size()] and snap it back off a
// surrogate-pair split (never between a high and a low surrogate).
// Canonical home for the boundary rule: popup_logic's
// snapToCodePointBoundary delegates here (input stays standalone).
std::size_t snapCodePointBoundary(std::wstring_view text,
                                  std::size_t offset) noexcept;

// AG8c: number of Unicode code points in `text` - a surrogate pair
// counts once, so a char-count label matches what the user sees (one
// emoji is one character, not two UTF-16 units).
std::size_t codePointCount(std::wstring_view text) noexcept;

// AL14: paragraph navigation over LF and CRLF text alike (a paragraph is
// a run of lines up to a blank line). `paragraphBoundaryStart/End` give
// the [start, end) block containing `offset` (end is the blank line's
// start, so the block keeps its last line's own line break);
// `paragraphStepForward/Backward` move one paragraph from `pos` (to the
// next paragraph's first line / the previous paragraph's start),
// mirroring the UIA TextPattern unit semantics the window consumes.
std::size_t paragraphBoundaryStart(std::wstring_view text, std::size_t offset) noexcept;
std::size_t paragraphBoundaryEnd(std::wstring_view text, std::size_t offset) noexcept;
std::size_t paragraphStepForward(std::wstring_view text, std::size_t pos) noexcept;
std::size_t paragraphStepBackward(std::wstring_view text, std::size_t pos) noexcept;

class TextBuffer {
public:
    std::wstring_view value() const noexcept;
    std::size_t caret() const noexcept;
    bool hasSelection() const noexcept;
    std::pair<std::size_t, std::size_t> selection() const noexcept; // [first,last) normalized
    void assign(std::wstring_view text);            // resets caret/anchor to end
    // AF11(vi): programmatic replacement that PUSHES one undo step
    // first (ghost accept), so Ctrl+Z reverts the completion. An
    // identical text pushes nothing (no phantom step).
    void assignPushingUndo(std::wstring_view text);
    void clear();
    void insert(std::wstring_view text);            // replaces selection, caret after inserted
    void backspace();                                 // delete selection or one code point left (AE8)
    void deleteForward();                             // delete selection or one code point right (AE8)
    void moveLeft(bool extend);
    void moveRight(bool extend);
    void moveWordLeft(bool extend);
    void moveWordRight(bool extend);
    // AE4: caret-at-point placement (collapsed selection), snapped to a
    // code-point boundary and clamped into the text.
    void placeCaret(std::size_t pos);
    void moveHome(bool extend);
    void moveEnd(bool extend);
    void selectAll();
    void collapseSelection();                        // collapse to active caret end
    std::wstring selectedText() const;
    void replace(std::wstring_view text);            // replace selection, caret after
    // Z4: one-step-per-edit undo of user typing edits (insert/replace/
    // backspace/deleteForward/clear). `assign` is programmatic (mode
    // switch, ghost accept) and clears the stack instead of pushing.
    bool undo();
    bool hasUndo() const noexcept;
    // AA7.9: drop the undo history without touching text/caret/anchor
    // (hide clears the stacks; the query text itself is retained).
    void clearUndo() noexcept;

private:
    struct State {
        std::wstring text;
        std::size_t caret = 0;
        std::size_t anchor = 0;
    };
    void pushUndoState();
    std::wstring text_;
    std::size_t caret_ = 0;
    std::size_t anchor_ = 0;
    std::vector<State> undoStack_;
};

} // namespace tapir::input