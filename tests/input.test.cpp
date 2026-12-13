#include <doctest.h>
#include <string>
#include <utility>
#include "input.h"

using tapir::input::TextBuffer;

TEST_CASE("TextBuffer default state is empty") {
    TextBuffer b;
    CHECK(b.value().empty());
    CHECK(b.caret() == 0);
    CHECK_FALSE(b.hasSelection());
    CHECK(b.selection() == std::pair<std::size_t, std::size_t>{0, 0});
    CHECK(b.selectedText().empty());
}

TEST_CASE("assign sets text and caret to end; clear empties") {
    TextBuffer b;
    b.assign(L"abc");
    CHECK(b.value() == L"abc");
    CHECK(b.caret() == 3);
    CHECK_FALSE(b.hasSelection());

    b.clear();
    CHECK(b.value().empty());
    CHECK(b.caret() == 0);
    CHECK_FALSE(b.hasSelection());
}

TEST_CASE("insert into empty buffer") {
    TextBuffer b;
    b.insert(L"hi");
    CHECK(b.value() == L"hi");
    CHECK(b.caret() == 2);
    CHECK_FALSE(b.hasSelection());
}

TEST_CASE("insert mid-text") {
    TextBuffer b;
    b.assign(L"ab");
    b.moveLeft(false);
    b.insert(L"X");
    CHECK(b.value() == L"aXb");
    CHECK(b.caret() == 2);
    CHECK_FALSE(b.hasSelection());
}

TEST_CASE("backspace at start is no-op") {
    TextBuffer b;
    b.assign(L"ab");
    b.moveHome(false);
    b.backspace();
    CHECK(b.value() == L"ab");
    CHECK(b.caret() == 0);
}

TEST_CASE("backspace deletes selection") {
    TextBuffer b;
    b.assign(L"abc");
    b.moveHome(false);
    b.moveRight(true); // select "a"
    b.backspace();
    CHECK(b.value() == L"bc");
    CHECK(b.caret() == 0);
    CHECK_FALSE(b.hasSelection());
}

TEST_CASE("backspace deletes one code unit left") {
    TextBuffer b;
    b.assign(L"abc");
    b.backspace();
    CHECK(b.value() == L"ab");
    CHECK(b.caret() == 2);
}

TEST_CASE("deleteForward at end is no-op") {
    TextBuffer b;
    b.assign(L"ab");
    b.deleteForward();
    CHECK(b.value() == L"ab");
    CHECK(b.caret() == 2);
}

TEST_CASE("deleteForward deletes selection or one code unit right") {
    TextBuffer b;
    b.assign(L"abc");
    b.moveHome(false);
    b.moveRight(true); // select "a"
    b.deleteForward();
    CHECK(b.value() == L"bc");
    CHECK(b.caret() == 0);

    TextBuffer c;
    c.assign(L"abc");
    c.moveHome(false);
    c.deleteForward();
    CHECK(c.value() == L"bc");
    CHECK(c.caret() == 0);
}

TEST_CASE("moveLeft and moveRight clamp at boundaries") {
    TextBuffer b;
    b.assign(L"ab");
    b.moveLeft(false);
    b.moveLeft(false);
    b.moveLeft(false);
    CHECK(b.caret() == 0);
    b.moveRight(false);
    b.moveRight(false);
    b.moveRight(false);
    CHECK(b.caret() == 2);
}

TEST_CASE("moveHome and moveEnd") {
    TextBuffer b;
    b.assign(L"abc");
    b.moveHome(false);
    CHECK(b.caret() == 0);
    b.moveEnd(false);
    CHECK(b.caret() == 3);
}

TEST_CASE("moveWordLeft and moveWordRight across spaces and punctuation") {
    TextBuffer b;
    b.assign(L"foo bar-baz");
    // caret at end (11)
    b.moveWordLeft(false);
    CHECK(b.caret() == 8); // start of "baz"? "bar-baz": positions: foo(0-2) space(3) bar(4-6) -(7) baz(8-10)
    b.moveWordLeft(false);
    CHECK(b.caret() == 4); // start of "bar"
    b.moveWordLeft(false);
    CHECK(b.caret() == 0); // start of "foo"

    TextBuffer c;
    c.assign(L"foo bar-baz");
    c.moveHome(false);
    c.moveWordRight(false);
    CHECK(c.caret() == 4);
}

TEST_CASE("selection ordering after backward drag") {
    TextBuffer b;
    b.assign(L"abcde");
    b.moveEnd(false);
    // drag left selecting "de"? moveLeft with extend twice
    b.moveLeft(true);
    b.moveLeft(true);
    CHECK(b.hasSelection());
    CHECK(b.selection() == std::pair<std::size_t, std::size_t>{3, 5});
    CHECK(b.caret() == 3);
}

TEST_CASE("selectedText returns selected substring") {
    TextBuffer b;
    b.assign(L"abcde");
    b.moveHome(false);
    b.moveRight(true);
    b.moveRight(true);
    CHECK(b.selectedText() == L"ab");
}

TEST_CASE("selectAll and replace") {
    TextBuffer b;
    b.assign(L"abc");
    b.selectAll();
    CHECK(b.hasSelection());
    CHECK(b.selection() == std::pair<std::size_t, std::size_t>{0, 3});
    b.replace(L"XYZ");
    CHECK(b.value() == L"XYZ");
    CHECK(b.caret() == 3);
    CHECK_FALSE(b.hasSelection());
}

