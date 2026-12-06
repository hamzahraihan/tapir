#pragma once

#include <windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "anim.h"
#include "config.h"
#include "config_file.h"
#include "fuzzy.h"
#include "gfx.h"
#include "input.h"
#include "popup_logic.h"
#include "util/latency_probe.h"
#include "util/start_menu_watcher.h"

namespace tapir {

namespace index {
struct App;
class Index;
struct Snapshot;
} // namespace index

namespace clipboard {
class History;
struct Entry;
} // namespace clipboard

inline constexpr std::size_t kMaxResults = 256;
inline constexpr std::size_t kMaxMoreActions = 4;
inline constexpr unsigned int kIndexReadyMessage = WM_APP + 1;
inline constexpr unsigned int kSettingsChangedMessage = WM_APP + 2;
inline constexpr UINT kProfileMessage = WM_APP + 5;
inline constexpr unsigned int kStartMenuChangedMessage = WM_APP + 7;

struct AppState {
    ~AppState();

    HWND popup = nullptr;
    HWND previous = nullptr;
    int hotkeyId = 1;
    config_file::Watcher configWatcher;
    bool visible = false;
    Settings settings = defaultSettings();
    bool demoMode = false;
    std::wstring demoQuery;
    std::unique_ptr<gfx::Context> gfx;
    input::TextBuffer text;
    bool appsMode = true;
    bool focused = false;
    bool pasteActive = false;
    std::uint64_t deactivationTick = 0;
    bool selfWritePending = false;
    bool restartRequested = false;
    unsigned dpi = 96;
    anim::Timeline showAnimation;
    bool showTimerActive = false;
    POINT showFinalPos{};
    anim::Timeline selectionAnimation;
    bool selectionTimerActive = false;
    std::size_t selectionFromRow = 0;
    std::size_t selectionToRow = 0;
    anim::Timeline compactAnimation;
    bool compactTimerActive = false;
    int compactFromHeightDip = 0;
    int compactToHeightDip = 0;

    std::unique_ptr<index::Index> appIndex;
    std::unique_ptr<util::StartMenuWatcher> startMenuWatcher;
    bool indexRebuildTimerActive = false;
    std::shared_ptr<const index::Snapshot> snapshot;
    std::unique_ptr<clipboard::History> clipboard;
    std::uint64_t clipboardRevision = 0;
    bool historySaveTimerActive = false;
    std::array<fuzzy::Result, kMaxResults> results{};
    // Bumped whenever refreshResults actually re-ranks, so window.cpp can emit
    // an accessibility structure event only when the visible data changed.
    std::uint64_t resultsRevision = 0;
    std::size_t resultCount = 0;
    std::size_t selected = 0;
    std::size_t scrollOffset = 0;
    int hoveredRow = -1;
    float detailsScrollDip = 0;
    const clipboard::Entry* detailsEntry = nullptr;
    std::wstring rankedQuery;
    // Pre-folded copy of rankedQuery, updated alongside it. Reused buffer;
    // no allocation after the first keystroke of the session.
    std::wstring rankedFoldedQuery;
    const index::Snapshot* rankedSnapshot = nullptr;
    bool rankedAppsMode = true;
    std::uint64_t rankedClipboardRevision = 0;
    bool moreMenuOpen = false;
    // The transient failure sentence in the command bar (#77). Empty while
    // nothing has failed; replaced, never stacked; cleared on the next
    // keystroke, mode switch or hide.
    std::wstring statusText;
    std::wstring moreFilter;
    std::size_t moreSelected = 0;
    std::size_t moreCount = 0;
    std::array<popup::MoreItem, kMaxMoreActions> moreItems{};
    LatencyProbe probe;
    bool probeIndexReady = false;
};

namespace app {

void refreshResults(AppState& app);
std::size_t visibleRowCount(const AppState& app);
const fuzzy::Result* resultAtRow(const AppState& app, std::size_t row);
const index::App* appAtRow(const AppState& app, std::size_t row);
const clipboard::Entry* clipboardEntryAtRow(const AppState& app, std::size_t row);
const index::App* appAtEntry(const AppState& app, std::size_t entryIndex);
const index::App* appAtResult(const AppState& app, std::size_t resultIndex);
std::wstring_view ghostTitle(const AppState& app) noexcept;
void moveSelection(AppState& app, int delta);
void scrollResults(AppState& app, int notches);
bool launchSelected(AppState& app);

} // namespace app
} // namespace tapir
