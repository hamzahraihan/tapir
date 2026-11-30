#include <doctest.h>

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

#include "index_watch_logic.h"

namespace {

using tapir::indexwatch::ChangeAction;
using tapir::indexwatch::FileChange;
using tapir::indexwatch::isRelevantChange;
using tapir::indexwatch::isShortcutName;
using tapir::indexwatch::kIndexRebuildDebounceMs;
using tapir::indexwatch::needsRebuild;

}  // namespace

TEST_CASE("indexwatch: shortcut extension is case-insensitive") {
  CHECK(isShortcutName(L"foo.lnk"));
  CHECK(isShortcutName(L"foo.LNK"));
  CHECK(isShortcutName(L"foo.Lnk"));
  CHECK(isShortcutName(L"foo.lNk"));
}

TEST_CASE("indexwatch: non-shortcut names are rejected") {
  CHECK_FALSE(isShortcutName(L"foo.txt"));
  CHECK_FALSE(isShortcutName(L"foo.lnk.tmp"));
  CHECK_FALSE(isShortcutName(L"x.lnk.bak"));
  CHECK_FALSE(isShortcutName(L""));
  CHECK_FALSE(isShortcutName(L"lnk"));
  CHECK_FALSE(isShortcutName(L"foo.lnk "));
}

TEST_CASE("indexwatch: every shortcut-changing action is relevant") {
  const std::array<ChangeAction, 5> actions{{
      ChangeAction::Added,
      ChangeAction::Removed,
      ChangeAction::Modified,
      ChangeAction::RenamedOld,
      ChangeAction::RenamedNew,
  }};
  for (const ChangeAction action : actions) {
    CHECK(isRelevantChange(FileChange{action, L"Visual Studio Code.lnk"}));
  }
}

TEST_CASE("indexwatch: Other is never relevant, even for a shortcut") {
  CHECK_FALSE(isRelevantChange(FileChange{ChangeAction::Other, L"foo.lnk"}));
}

TEST_CASE("indexwatch: a relevant action on a non-shortcut is not relevant") {
  CHECK_FALSE(isRelevantChange(FileChange{ChangeAction::Added, L"foo.txt"}));
  CHECK_FALSE(isRelevantChange(FileChange{ChangeAction::Modified, L"foo.lnk.tmp"}));
}

TEST_CASE("indexwatch: a buffer overflow forces a rebuild") {
  CHECK(needsRebuild({}, true));
}

TEST_CASE("indexwatch: unrelated changes do not force a rebuild") {
  CHECK_FALSE(needsRebuild({}, false));

  const std::array<FileChange, 2> unrelated{{
      {ChangeAction::Other, L"foo.lnk"},
      {ChangeAction::Added, L"notes.txt"},
  }};
  CHECK_FALSE(needsRebuild(unrelated, false));
}

TEST_CASE("indexwatch: a mixed batch with one relevant change forces a rebuild") {
  const std::array<FileChange, 3> mixed{{
      {ChangeAction::Other, L"notes.txt"},
      {ChangeAction::Added, L"Visual Studio Code.LNK"},
      {ChangeAction::Removed, L"old.txt"},
  }};
  CHECK(needsRebuild(mixed, false));
}

TEST_CASE("indexwatch: debounce interval is 300 ms") {
  CHECK_EQ(kIndexRebuildDebounceMs, 300u);
}