TEST_CASE("collapseSelection collapses to caret end") {
    TextBuffer b;
    b.assign(L"abcde");
    b.moveHome(false);
    b.moveRight(true);
    b.moveRight(true); // select "ab", caret=2, anchor=0
    b.collapseSelection();
    CHECK_FALSE(b.hasSelection());
    CHECK(b.caret() == 2);
}

TEST_CASE("surrogate pairs are treated as code units without crashing") {
    TextBuffer b;
    b.assign(std::wstring{L"\xD83D\xDE00"}); // 2 code units
    CHECK(b.value().size() == 2);
    b.backspace();
    CHECK(b.value().size() == 1);
    CHECK(b.caret() == 1);
    b.clear();
    b.assign(std::wstring{L"\xD83D\xDE00"});
    b.moveHome(false);
    b.deleteForward();
    CHECK(b.value().size() == 1);
}

TEST_CASE("insert replaces current selection") {
    TextBuffer b;
    b.assign(L"abc");
    b.moveHome(false);
    b.moveRight(true);
    b.moveRight(true); // select "ab"
    b.insert(L"X");
    CHECK(b.value() == L"Xc");
    CHECK(b.caret() == 1);
    CHECK_FALSE(b.hasSelection());
}

TEST_CASE("TextBuffer undo restores typing edits step by step (Z4)") {
    TextBuffer b;
    CHECK_FALSE(b.hasUndo());
    CHECK_FALSE(b.undo());
    b.insert(L"hi");
    CHECK(b.hasUndo());
    CHECK(b.value() == L"hi");
    b.insert(L"!");
    CHECK(b.value() == L"hi!");
    CHECK(b.undo());
    CHECK(b.value() == L"hi");
    CHECK(b.caret() == 2);
    CHECK(b.undo());
    CHECK(b.value().empty());
    CHECK_FALSE(b.undo());
}

TEST_CASE("TextBuffer undo covers backspace, deleteForward, replace and clear (Z4)") {
    TextBuffer b;
    b.assign(L"abc");
    b.backspace();
    CHECK(b.value() == L"ab");
    CHECK(b.undo());
    CHECK(b.value() == L"abc");
    CHECK(b.caret() == 3);

    b.moveHome(false);
    b.deleteForward();
    CHECK(b.value() == L"bc");
    CHECK(b.undo());
    CHECK(b.value() == L"abc");

    b.selectAll();
    b.replace(L"x");
    CHECK(b.value() == L"x");
    CHECK(b.undo());
    CHECK(b.value() == L"abc");

    b.clear();
    CHECK(b.value().empty());
    CHECK(b.undo());
    CHECK(b.value() == L"abc");
}

TEST_CASE("TextBuffer assign clears undo and no-op edits push nothing (Z4)") {
    TextBuffer b;
    b.insert(L"hi");
    b.assign(L"mode query");
    CHECK_FALSE(b.hasUndo());
    CHECK_FALSE(b.undo());
    CHECK(b.value() == L"mode query");

    TextBuffer c;
    c.assign(L"ab");
    c.moveHome(false);
    c.backspace(); // no-op at start: no step pushed
    CHECK_FALSE(c.hasUndo());
    c.deleteForward();
    CHECK(c.hasUndo());
    CHECK(c.undo());
    CHECK(c.value() == L"ab");
}

TEST_CASE("TextBuffer identical replace is a true no-op for undo (AC11 B(d))") {
    TextBuffer b;
    b.assign(L"abc");
    CHECK_FALSE(b.hasUndo());
    // Whole-value SetValue shape: select all, replace with the same text.
    b.selectAll();
    b.replace(L"abc");
    CHECK(b.value() == L"abc");
    CHECK_FALSE(b.hasSelection());
    CHECK_FALSE(b.hasUndo());
    CHECK_FALSE(b.undo());
    // Replacing a ranged selection with its own text also pushes nothing.
    b.moveHome(false);
    b.moveRight(true);
    b.moveRight(true); // select "ab"
    b.replace(L"ab");
    CHECK(b.value() == L"abc");
    CHECK_FALSE(b.hasUndo());
    // A genuinely different replacement still pushes one step.
    b.selectAll();
    b.replace(L"xyz");
    CHECK(b.hasUndo());
    CHECK(b.undo());
    CHECK(b.value() == L"abc");
}

TEST_CASE("TextBuffer clearUndo drops history but keeps text and caret (AA7.9)") {
    TextBuffer b;
    b.assign(L"hello");
    b.insert(L"!");
    CHECK(b.hasUndo());
    b.clearUndo();
    CHECK_FALSE(b.hasUndo());
    CHECK_FALSE(b.undo());
    CHECK(b.value() == L"hello!");
    CHECK(b.caret() == 6);
}

TEST_CASE("programmatic assign reset cannot resurrect via undo (AA7.6)") {
    TextBuffer b;
    b.insert(L"filter");
    CHECK(b.hasUndo());
    b.assign(L""); // the openMoreMenu reset shape
    CHECK(b.value().empty());
    CHECK_FALSE(b.hasUndo());
    CHECK_FALSE(b.undo());
    CHECK(b.value().empty());
}

TEST_CASE("extend flag controls anchor on movement") {
    TextBuffer b;
    b.assign(L"abc");
    b.moveHome(false);
    b.moveRight(false);
    CHECK(b.caret() == 1);
    CHECK_FALSE(b.hasSelection());
    b.moveRight(true);
    CHECK(b.caret() == 2);
    CHECK(b.hasSelection());
    CHECK(b.selection() == std::pair<std::size_t, std::size_t>{1, 2});
}
