#include "clipboard.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <malloc.h>
#include <cstring>
#include <vector>

namespace tapir::clipboard {
namespace {

bool ownWritePending = false;

bool IsPreviewWhitespace(wchar_t ch) noexcept {
  if (ch <= 0x20) return true;
  switch (ch) {
    case 0x00A0:
    case 0x1680:
    case 0x2000:
    case 0x2001:
    case 0x2002:
    case 0x2003:
    case 0x2004:
    case 0x2005:
    case 0x2006:
    case 0x2007:
    case 0x2008:
    case 0x2009:
    case 0x200A:
    case 0x2028:
    case 0x2029:
    case 0x202F:
    case 0x205F:
    case 0x3000:
      return true;
    default:
      return false;
  }
}

bool IsAsciiAlpha(wchar_t ch) noexcept {
  return (ch >= L'A' && ch <= L'Z') || (ch >= L'a' && ch <= L'z');
}

bool IsAsciiDigit(wchar_t ch) noexcept {
  return ch >= L'0' && ch <= L'9';
}

bool IsWordChar(wchar_t ch) noexcept {
  return IsAsciiAlpha(ch) || IsAsciiDigit(ch) || ch == L'_';
}

wchar_t AsciiLower(wchar_t ch) noexcept {
  return (ch >= L'A' && ch <= L'Z') ? ch + (L'a' - L'A') : ch;
}

bool StartsWithIgnoreCase(std::wstring_view text, std::wstring_view prefix) noexcept {
  if (text.size() < prefix.size()) return false;
  for (std::size_t i = 0; i < prefix.size(); ++i) {
    if (AsciiLower(text[i]) != AsciiLower(prefix[i])) return false;
  }
  return true;
}

bool EqualsWordIgnoreCase(std::wstring_view text,
                          std::wstring_view lowerWord) noexcept {
  if (text.size() != lowerWord.size()) return false;
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (AsciiLower(text[i]) != lowerWord[i]) return false;
  }
  return true;
}

// Y6: a syntax signal in the remainder of a keyword's line — punctuation
// prose sentences do not carry after their first word.
bool LineHasSyntaxSignal(std::wstring_view rest) noexcept {
  for (const wchar_t ch : rest) {
    if (ch == L';' || ch == L'{' || ch == L'}' || ch == L'(' || ch == L'=' ||
        ch == L'<') {
      return true;
    }
  }
  return rest.find(L"->") != std::wstring_view::npos ||
         rest.find(L"::") != std::wstring_view::npos;
}

// Y6: a listed keyword as the FIRST word of some line, with syntax
// evidence on that line (or a '#' preprocessor prefix, which prose
// never carries). A bare keyword anywhere ("select the return class")
// no longer suffices — that mis-tiered ordinary prose as Code.
bool HasLineStartKeywordWithSyntax(
    std::wstring_view text,
    const std::wstring_view* keywords, std::size_t keywordCount) noexcept {
  std::size_t pos = 0;
  while (pos <= text.size()) {
    const std::size_t lineEnd = text.find(L'\n', pos);
    const std::wstring_view line =
        text.substr(pos, lineEnd == std::wstring_view::npos
                             ? std::wstring_view::npos
                             : lineEnd - pos);
    std::size_t i = 0;
    while (i < line.size() &&
           (line[i] == L' ' || line[i] == L'\t' || line[i] == L'\r')) {
      ++i;
    }
    bool hash = false;
    if (i < line.size() && line[i] == L'#') {
      hash = true;
      ++i;
      while (i < line.size() && (line[i] == L' ' || line[i] == L'\t')) ++i;
    }
    const std::size_t wordStart = i;
    while (i < line.size() && IsWordChar(line[i])) ++i;
    const std::wstring_view word = line.substr(wordStart, i - wordStart);
    if (!word.empty()) {
      for (std::size_t k = 0; k < keywordCount; ++k) {
        if (EqualsWordIgnoreCase(word, keywords[k]) &&
            (hash || LineHasSyntaxSignal(line.substr(i)))) {
          return true;
        }
      }
    }
    if (lineEnd == std::wstring_view::npos) break;
    pos = lineEnd + 1;
  }
  return false;
}

// Y6: syntax density anywhere in the text, independent of keywords:
// a fat arrow, or statement punctuation combined with block/assignment/
// scope punctuation.
bool HasStrongSyntaxDensity(std::wstring_view text) noexcept {
  if (text.find(L"=>") != std::wstring_view::npos) return true;
  if (text.find(L';') == std::wstring_view::npos) return false;
  return text.find(L'{') != std::wstring_view::npos ||
         text.find(L'}') != std::wstring_view::npos ||
         text.find(L'=') != std::wstring_view::npos ||
         text.find(L"::") != std::wstring_view::npos;
}

// Y7.9: relative-path evidence in a single token (no whitespace, so
// prose sentences never qualify; no "://" scheme, so URLs keep their
// own handling): a dot/tilde-led relative prefix, or a separator whose
// final component carries an extension dot ("src\\main.cpp",
// "docs/ui-spec.md"). "and/or" has neither and stays Text.
bool IsRelativePathEvidence(std::wstring_view text) noexcept {
  for (const wchar_t ch : text) {
    if (ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n') return false;
  }
  if (text.find(L"://") != std::wstring_view::npos) return false;
  if (StartsWithIgnoreCase(text, L"./") || StartsWithIgnoreCase(text, L"../") ||
      StartsWithIgnoreCase(text, L".\\") ||
      StartsWithIgnoreCase(text, L"..\\") ||
      StartsWithIgnoreCase(text, L"~/") || StartsWithIgnoreCase(text, L"~\\")) {
    return true;
  }
  const std::size_t backSep = text.find_last_of(L'\\');
  const std::size_t fwdSep = text.find_last_of(L'/');
  const std::size_t lastSep =
      backSep == std::wstring_view::npos ? fwdSep
      : fwdSep == std::wstring_view::npos ? backSep
                                          : std::max(backSep, fwdSep);
  if (lastSep == std::wstring_view::npos || lastSep + 1 >= text.size()) {
    return false;
  }
  const std::wstring_view last = text.substr(lastSep + 1);
  return last.find(L'.') != std::wstring_view::npos;
}

std::wstring MakePreview(std::wstring_view text) {
  return NormalizePreview(text);
}

// Owns the clipboard for the duration of one capture. OpenClipboard can fail
// while another application holds it, so retry briefly and then skip.
class ClipboardScope {
 public:
  ClipboardScope() = default;
  ClipboardScope(const ClipboardScope&) = delete;
  ClipboardScope& operator=(const ClipboardScope&) = delete;
  ~ClipboardScope() {
    if (opened_) ::CloseClipboard();
  }

  bool TryOpen() {
    for (int attempt = 0; attempt < 5; ++attempt) {
      if (::OpenClipboard(nullptr)) {
        opened_ = true;
        return true;
      }
      ::Sleep(30);
    }
    return false;
  }

 private:
  bool opened_ = false;
};

UINT ExcludeFormat() {
  static const UINT id =
      ::RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
  return id;
}

UINT CanIncludeFormat() {
  static const UINT id =
      ::RegisterClipboardFormatW(L"CanIncludeInClipboardHistory");
  return id;
}

class GlobalMemory {
public:
  explicit GlobalMemory(HGLOBAL memory) noexcept : memory_(memory) {}
  GlobalMemory(const GlobalMemory&) = delete;
  GlobalMemory& operator=(const GlobalMemory&) = delete;
  ~GlobalMemory() {
    if (memory_ != nullptr) ::GlobalFree(memory_);
  }

  bool valid() const noexcept { return memory_ != nullptr; }
  void* lock() noexcept { return ::GlobalLock(memory_); }
  void unlock() noexcept { ::GlobalUnlock(memory_); }
  HGLOBAL get() const noexcept { return memory_; }
  void release() noexcept { memory_ = nullptr; }

private:
  HGLOBAL memory_;
};

bool FormatPresent(UINT target) {
  for (UINT format = ::EnumClipboardFormats(0); format != 0;
       format = ::EnumClipboardFormats(format)) {
    if (format == target) return true;
  }
  return false;
}

PrivacyFacts InspectPrivacy() {
  PrivacyFacts facts;
  facts.excludePresent = FormatPresent(ExcludeFormat());
  if (!FormatPresent(CanIncludeFormat())) return facts;

  facts.canIncludePresent = true;
  HANDLE data = ::GetClipboardData(CanIncludeFormat());
  if (data == nullptr || ::GlobalSize(data) != sizeof(DWORD)) {
    // Missing or unexpected payload size: fail closed.
    return facts;
  }
  const auto* value = static_cast<const DWORD*>(::GlobalLock(data));
  if (value == nullptr) return facts;
  facts.canIncludeValue = *value;
  facts.canIncludeValueValid = true;
  ::GlobalUnlock(data);
  return facts;
}

// Executable file name (basename with extension) of the app that owns the
// clipboard, falling back to the foreground window. Empty when unreadable.
std::wstring SourceExecutableName() {
  DWORD pid = 0;
  HWND owner = ::GetClipboardOwner();
  if (owner != nullptr) ::GetWindowThreadProcessId(owner, &pid);
  if (pid == 0) {
    HWND foreground = ::GetForegroundWindow();
    if (foreground != nullptr) ::GetWindowThreadProcessId(foreground, &pid);
  }
  if (pid == 0) return {};

  HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (process == nullptr) return {};

  std::wstring path;
  std::vector<wchar_t> buffer(MAX_PATH);
  for (;;) {
    DWORD size = static_cast<DWORD>(buffer.size());
    if (::QueryFullProcessImageNameW(process, 0, buffer.data(), &size)) {
      path.assign(buffer.data(), size);
      break;
    }
    if (::GetLastError() != ERROR_INSUFFICIENT_BUFFER) break;
    buffer.resize(buffer.size() * 2);
  }
  ::CloseHandle(process);

  const std::size_t slash = path.find_last_of(L"\\/");
  if (slash != std::wstring::npos) path.erase(0, slash + 1);
  return path;
}

std::uint64_t NowFileTime() noexcept {
  FILETIME time{};
  ::GetSystemTimeAsFileTime(&time);
  return (static_cast<std::uint64_t>(time.dwHighDateTime) << 32) |
         time.dwLowDateTime;
}

std::wstring ReadUnicodeText() {
  HANDLE data = ::GetClipboardData(CF_UNICODETEXT);
  if (data == nullptr) return {};
  const auto* text = static_cast<const wchar_t*>(::GlobalLock(data));
  if (text == nullptr) return {};
  std::wstring result(text);
  ::GlobalUnlock(data);
  return result;
}

}  // namespace

std::wstring NormalizePreview(std::wstring_view text) {
  std::wstring preview;
  preview.reserve(text.size());
  bool pendingSpace = false;
  for (const wchar_t ch : text) {
    if (IsPreviewWhitespace(ch)) {
      if (!preview.empty()) pendingSpace = true;
      continue;
    }
    if (pendingSpace) {
      preview.push_back(L' ');
      pendingSpace = false;
    }
    preview.push_back(ch);
  }
  return preview;
}

std::wstring_view KindLabel(ClipboardKind kind) noexcept {
  switch (kind) {
    case ClipboardKind::Link: return L"Link";
    case ClipboardKind::Code: return L"Code";
    case ClipboardKind::Path: return L"Path";
    case ClipboardKind::Image: return L"Image";
    case ClipboardKind::Text: return L"Text";
  }
  return L"Text";
}

bool UsesSimpleTailEllipsis(ClipboardKind kind) noexcept {
  return kind == ClipboardKind::Text || kind == ClipboardKind::Code;
}

ClipboardKind Classify(std::wstring_view text) noexcept {
  // Trimmed-start semantics: classification keys off the first real
  // character, so leading whitespace/newlines (common in copied text, and
  // Unicode spaces in raw copies — Z8.9 classifies the RAW text) do not
  // defeat it, and a scheme mentioned mid-sentence is not a Link.
  // Trailing preview-whitespace trims too, so a copied path ending in a
  // newline keeps its single-token path evidence.
  while (!text.empty() && IsPreviewWhitespace(text.front())) {
    text.remove_prefix(1);
  }
  while (!text.empty() && IsPreviewWhitespace(text.back())) {
    text.remove_suffix(1);
  }
  if (text.empty()) return ClipboardKind::Text;

  if (StartsWithIgnoreCase(text, L"http://") ||
      StartsWithIgnoreCase(text, L"https://") ||
      StartsWithIgnoreCase(text, L"www.")) {
    return ClipboardKind::Link;
  }

  if (text.size() >= 3 && IsAsciiAlpha(text[0]) && text[1] == L':' &&
      (text[2] == L'\\' || text[2] == L'/')) {
    return ClipboardKind::Path;
  }
  if (text.size() >= 2 && text[0] == L'\\' && text[1] == L'\\') {
    return ClipboardKind::Path;
  }

  if ((text.front() == L'{' || text.front() == L'[') &&
      text.find(L':') != std::wstring_view::npos) {
    return ClipboardKind::Code;
  }

  // Y7.9: relative paths (single-token evidence) are Paths, checked
  // before Code so a path segment never reads as a keyword.
  if (IsRelativePathEvidence(text)) return ClipboardKind::Path;

  // Y6: Code needs evidence, not a bare keyword anywhere: a keyword at
  // a line start with syntax on that line (or a '#' preprocessor), or
  // strong syntax density anywhere. Prose that merely mentions
  // "select"/"return"/"class" stays Text.
  static constexpr std::wstring_view keywords[] = {
      L"function", L"const",   L"class",  L"def",     L"import", L"public",
      L"private",  L"namespace", L"struct", L"enum",  L"template", L"include",
      L"define",   L"return",  L"void",   L"await",   L"async",   L"var",
      L"select",
  };
  if (HasLineStartKeywordWithSyntax(
          text, keywords, sizeof(keywords) / sizeof(keywords[0])) ||
      HasStrongSyntaxDensity(text)) {
    return ClipboardKind::Code;
  }

  return ClipboardKind::Text;
}

std::wstring RelativeTime(std::uint64_t filetime, std::uint64_t nowFiletime) {
  constexpr std::uint64_t ticksPerSecond = 10'000'000ull;
  constexpr std::uint64_t ticksPerMinute = 60ull * ticksPerSecond;
  constexpr std::uint64_t ticksPerHour = 60ull * ticksPerMinute;
  constexpr std::uint64_t ticksPerDay = 24ull * ticksPerHour;

  if (filetime == 0 || filetime > nowFiletime) return L"just now";
  const std::uint64_t delta = nowFiletime - filetime;
  if (delta < ticksPerMinute) return L"just now";
  // AF9: words throughout the scale — "5m" read as minute/month
  // ambiguously and switched notation mid-scale; every band now uses
  // the same spelled-out unit style (months/years already did).
  if (delta < ticksPerHour) {
    const std::uint64_t minutes = delta / ticksPerMinute;
    return std::to_wstring(minutes) +
           (minutes == 1 ? L" minute ago" : L" minutes ago");
  }
  if (delta < ticksPerDay) {
    const std::uint64_t hours = delta / ticksPerHour;
    return std::to_wstring(hours) +
           (hours == 1 ? L" hour ago" : L" hours ago");
  }
  const std::uint64_t days = delta / ticksPerDay;
  if (days < 30) {
    return std::to_wstring(days) + (days == 1 ? L" day ago" : L" days ago");
  }
  // Z8.8/AA7.11: months/years past the day band in plain words ("400d
  // ago" and the cryptic "1mo ago" told the user nothing). Month = 30
  // days, year = 365 days.
  if (days < 365) {
    const std::uint64_t months = days / 30;
    return std::to_wstring(months) + (months == 1 ? L" month ago" : L" months ago");
  }
  const std::uint64_t years = days / 365;
  return std::to_wstring(years) + (years == 1 ? L" year ago" : L" years ago");
}

std::uint64_t RelativeTimeMsToNextChange(std::uint64_t filetime,
                                         std::uint64_t nowFiletime) noexcept {
  constexpr std::uint64_t ticksPerMs = 10'000ull;
  constexpr std::uint64_t ticksPerMinute = 60ull * 10'000'000ull;
  constexpr std::uint64_t ticksPerHour = 60ull * ticksPerMinute;
  // A zero/future stamp reads "just now" (RelativeTime) and flips one
  // minute after now; anything under an hour flips on its age minute.
  const std::uint64_t delta =
      (filetime == 0 || filetime >= nowFiletime) ? 0 : nowFiletime - filetime;
  if (delta >= ticksPerHour) return 0;
  const std::uint64_t intoMinute = delta % ticksPerMinute;
  const std::uint64_t ms = (ticksPerMinute - intoMinute) / ticksPerMs;
  return ms == 0 ? 1 : ms;
}

std::wstring AbsoluteTime(std::uint64_t filetime, std::uint64_t nowFiletime) {
  // AV8: one rule for a missing stamp on both surfaces - the row's
  // RelativeTime already says "just now", so the pane footer says it too
  // instead of going blank for the same entry.
  if (filetime == 0) return L"just now";
  const auto toLocal = [](std::uint64_t ticks, SYSTEMTIME& out) {
    const FILETIME ft{static_cast<DWORD>(ticks & 0xffffffffull),
                      static_cast<DWORD>(ticks >> 32)};
    FILETIME local{};
    return FileTimeToLocalFileTime(&ft, &local) != FALSE &&
           FileTimeToSystemTime(&local, &out) != FALSE;
  };
  SYSTEMTIME when{};
  SYSTEMTIME now{};
  if (!toLocal(filetime, when) || !toLocal(nowFiletime, now)) return {};
  wchar_t buffer[48];
  // AA7.11: 12-hour clock with AM/PM; the date-prefix shape is unchanged.
  unsigned hour12 = when.wHour % 12;
  if (hour12 == 0) hour12 = 12;
  const wchar_t* meridiem = when.wHour < 12 ? L"AM" : L"PM";
  if (when.wYear == now.wYear && when.wMonth == now.wMonth && when.wDay == now.wDay) {
    swprintf_s(buffer, L"%u:%02u %s", hour12, when.wMinute, meridiem);
  } else {
    static constexpr const wchar_t* kMonths[] = {L"Jan", L"Feb", L"Mar", L"Apr",
                                                 L"May", L"Jun", L"Jul", L"Aug",
                                                 L"Sep", L"Oct", L"Nov", L"Dec"};
    const wchar_t* month = (when.wMonth >= 1 && when.wMonth <= 12)
                               ? kMonths[when.wMonth - 1]
                               : L"???";
    if (when.wYear != now.wYear) {
      swprintf_s(buffer, L"%u %s %u %u:%02u %s", when.wDay, month,
                 static_cast<unsigned>(when.wYear), hour12, when.wMinute,
                 meridiem);
    } else {
      swprintf_s(buffer, L"%u %s %u:%02u %s", when.wDay, month, hour12, when.wMinute,
                 meridiem);
    }
  }
  return buffer;
}

History::History(const Settings::History& limits)
    : maxEntries_(limits.maxEntries > 0 ? static_cast<std::size_t>(limits.maxEntries)
                                         : 0),
      maxEntryBytes_(limits.maxEntryBytes > 0
                         ? static_cast<std::size_t>(limits.maxEntryBytes)
                         : 0) {}

void History::ApplyLimits(const Settings::History& limits) {
  const std::size_t entries = limits.maxEntries > 0
                                  ? static_cast<std::size_t>(limits.maxEntries)
                                  : 0;
  const std::size_t bytes = limits.maxEntryBytes > 0
                                ? static_cast<std::size_t>(limits.maxEntryBytes)
                                : 0;
  if (entries == maxEntries_ && bytes == maxEntryBytes_) return;

  maxEntries_ = entries;
  maxEntryBytes_ = bytes;
  const auto previous = entries_.size();
  ApplyCaps();
  if (entries_.size() == previous) return;
  Rebuild();
  ++revision_;
}

void History::ApplyCaps() {
  bool erased = false;
  const auto entryBytes = [](const Entry& entry) {
    return entry.text.size() * sizeof(wchar_t);
  };
  // The per-entry size cap applies to pinned entries too (ADR-0005); only
  // the count cap below exempts them.
  if (maxEntryBytes_ > 0) {
    erased = std::erase_if(entries_, [this, entryBytes](const Entry& entry) {
               return entryBytes(entry) > maxEntryBytes_;
             }) > 0;
  }
  if (maxEntries_ > 0) {
    std::size_t keep = maxEntries_;
    for (std::size_t i = 0; i < entries_.size();) {
      if (entries_[i].pinned) {
        ++i;
      } else if (keep > 0) {
        --keep;
        ++i;
      } else {
        entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(i));
        erased = true;
      }
    }
  }
  // Total pinned bytes are bounded by maxEntries * maxEntryBytes
  // (ADR-0005); evict the oldest pinned entries until within budget.
  if (maxEntries_ > 0 && maxEntryBytes_ > 0) {
    const std::size_t budget = maxEntries_ * maxEntryBytes_;
    std::size_t pinnedBytes = 0;
    for (const Entry& entry : entries_) {
      if (entry.pinned) pinnedBytes += entryBytes(entry);
    }
    for (std::size_t i = entries_.size(); i-- > 0 && pinnedBytes > budget;) {
      if (!entries_[i].pinned) continue;
      pinnedBytes -= entryBytes(entries_[i]);
      entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(i));
      erased = true;
    }
  }
  // Evicted entries can be megabytes of text; return their pages to the OS
  // rather than retaining them in the heap arena.
  if (erased) {
    // Indices behind the undo snapshot no longer name the same slots.
    undoSnapshot_.clear();
    _heapmin();
  }
}


