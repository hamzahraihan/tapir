#include "app.h"

#include "clipboard.h"
#include "index.h"

#include <algorithm>
#include <span>
#include <utility>

#include "util/casefold.h"

namespace tapir {
namespace {

std::size_t visibleCount(const AppState& app) noexcept {
    const int configured = app.settings.window.maxVisibleRows;
    if (configured <= 0) return 0;
    return std::min(app.resultCount, static_cast<std::size_t>(configured));
}

void clampSelection(AppState& app) noexcept {
    const std::size_t visible = visibleCount(app);
    if (app.resultCount == 0 || visible == 0) {
        app.selected = 0;
        app.scrollOffset = 0;
        return;
    }
    if (app.selected >= app.resultCount) app.selected = app.resultCount - 1;
    app.scrollOffset = popup::ensureSelectionVisible(
        app.selected, app.scrollOffset, visible, app.resultCount);
}

} // namespace

AppState::~AppState() = default;

void app::refreshResults(AppState& app) {
    if (app.appsMode) {
        // A pending capture key belongs to the clipboard ranking; an Apps
        // re-rank must not let it leak into a later clipboard rank.
        app.captureFollowPending = false;
        app.captureFollowKey.clear();
        // AL7: a background index rebuild publishing a fresh snapshot must
        // not silently reset the selection when the query did not change.
        // Capture the selected entry's stable target BEFORE the swap below
        // (after it, result indices would address the NEW snapshot), plus
        // the reading scroll offset (AA5a-style preservation).
        const bool hadSelection = app.resultCount > 0 &&
                                  app.selected < app.resultCount &&
                                  app.selected < app.results.size();
        std::wstring previousTarget;
        if (hadSelection) {
            if (const index::App* selected = appAtResult(app, app.selected)) {
                previousTarget = selected->target;
            }
        }
        const std::size_t previousScrollOffset = app.scrollOffset;
        const bool followByTarget = hadSelection && !previousTarget.empty() &&
                                    app.rankedAppsMode &&
                                    app.rankedQuery == app.text.value();
        if (app.appIndex != nullptr) {
            auto fresh = app.appIndex->Current();
            if (fresh != nullptr && fresh != app.snapshot) app.snapshot = std::move(fresh);
        }

        if (app.rankedAppsMode && app.rankedSnapshot == app.snapshot.get() &&
            app.rankedQuery == app.text.value()) {
            return;
        }
        app.rankedSnapshot = app.snapshot.get();
        app.rankedQuery = app.text.value();
        util::CaseFold(app.rankedQuery, app.rankedFoldedQuery);
        app.rankedAppsMode = true;
        ++app.resultsRevision;

        app.resultCount = 0;
        app.selected = 0;
        app.scrollOffset = 0;
        app.hoveredRow = -1;
        if (app.snapshot == nullptr) return;

        const auto& entries = app.snapshot->entries;
        app.resultCount = fuzzy::Rank(
            std::span<const fuzzy::Entry>(entries.data(), entries.size()),
            app.rankedFoldedQuery, app.results);
        if (followByTarget && app.resultCount > 0) {
            // AL7: follow the same entry by its launch target to its new
            // position (the selectionFollowingEntryKey key rule, Z6), and
            // keep the reading viewport clamped to the new range — a
            // rebuild with unchanged content is then invisible instead of
            // a silent selection reset. Query edits keep the reset-to-top
            // (best match) behavior above.
            std::array<std::wstring_view, kMaxResults> resultTargets{};
            const std::size_t rows =
                std::min(app.resultCount, resultTargets.size());
            for (std::size_t i = 0; i < rows; ++i) {
                const std::size_t entryIndex = app.results[i].index;
                resultTargets[i] =
                    entryIndex < app.snapshot->apps.size()
                        ? std::wstring_view(app.snapshot->apps[entryIndex].target)
                        : std::wstring_view{};
            }
            app.selected = popup::selectionFollowingEntryKey(
                std::span<const std::wstring_view>(resultTargets.data(), rows),
                true, previousTarget);
            const std::size_t visible = visibleCount(app);
            const std::size_t maxOffset =
                app.resultCount > visible ? app.resultCount - visible : 0;
            app.scrollOffset =
                previousScrollOffset < maxOffset ? previousScrollOffset : maxOffset;
            if (app.selected >= app.resultCount) {
                app.selected = app.resultCount - 1;
            }
        } else {
            clampSelection(app);
        }
        return;
    }

    // Clipboard mode ranks the in-memory history; the result cache keys on the
    // history revision so a fresh capture re-ranks even with an unchanged query.
    if (!app.rankedAppsMode && app.clipboard != nullptr &&
        app.rankedClipboardRevision == app.clipboardRevision &&
        app.rankedQuery == app.text.value()) {
        return;
    }
    app.rankedQuery = app.text.value();
    util::CaseFold(app.rankedQuery, app.rankedFoldedQuery);
    app.rankedAppsMode = false;
    ++app.resultsRevision;

    // Y7.10: remember the selected entry's identity (its clipboard index)
    // across the re-rank so the selection can follow the same entry to
    // its new position (a capture usually moves entries down one slot).
    const bool hadSelection = app.resultCount > 0 &&
                              app.selected < app.resultCount &&
                              app.selected < app.results.size();
    const std::size_t previousEntryIndex =
        hadSelection ? app.results[app.selected].index : 0;
    // AA5a: a capture-follow re-rank must not move the viewport the
    // user is reading (their scrollOffset survives; selection identity
    // follows by key, AA4's scroll-on-Enter + offscreen label carry
    // the rest).
    const std::size_t previousScrollOffset = app.scrollOffset;

    app.resultCount = 0;
    app.selected = 0;
    app.scrollOffset = 0;
    app.hoveredRow = -1;
    if (app.clipboard == nullptr) {
        app.captureFollowPending = false;
        app.captureFollowKey.clear();
        return;
    }
    app.rankedClipboardRevision = app.clipboardRevision;
    app.resultCount = app.clipboard->Rank(app.rankedFoldedQuery, app.results);
    const bool followedCapture = app.captureFollowPending;
    if (app.captureFollowPending) {
        // Z6: a capture just mutated entries_ (Push before this rank), so
        // positional identity is wrong — resolve by the pre-Push text key
        // captured in the WM_CLIPBOARDUPDATE handler. Consumed once.
        const std::wstring key = app.captureFollowKey;
        app.captureFollowPending = false;
        app.captureFollowKey.clear();
        if (app.resultCount > 0) {
            std::array<std::wstring_view, kMaxResults> resultKeys{};
            const std::size_t rows =
                std::min(app.resultCount, resultKeys.size());
            for (std::size_t i = 0; i < rows; ++i) {
                const clipboard::Entry* entry =
                    app.clipboard->EntryAt(app.results[i].index);
                resultKeys[i] = entry != nullptr ? std::wstring_view(entry->text)
                                                  : std::wstring_view{};
            }
            app.selected = popup::selectionFollowingEntryKey(
                std::span<const std::wstring_view>(resultKeys.data(), rows), true, key);
        }
    } else if (hadSelection && app.resultCount > 0) {
        // K3 (kept, Z8 disposition): non-capture re-ranks (query edits,
        // pin) keep positional follow — entries_ is unchanged between
        // ranks there, so the index still names the same entry. Only a
        // capture mutates entries_ before the rank, and it now keys.
        std::array<std::size_t, kMaxResults> entryIndices{};
        const std::size_t rows =
            std::min(app.resultCount, entryIndices.size());
        for (std::size_t i = 0; i < rows; ++i) entryIndices[i] = app.results[i].index;
        app.selected = popup::selectionFollowingCapture(
            std::span<const std::size_t>(entryIndices.data(), rows), true,
            previousEntryIndex);
    }
    if (followedCapture && app.resultCount > 0) {
        // AA5a (consumed-once clears above already ran): keep the
        // reading viewport where it was, clamped to the new range —
        // clampSelection's ensureVisible would scroll the followed
        // entry into view and destroy the reading position.
        const std::size_t visible = visibleCount(app);
        const std::size_t maxOffset =
            app.resultCount > visible ? app.resultCount - visible : 0;
        app.scrollOffset =
            previousScrollOffset < maxOffset ? previousScrollOffset : maxOffset;
        if (app.selected >= app.resultCount) app.selected = app.resultCount - 1;
    } else {
        clampSelection(app);
    }
}

std::size_t app::visibleRowCount(const AppState& app) {
    return visibleCount(app);
}

const fuzzy::Result* app::resultAtRow(const AppState& app, std::size_t row) {
    const std::size_t index = app.scrollOffset + row;
    if (row >= visibleCount(app) || index >= app.resultCount) return nullptr;
    return &app.results[index];
}

const index::App* app::appAtRow(const AppState& app, std::size_t row) {
    const fuzzy::Result* result = resultAtRow(app, row);
    if (result == nullptr) return nullptr;
    return appAtEntry(app, result->index);
}

const clipboard::Entry* app::clipboardEntryAtRow(const AppState& app, std::size_t row) {
    const fuzzy::Result* result = resultAtRow(app, row);
    if (result == nullptr || app.clipboard == nullptr) return nullptr;
    return app.clipboard->EntryAt(result->index);
}

const index::App* app::appAtEntry(const AppState& app, std::size_t entryIndex) {
    if (app.snapshot == nullptr || entryIndex >= app.snapshot->apps.size()) return nullptr;
    return &app.snapshot->apps[entryIndex];
}

const index::App* app::appAtResult(const AppState& app, std::size_t resultIndex) {
    if (resultIndex >= app.resultCount || resultIndex >= app.results.size()) return nullptr;
    return appAtEntry(app, app.results[resultIndex].index);
}

// The returned view points into app.snapshot's stable string storage; copy it in the
// same message if a snapshot swap can follow.
std::wstring_view app::ghostTitle(const AppState& app) noexcept {
    if (!app.appsMode || app.text.value().empty() || app.resultCount == 0) return {};
    // The ghost completes the SELECTED result (selection follows arrows);
    // at the top result this is the familiar best-match completion.
    if (app.selected >= app.resultCount) return {};
    const index::App* selected = appAtResult(app, app.selected);
    return selected != nullptr ? selected->name : std::wstring_view{};
}

void app::moveSelection(AppState& app, int delta) {
    if (app.resultCount == 0) return;
    const std::int64_t next = static_cast<std::int64_t>(app.selected) + delta;
    app.selected = static_cast<std::size_t>(std::clamp<std::int64_t>(
        next, 0, static_cast<std::int64_t>(app.resultCount - 1)));
    // Keyboard/AT navigation owns the selection now: a parked mouse row
    // must not keep a phantom hover beside it (wheel/hover set it again).
    app.hoveredRow = -1;
    clampSelection(app);
}

void app::scrollResults(AppState& app, int notches) {
    if (app.resultCount == 0) return;
    // Range-clamp only: the wheel scrolls the view independently of the
    // selection (which does not move). Running clampSelection here would
    // snap the offset back whenever the selection sits outside the new
    // window, cancelling the scroll.
    app.scrollOffset = popup::wheelScrollOffset(
        app.resultCount, visibleCount(app), app.scrollOffset, notches);
    app.hoveredRow = -1;
}

bool app::launchSelected(AppState& app, std::wstring& failureReason,
                         DWORD* errorCode) {
    failureReason.clear();
    if (errorCode != nullptr) *errorCode = 0;
    if (app.demoMode) return false;
    if (!app.appsMode) return false;
    const index::App* selected = appAtResult(app, app.selected);
    if (selected == nullptr) return false;
    const index::Index::LaunchResult launched =
        index::Index::Launch(*selected, app.popup);
    if (launched.ok && app.appIndex != nullptr) app.appIndex->RecordLaunch(*selected);
    if (!launched.ok) {
        failureReason = launched.reason;
        if (errorCode != nullptr) *errorCode = launched.errorCode;
    }
    return launched.ok;
}

} // namespace tapir
