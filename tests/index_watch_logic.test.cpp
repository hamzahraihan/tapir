#include <doctest.h>

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "index_watch_logic.h"

namespace {

using tapir::indexwatch::ChangeAction;
using tapir::indexwatch::FileChange;
using tapir::indexwatch::appsFolderDebounceDelayMs;
using tapir::indexwatch::formatRebuildLine;
using tapir::indexwatch::isRelevantChange;
using tapir::indexwatch::isShortcutName;
using tapir::indexwatch::kAppsFolderBurstCapMs;
using tapir::indexwatch::kAppsFolderDebounceMs;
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

TEST_CASE("indexwatch: appsfolder debounce is longer than the start-menu one") {
  CHECK_EQ(kAppsFolderDebounceMs, 800u);
  CHECK_GT(kAppsFolderDebounceMs, kIndexRebuildDebounceMs);
  CHECK_GE(kAppsFolderDebounceMs, 750u);
  CHECK_LE(kAppsFolderDebounceMs, 1000u);
}

TEST_CASE("indexwatch: first trigger of a burst waits the full debounce") {
  CHECK_EQ(appsFolderDebounceDelayMs(0), kAppsFolderDebounceMs);
}

TEST_CASE("indexwatch: a mid-burst trigger still waits the full debounce") {
  CHECK_EQ(appsFolderDebounceDelayMs(1), kAppsFolderDebounceMs);
  CHECK_EQ(appsFolderDebounceDelayMs(700), kAppsFolderDebounceMs);
  CHECK_EQ(appsFolderDebounceDelayMs(kAppsFolderBurstCapMs -
                                     kAppsFolderDebounceMs),
           kAppsFolderDebounceMs);
}

TEST_CASE("indexwatch: near the burst cap the delay is clamped to what is left") {
  const std::uint64_t elapsed = kAppsFolderBurstCapMs - 1;
  CHECK_EQ(appsFolderDebounceDelayMs(elapsed), 1u);
  CHECK_EQ(appsFolderDebounceDelayMs(elapsed - 10), 11u);
}

TEST_CASE("indexwatch: at or past the burst cap the delay is zero") {
  CHECK_EQ(appsFolderDebounceDelayMs(kAppsFolderBurstCapMs), 0u);
  CHECK_EQ(appsFolderDebounceDelayMs(kAppsFolderBurstCapMs + 1), 0u);
  CHECK_EQ(appsFolderDebounceDelayMs(60000), 0u);
}

TEST_CASE("indexwatch: the burst cap is at least two debounces") {
  // Otherwise a burst would be cut off before even one full debounce could run.
  CHECK_GT(kAppsFolderBurstCapMs, kAppsFolderDebounceMs);
}

TEST_CASE("indexwatch: rebuild line format") {
  CHECK(formatRebuildLine("appsfolder", 412, 780) ==
        "index: rebuild (appsfolder) 412 apps 780 ms");
}

TEST_CASE("indexwatch: rebuild line format - sources, sizes, durations") {
  CHECK(formatRebuildLine("stale-on-show", 0, 0) ==
        "index: rebuild (stale-on-show) 0 apps 0 ms");
  CHECK(formatRebuildLine("startmenu", 1, 1) ==
        "index: rebuild (startmenu) 1 apps 1 ms");
  CHECK(formatRebuildLine("appsfolder", 412, 123456789) ==
        "index: rebuild (appsfolder) 412 apps 123456789 ms");
}

TEST_CASE("indexwatch: rebuild line has no trailing newline") {
  const std::string line = formatRebuildLine("appsfolder", 412, 780);
  CHECK(line.back() != '\n');
  CHECK(line.find('\n') == std::string::npos);
}