Privacy EvaluatePrivacy(const PrivacyFacts& facts) noexcept {
  if (facts.excludePresent) return Privacy::Block;
  if (facts.canIncludePresent) {
    if (!facts.canIncludeValueValid) return Privacy::Block;
    if (facts.canIncludeValue != 1) return Privacy::Block;
  }
  return Privacy::Allow;
}

bool IsIgnored(std::wstring_view executableName,
               const std::vector<std::wstring>& ignoreList) {
  if (executableName.empty() || ignoreList.empty()) return false;
  std::wstring foldedName;
  fuzzy::FoldInto(executableName, foldedName);
  for (const std::wstring& candidate : ignoreList) {
    std::wstring foldedCandidate;
    fuzzy::FoldInto(candidate, foldedCandidate);
    if (foldedCandidate == foldedName) return true;
  }
  return false;
}

bool History::IsOversized(std::wstring_view text) const noexcept {
  return maxEntryBytes_ > 0 &&
         text.size() * sizeof(wchar_t) > maxEntryBytes_;
}

bool History::Push(std::wstring text, std::uint64_t filetime) {
  if (text.empty()) return false;
  if (IsOversized(text)) {
    return false;
  }

  // A repeat of the newest entry keeps its position but refreshes its timestamp.
  if (!entries_.empty() && entries_.front().text == text) {
    if (entries_.front().filetime == filetime) return false;
    entries_.front().filetime = filetime;
    ++revision_;
    return true;
  }

  // A repeat that already exists lower down moves to the top.
  for (std::size_t i = 1; i < entries_.size(); ++i) {
    if (entries_[i].text == text) {
      undoSnapshot_.clear();
      Entry moved = std::move(entries_[i]);
      entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(i));
      entries_.insert(entries_.begin(), std::move(moved));
      entries_.front().filetime = filetime;
      Rebuild();
      ++revision_;
      return true;
    }
  }

  // Inserting at the front shifts every recorded undo index.
  undoSnapshot_.clear();
  Entry entry;
  entry.text = std::move(text);
  const std::wstring preview = MakePreview(entry.text);
  fuzzy::FoldInto(preview, entry.folded);
  entry.aligned = entry.folded.size() == preview.size();
  // Z8.9: classify the RAW text — line-start code evidence is destroyed
  // by the whitespace-flattened preview (multi-line code read as Text).
  entry.kind = Classify(entry.text);
  entry.filetime = filetime;
  entries_.insert(entries_.begin(), std::move(entry));
  ApplyCaps();
  Rebuild();
  ++revision_;
  return true;
}

