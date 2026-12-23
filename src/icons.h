#pragma once

#include "icon_cache.h"

#include <cstddef>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>
#include <windows.h>

#include <d2d1.h>
#include <wrl/client.h>

namespace tapir::icons {

// Fixed capacity of the shell icon cache. A compile-time bound, not a config
// key: it only limits how many extracted bitmaps stay resident, which nobody
// needs to steer from a file.
inline constexpr std::size_t kIconCacheEntries = 128;

// Icons kept resident when the popup hides. The top rows are the ones shown
// again on the next open, so they stay extracted; the rest are released and
// re-extracted lazily if scrolled into view.
inline constexpr std::size_t kIconCacheKeepOnHide = 8;

// The window message posted by the icon worker when a shell-extracted HBITMAP
// is ready for UI-thread conversion. WM_APP+6; +1..+5 are already used.
inline constexpr unsigned int kIconReadyMessage = 0x8000 + 6;

// Loads shell icons off the UI thread: Get is a lock-free cache lookup plus a
// background extraction request; a worker performs the shell I/O, and the UI
// thread converts ready HBITMAPs into D2D bitmaps in DrainReady and redraws.
class Loader {
 public:
  Loader(Microsoft::WRL::ComPtr<ID2D1RenderTarget> target, HWND notify) noexcept;
  ~Loader();
  Loader(const Loader&) = delete;
  Loader& operator=(const Loader&) = delete;

  // UI thread only. Cache hit returns the bitmap; a miss records a pending
  // empty bitmap, queues background extraction, and returns an empty ComPtr.
  // AX1: `pixels` is the square edge the icon is drawn at (the caller derives
  // it from the text factor and DPI); it is part of the cache key, so a size
  // change re-misses instead of stretching an old bitmap.
  Microsoft::WRL::ComPtr<ID2D1Bitmap> Get(std::wstring_view parsingName,
                                          unsigned pixels);

  // UI thread only. Converts and caches every HBITMAP the worker finished.
  void DrainReady();

  // UI thread only. Releases least-recently-used cached bitmaps until at
  // most `keep` remain (called on hide; see kIconCacheKeepOnHide).
  void TrimCacheTo(std::size_t keep);

  // UI thread only. Enqueues shell extraction for each key that is not yet in
  // the cache and not already queued. No I/O on the calling thread. Safe to
  // call in a batch (keystroke storm coalesces naturally because already-queued
  // keys are skipped). `pixels` is the extraction size, the same one Get is
  // called with (it is part of the cache key).
  void PrimeKeys(std::vector<std::wstring> keys, unsigned pixels);

 private:
  struct Request {
    std::wstring key;         // cache key: parsing name + pixel size (AX1)
    std::wstring parsingName; // shell item to extract
    unsigned pixels;
  };
  struct Ready {
    std::wstring key;
    HBITMAP bitmap;
  };

  // Worker thread only. Performs the shell image extraction for one request.
  HBITMAP Extract(std::wstring_view parsingName, unsigned pixels);
  // Worker thread entry. Blocks on a condition variable; no polling.
  void Worker();

  Microsoft::WRL::ComPtr<ID2D1RenderTarget> target_;
  Cache<Microsoft::WRL::ComPtr<ID2D1Bitmap>> cache_;

  // Guarded by mutex_. The worker owns queue_ and writes ready_; the UI thread
  // swaps ready_ out in DrainReady.
  std::mutex mutex_;
  std::condition_variable cv_;
  std::deque<Request> queue_;
  std::vector<Ready> ready_;
  bool stop_ = false;
  HWND notify_ = nullptr;
  std::thread worker_;
};

}  // namespace tapir::icons
