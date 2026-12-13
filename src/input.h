#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>
#include <utility>

namespace tapir::input {

class TextBuffer {
public:
    std::wstring_view value() const noexcept;
    std::size_t caret() const noexcept;
    bool hasSelection() const noexcept;
    std::pair<std::size_t, std::size_t> selection() const noexcept; // [first,last) normalized
    void assign(std::wstring_view text);            // resets caret/anchor to end
    void clear();
    void insert(std::wstring_view text);            // replaces selection, caret after inserted
    void backspace();                                 // delete selection or one code unit left
    void deleteForward();                             // delete selection or one code unit right
    void moveLeft(bool extend);
    void moveRight(bool extend);
    void moveWordLeft(bool extend);
    void moveWordRight(bool extend);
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