bool History::SetPinned(std::size_t index, bool pinned) {
  if (index >= entries_.size() || entries_[index].pinned == pinned) return false;
  if (pinned && maxEntries_ > 0 && maxEntryBytes_ > 0) {
    // Refuse a pin that would push total pinned bytes over
    // maxEntries * maxEntryBytes (ADR-0005).
    const std::size_t budget = maxEntries_ * maxEntryBytes_;
    std::size_t pinnedBytes = entries_[index].text.size() * sizeof(wchar_t);
    for (const Entry& entry : entries_) {
      if (entry.pinned) pinnedBytes += entry.text.size() * sizeof(wchar_t);
    }
    if (pinnedBytes > budget) return false;
  }
  entries_[index].pinned = pinned;
  ++revision_;
  return true;
}

bool History::Remove(std::size_t index) {
  if (index >= entries_.size()) return false;
  undoSnapshot_ = {{index, entries_[index]}};
  entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(index));
  Rebuild();
  ++revision_;
  return true;
}

bool History::ClearUnpinned() {
  std::vector<std::pair<std::size_t, Entry>> removed;
  for (std::size_t i = 0; i < entries_.size(); ++i) {
    if (!entries_[i].pinned) removed.emplace_back(i, entries_[i]);
  }
  if (removed.empty()) return false;
  undoSnapshot_ = std::move(removed);
  std::erase_if(entries_, [](const Entry& entry) { return !entry.pinned; });
  Rebuild();
  ++revision_;
  return true;
}

