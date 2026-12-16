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

TEST_CASE("AE8 surrogate pairs step as one code point, never split") {
    // Supersedes the old code-unit stepping expectation: backspace and
    // forward-delete remove the whole pair (one code point).
    TextBuffer b;
    b.assign(std::wstring{L"\xD83D\xDE00"}); // 2 code units, 1 code point
    CHECK(b.value().size() == 2);
    b.backspace();
    CHECK(b.value().size() == 0);
    CHECK(b.caret() == 0);
    b.clear();
    b.assign(std::wstring{L"\xD83D\xDE00"});
    b.moveHome(false);
    b.deleteForward();
    CHECK(b.value().size() == 0);
}

TEST_CASE("AG8c: codePointCount counts a surrogate pair once") {
    using tapir::input::codePointCount;
    CHECK_EQ(codePointCount(L""), 0U);
    CHECK_EQ(codePointCount(L"abc"), 3U);
    // One astral emoji is 2 UTF-16 units but 1 code point.
    CHECK_EQ(codePointCount(L"\xD83D\xDE00"), 1U);
    CHECK_EQ(codePointCount(L"a\xD83D\xDE00" L"b"), 3U);
    // Lone/malformed surrogates still count once per unit (no over-count).
    CHECK_EQ(codePointCount(L"\xD83D"), 1U);
    CHECK_EQ(codePointCount(L"\xDE00\xD83D"), 2U);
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

TEST_CASE("AE8: motion and deletion step by code point, never splitting a surrogate pair") {
    const std::wstring emoji = L"\U0001F600"; // one code point, two code units
    CHECK(emoji.size() == 2);

    TextBuffer b;
    b.assign(L"a" + emoji);
    CHECK(b.caret() == 3);
    b.backspace();
    CHECK(b.value() == L"a");
    CHECK(b.caret() == 1);

    b.assign(emoji + L"b");
    b.moveHome(false);
    b.deleteForward();
    CHECK(b.value() == L"b");
    CHECK(b.caret() == 0);

    // Arrows step over the whole pair in both directions.
    b.assign(L"a" + emoji + L"b");
    b.moveLeft(false); // over "b"
    CHECK(b.caret() == 3);
    b.moveLeft(false); // over the pair
    CHECK(b.caret() == 1);
    b.moveRight(false);
    CHECK(b.caret() == 3);

    // A selection spanning the pair deletes it whole.
    b.moveHome(false);
    b.moveRight(true); // "a"
    b.moveRight(true); // + pair
    CHECK(b.selectedText() == L"a" + emoji);
    b.backspace();
    CHECK(b.value() == L"b");
    CHECK(b.caret() == 0);
    CHECK_FALSE(b.hasSelection());
}

TEST_CASE("AE8: snap and placeCaret never land mid-pair; BMP stepping unchanged") {
    const std::wstring text = L"a\U0001F600z"; // units: a, hi, lo, z
    CHECK(tapir::input::snapCodePointBoundary(text, 2) == 1);
    CHECK(tapir::input::snapCodePointBoundary(text, 0) == 0);
    CHECK(tapir::input::snapCodePointBoundary(text, 4) == 4);
    CHECK(tapir::input::snapCodePointBoundary(text, 99) == 4);

    TextBuffer b;
    b.assign(text);
    b.placeCaret(2); // mid-pair snaps back to the pair start
    CHECK(b.caret() == 1);
    CHECK_FALSE(b.hasSelection());
    b.placeCaret(99); // clamps to end
    CHECK(b.caret() == 4);
    b.moveLeft(false);
    CHECK(b.caret() == 3);
    b.moveLeft(false);
    CHECK(b.caret() == 1);
}

TEST_CASE("AF11(vi) assignPushingUndo keeps one revert step; identical pushes none") {
    TextBuffer b;
    b.assign(L"vsc");
    CHECK_FALSE(b.hasUndo());
    b.assignPushingUndo(L"Visual Studio Code");
    CHECK(b.value() == L"Visual Studio Code");
    CHECK(b.caret() == b.value().size());
    CHECK(b.hasUndo());
    REQUIRE(b.undo());
    CHECK(b.value() == L"vsc");
    CHECK(b.caret() == 3);
    // Identical programmatic assign: no phantom undo step (AC11 spirit).
    b.assignPushingUndo(L"vsc");
    CHECK_FALSE(b.hasUndo());
}

TEST_CASE("AL14 paragraph boundaries treat CRLF blank lines like LF") {
    using tapir::input::paragraphBoundaryEnd;
    using tapir::input::paragraphBoundaryStart;
    using tapir::input::paragraphStepBackward;
    using tapir::input::paragraphStepForward;
    // Two paragraphs separated by one blank line, LF then CRLF forms.
    CHECK(paragraphBoundaryEnd(L"one\n\ntwo", 1) == 4U);
    CHECK(paragraphBoundaryEnd(L"one\r\n\r\ntwo", 1) == 5U);
    CHECK(paragraphBoundaryStart(L"one\n\ntwo", 6) == 5U);
    CHECK(paragraphBoundaryStart(L"one\r\n\r\ntwo", 8) == 7U);
    CHECK(paragraphStepForward(L"one\n\ntwo", 0) == 5U);
    CHECK(paragraphStepForward(L"one\r\n\r\ntwo", 0) == 7U);
    CHECK(paragraphStepBackward(L"one\n\ntwo", 5) == 0U);
    CHECK(paragraphStepBackward(L"one\r\n\r\ntwo", 7) == 0U);
    // A multi-line paragraph is one block up to the blank line.
    CHECK(paragraphBoundaryEnd(L"a\nb\n\nc", 0) == 4U);
    CHECK(paragraphBoundaryEnd(L"a\r\nb\r\n\r\nc", 0) == 6U);
    CHECK(paragraphBoundaryStart(L"a\nb\n\nc", 2) == 0U);
    CHECK(paragraphBoundaryStart(L"a\r\nb\r\n\r\nc", 3) == 0U);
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
