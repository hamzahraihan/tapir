#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <string_view>
#include <vector>

#include "config.h"
#include "fuzzy.h"
#include "history_codec.h"

namespace tapir::clipboard {

// Display category of a clipboard copy. Image is reserved for future non-text
// payloads; text-only v1 never produces it.
enum class ClipboardKind : std::uint8_t { Text, Link, Code, Path, Image };

// One captured clipboard entry. `text` is the raw copy preserved for a future
// paste; `folded` is the case-folded normalized preview used by the fuzzy
// scorer. The single-line display preview is derived from `text` on demand
// (History::PreviewAt) instead of being stored as a third copy of every
// entry. `kind` is derived from the RAW text (Z8.9: the flattened preview
// destroys line-start code evidence) and is not persisted. `filetime`
// and `pinned` are the persisted fields from the settled history.dat record
// format.
struct Entry {
  std::wstring text;
  std::wstring folded;
  // True when `folded` has the same code-unit count as the derived preview,
  // so scorer match positions map back onto the preview text 1:1.
  bool aligned = true;
  ClipboardKind kind = ClipboardKind::Text;
  std::uint64_t filetime = 0;
  bool pinned = false;
};

// Pure helpers shared with the renderer. None of these touch Win32 or the
// clipboard, and none of them log payload text.
// Plain-word label for a kind (details footer, accessibility subtitle).
std::wstring_view KindLabel(ClipboardKind kind) noexcept;
// X2: Text/Code previews are prose/code snippets whose titles take a
// simple tail ellipsis. Link/Path keep their tail-aware (last-component)
// form instead; Image titles are not free text.
bool UsesSimpleTailEllipsis(ClipboardKind kind) noexcept;
ClipboardKind Classify(std::wstring_view text) noexcept;
std::wstring NormalizePreview(std::wstring_view text);
std::wstring RelativeTime(std::uint64_t filetime, std::uint64_t nowFiletime);

// AG8b: milliseconds until the relative stamp for `filetime` can change at
// its next minute boundary, or 0 when no minute tick is owed (hour/day/...
// stamps change on coarser boundaries). Age-aligned, not wall-clock
// aligned: `just now` flips to `1 minute ago` exactly 60 s after the copy,
// so the open popup's single one-minute redraw timer fires precisely when
// a visible label changes.
std::uint64_t RelativeTimeMsToNextChange(std::uint64_t filetime,
                                         std::uint64_t nowFiletime) noexcept;
// Absolute local label for a FILETIME entry timestamp: "HH:MM" when it
// falls on the same local day as `nowFiletime`, else "DD Mon HH:MM"
// (plus the year when it is not `nowFiletime`'s year, AE minors).
// AV8: a zero timestamp reads "just now" - the same rule RelativeTime
// applies to the row - so the row and the details footer never disagree
// about the same entry. Converts FILETIME to local time; reads no
// clipboard state and logs nothing.
std::wstring AbsoluteTime(std::uint64_t filetime, std::uint64_t nowFiletime);

// Privacy-relevant facts observed from a clipboard payload. CanUploadToCloudClipboard
// is deliberately absent: it never blocks capture and is ignored by design.
struct PrivacyFacts {
  bool excludePresent = false;        // ExcludeClipboardContentFromMonitorProcessing present
  bool canIncludePresent = false;     // CanIncludeInClipboardHistory present
  bool canIncludeValueValid = false;  // the DWORD was read with the expected size
  std::uint32_t canIncludeValue = 0;
};

enum class Privacy { Allow, Block };

// Pure privacy gate. An Exclude format blocks outright; a present
// CanIncludeInClipboardHistory blocks unless it is readable and exactly 1 (any
// other value fails closed); everything else is allowed. CanUploadToCloudClipboard
// is ignored.
Privacy EvaluatePrivacy(const PrivacyFacts& facts) noexcept;

// Case-insensitive match of an executable file name against the ignore list.
bool IsIgnored(std::wstring_view executableName,
               const std::vector<std::wstring>& ignoreList);

// In-memory clipboard history, used on the UI thread only. Entries are ordered
// newest first, so index 0 is the most recent copy. Caps and dedupe apply on
// every Push. `Rank` keeps an empty query in recency order (newest first) while
// any non-empty query is scored through the shared fuzzy engine. The query
// passed to `Rank` must already be case-folded (see `util::CaseFold`); the
// fuzzy scorer never folds the query internally.
class History {
 public:
  explicit History(const Settings::History& limits);