std::size_t History::UndoRemove(std::size_t& restoredCount, std::size_t& firstIndex) {
  restoredCount = 0;
  firstIndex = 0;
  if (undoSnapshot_.empty()) return 0;
  auto snapshot = std::move(undoSnapshot_);
  undoSnapshot_.clear();
  // Ascending recorded indices: each insertion lands its entry back at its
  // original slot, reproducing the pre-removal order exactly.
  for (auto& [index, entry] : snapshot) {
    const std::size_t at = index < entries_.size() ? index : entries_.size();
    entries_.insert(entries_.begin() + static_cast<std::ptrdiff_t>(at), std::move(entry));
  }
  restoredCount = snapshot.size();
  firstIndex = snapshot.front().first;
  ApplyCaps();
  Rebuild();
  ++revision_;
  return restoredCount;
}

void History::Load(const history::Records& records) {
  undoSnapshot_.clear();
  entries_.clear();
  entries_.reserve(records.size());
  for (const history::Record& record : records) {
    if (record.text.empty()) continue;
    Entry entry;
    entry.text = record.text;
    const std::wstring preview = MakePreview(entry.text);
    fuzzy::FoldInto(preview, entry.folded);
    entry.aligned = entry.folded.size() == preview.size();
    entry.kind = Classify(entry.text); // Z8.9: raw, not the flattened preview
    entry.filetime = record.filetime;
    entry.pinned = record.pinned;
    entries_.push_back(std::move(entry));
  }
  ApplyCaps();
  Rebuild();
  ++revision_;
}

