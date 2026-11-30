#pragma once

#include <windows.h>

#include <array>
#include <cstddef>
#include <span>
#include <string>
#include <vector>

namespace tapir::util {

// Watches up to two Start Menu folders with ReadDirectoryChangesW. The caller
// owns the wait loop: waitHandles() exposes the events to wait on, and each
// signaled event must be passed to acknowledge() to collect the changes and
// re-arm the request. All handles and overlapped state are released by stop()
// or the destructor.
class StartMenuWatcher {
public:
    static constexpr std::size_t kMaxDirectories = 2;

    StartMenuWatcher() = default;
    StartMenuWatcher(const StartMenuWatcher&) = delete;
    StartMenuWatcher& operator=(const StartMenuWatcher&) = delete;
    StartMenuWatcher(StartMenuWatcher&&) = delete;
    StartMenuWatcher& operator=(StartMenuWatcher&&) = delete;

    bool start(std::span<const std::wstring> directories);
    std::span<const HANDLE> waitHandles() const noexcept;
    bool ownsHandle(HANDLE handle) const noexcept;
    bool acknowledge(HANDLE handle);
    void stop() noexcept;
    ~StartMenuWatcher();

private:
    struct Entry {
        HANDLE directory = nullptr;
        HANDLE event = nullptr;
        OVERLAPPED overlapped{};
        std::vector<DWORD> buffer;
        bool pending = false;
    };
    std::array<Entry, kMaxDirectories> entries_{};
    std::array<HANDLE, kMaxDirectories> waitHandles_{};
    std::size_t count_ = 0;
};

} // namespace tapir::util