  void ApplyLimits(const Settings::History& limits);

  // Stores `text` unless it is empty, oversized, or a consecutive duplicate of
  // the newest entry. A repeat copies to the top. Returns true when the history
  // changed (the caller refreshes the visible list).
  bool Push(std::wstring text, std::uint64_t filetime = 0);
  // AE13: true when `text` exceeds the per-entry byte cap Push enforces
  // (a zero cap means unbounded). Capture uses it to tell a too-large
  // copy (surfaced in the status line) from an ordinary no-change.
  bool IsOversized(std::wstring_view text) const noexcept;
  bool SetPinned(std::size_t index, bool pinned);
  bool Remove(std::size_t index);
  bool ClearUnpinned();
  // Session-only single-level undo: every successful Remove/ClearUnpinned
  // snapshots the removed entries with their original indices (a new
  // removal replaces the snapshot). UndoRemove re-inserts them at those
  // indices and consumes the snapshot; a structural change since the
  // removal (a new capture moving entries, cap eviction, Load) invalidates
  // it, since recorded indices would no longer name the same slots.
  // Returns how many entries were restored (0 when there is nothing to
  // undo) and, when non-zero, the entries_ index of the first one restored.
  std::size_t UndoRemove(std::size_t& restoredCount, std::size_t& firstIndex);
  // True while UndoRemove would restore something (session-only snapshot).
  bool HasUndoSnapshot() const noexcept { return !undoSnapshot_.empty(); }
  void Load(const history::Records& records);
  history::Records ToRecords() const;

  const std::vector<Entry>& Entries() const noexcept { return entries_; }
  std::size_t Count() const noexcept { return entries_.size(); }
  const Entry* EntryAt(std::size_t index) const noexcept;
  // Single-line display preview for entries_[index], derived from the raw
  // text. The returned view points into a lazily built cache and stays
  // valid until the next structural change or ReleaseDerived(); callers
  // copy it out immediately (one row build / one accessibility call).
  std::wstring_view PreviewAt(std::size_t index) const;
  // Drops the derived previews and fuzzy views, leaving only raw text and
  // folded forms resident. Called when the popup hides; the caches rebuild
  // lazily on the next Rank/PreviewAt.
  void ReleaseDerived() noexcept;
  std::size_t Rank(std::wstring_view query,
                   std::span<fuzzy::Result> out) const noexcept;
  std::uint64_t revision() const noexcept { return revision_; }

 private:
  void ApplyCaps();
  void Rebuild();
  void EnsureDerived() const noexcept;

  std::size_t maxEntries_ = 0;
  std::size_t maxEntryBytes_ = 0;
  std::vector<Entry> entries_;       // newest first
  // Removed entries awaiting a possible undo: (original index, entry copy)
  // in ascending index order. Memory only; never persisted.
  std::vector<std::pair<std::size_t, Entry>> undoSnapshot_;
  // Derived caches, rebuilt lazily by EnsureDerived and invalidated by
  // Rebuild: previews_[i] is the normalized display form of entries_[i],
  // and fuzzy_ holds views into previews_ and entries_[i].folded.
  mutable std::vector<std::wstring> previews_;
  mutable std::vector<fuzzy::Entry> fuzzy_;
  std::uint64_t revision_ = 0;
};

bool WriteOwnText(const std::wstring& text);
void clearOwnWriteMarker() noexcept;

// Reads the current clipboard, applies the privacy gate and the capture-only
// ignore list, and stores the text in `out` when allowed. Returns true when the
// history changed. A locked clipboard after brief retries is skipped (false).
bool CaptureUpdate(const Settings::History& limits, History& out);

// AE13: outcome-aware capture. Privacy-blocked and ignored copies stay
// NoChange (silent, fail-closed); a copy over the per-entry cap is
// TooLarge so the window layer can surface one status notice instead
// of the copy vanishing silently. AH6: a copy carrying no text format at
// all (image, files, ...) is NonText - not a privacy case - so the UI can
// say once that only text is saved; a present-but-empty text stays
// NoChange.
enum class CaptureOutcome { NoChange, Changed, TooLarge, NonText };
CaptureOutcome CaptureUpdateOutcome(const Settings::History& limits, History& out);

}  // namespace tapir::clipboard