history::Records History::ToRecords() const {
  history::Records records;
  records.reserve(entries_.size());
  for (const Entry& entry : entries_) {
    records.push_back(history::Record{entry.text, entry.filetime, entry.pinned});
  }
  return records;
}

const Entry* History::EntryAt(std::size_t index) const noexcept {
  if (index >= entries_.size()) return nullptr;
  return &entries_[index];
}

std::size_t History::Rank(std::wstring_view query,
                          std::span<fuzzy::Result> out) const noexcept {
  if (out.empty()) return 0;
  EnsureDerived();
  if (query.empty()) {
    // No query keeps recency order (entries_ is newest first); the fuzzy scorer
    // would otherwise reorder equal-scored rows by length, which is wrong here.
    const std::size_t count = std::min(entries_.size(), out.size());
    for (std::size_t i = 0; i < count; ++i) {
      out[i] = fuzzy::Result{};
      out[i].index = i;
      out[i].nameLength = PreviewAt(i).size();
    }
    return count;
  }
  return fuzzy::Rank(fuzzy_, query, out);
}

void History::Rebuild() {
  // Structural mutation: the derived previews/fuzzy views no longer line up
  // with entries_. EnsureDerived rebuilds them lazily on next use, so while
  // the popup is hidden they cost nothing.
  previews_.clear();
  fuzzy_.clear();
}

void History::EnsureDerived() const noexcept {
  if (previews_.size() == entries_.size() && fuzzy_.size() == entries_.size()) return;
  try {
    previews_.clear();
    previews_.reserve(entries_.size());
    for (const Entry& entry : entries_) previews_.push_back(MakePreview(entry.text));
    fuzzy_.clear();
    fuzzy_.reserve(entries_.size());
    for (std::size_t i = 0; i < entries_.size(); ++i) {
      fuzzy_.push_back(fuzzy::Entry{
          std::wstring_view(previews_[i]), std::wstring_view(entries_[i].folded), {}, 0,
          entries_[i].aligned});
    }
  } catch (...) {
    // Out of memory: leave the caches empty. Rank then reports no results
    // and PreviewAt returns empty instead of terminating on the UI thread.
    previews_.clear();
    fuzzy_.clear();
  }
}

std::wstring_view History::PreviewAt(std::size_t index) const {
  if (index >= entries_.size()) return {};
  EnsureDerived();
  if (index >= previews_.size()) return {};
  return previews_[index];
}

void History::ReleaseDerived() noexcept {
  std::vector<std::wstring>().swap(previews_);
  std::vector<fuzzy::Entry>().swap(fuzzy_);
}

bool WriteOwnText(const std::wstring& text) {
  const std::size_t bytes = (text.size() + 1) * sizeof(wchar_t);
  GlobalMemory memory(::GlobalAlloc(GMEM_MOVEABLE, bytes));
  if (!memory.valid()) return false;
  wchar_t* dest = static_cast<wchar_t*>(memory.lock());
  if (dest == nullptr) return false;
  std::memcpy(dest, text.c_str(), bytes);
  memory.unlock();

  ClipboardScope clipboard;
  ownWritePending = true;
  if (!clipboard.TryOpen() || ::EmptyClipboard() == FALSE) {
    ownWritePending = false;
    return false;
  }
  if (::SetClipboardData(CF_UNICODETEXT, memory.get()) == nullptr) {
    ownWritePending = false;
    return false;
  }
  memory.release();
  return true;
}

void clearOwnWriteMarker() noexcept {
  ownWritePending = false;
}

CaptureOutcome CaptureUpdateOutcome(const Settings::History& limits, History& out) {
  if (ownWritePending) {
    ownWritePending = false;
    return CaptureOutcome::NoChange;
  }

  ClipboardScope clipboard;
  if (!clipboard.TryOpen()) return CaptureOutcome::NoChange;

  // Privacy-blocked copies stay silent (fail-closed): no notice of any kind.
  if (EvaluatePrivacy(InspectPrivacy()) == Privacy::Block)
    return CaptureOutcome::NoChange;

  // The ignore list affects capture only and only when the source is readable.
  if (!limits.ignoreProcesses.empty()) {
    const std::wstring name = SourceExecutableName();
    if (!name.empty() && IsIgnored(name, limits.ignoreProcesses))
      return CaptureOutcome::NoChange;
  }

  std::wstring text = ReadUnicodeText();
  if (text.empty()) {
    // AH6: a copy that carried no text format at all (an image, files, ...)
    // is not a privacy case - report it so the UI can say once that only
    // text is saved. A present-but-empty text, or an empty clipboard, stays
    // silent. EnumClipboardFormats reuses this open clipboard (a nested
    // IsClipboardFormatAvailable could re-enter it).
    bool hasText = false;
    bool hasAny = false;
    for (UINT format = 0; (format = ::EnumClipboardFormats(format)) != 0;) {
      hasAny = true;
      if (format == CF_UNICODETEXT) hasText = true;
    }
    if (!hasText && hasAny) return CaptureOutcome::NonText;
    return CaptureOutcome::NoChange;
  }
  if (out.IsOversized(text)) return CaptureOutcome::TooLarge;
  return out.Push(std::move(text), NowFileTime()) ? CaptureOutcome::Changed
                                                  : CaptureOutcome::NoChange;
}

bool CaptureUpdate(const Settings::History& limits, History& out) {
  return CaptureUpdateOutcome(limits, out) == CaptureOutcome::Changed;
}

}  // namespace tapir::clipboard