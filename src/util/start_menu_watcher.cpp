#include "start_menu_watcher.h"

#include "index_watch_logic.h"

#include <cstddef>
#include <deque>
#include <string>
#include <string_view>
#include <vector>

namespace tapir::util {
namespace {

// 8192 DWORDs = 32 KiB, DWORD-aligned by construction. Large enough that a
// burst of shortcut changes does not overflow the kernel buffer.
constexpr DWORD kBufferDwords = 8192;

constexpr DWORD kNotifyMask = FILE_NOTIFY_CHANGE_FILE_NAME |
                              FILE_NOTIFY_CHANGE_LAST_WRITE |
                              FILE_NOTIFY_CHANGE_SIZE;

bool arm(HANDLE directory, HANDLE event, std::vector<DWORD>& buffer,
         OVERLAPPED& overlapped) noexcept {
    overlapped = OVERLAPPED{};
    overlapped.hEvent = event;
    ResetEvent(event);
    const BOOL queued = ReadDirectoryChangesW(
        directory, buffer.data(),
        static_cast<DWORD>(buffer.size() * sizeof(DWORD)), TRUE, kNotifyMask,
        nullptr, &overlapped, nullptr);
    if (queued != FALSE) return true;
    return GetLastError() == ERROR_IO_PENDING;
}

indexwatch::ChangeAction mapAction(DWORD action) noexcept {
    switch (action) {
        case FILE_ACTION_ADDED:
            return indexwatch::ChangeAction::Added;
        case FILE_ACTION_REMOVED:
            return indexwatch::ChangeAction::Removed;
        case FILE_ACTION_MODIFIED:
            return indexwatch::ChangeAction::Modified;
        case FILE_ACTION_RENAMED_OLD_NAME:
            return indexwatch::ChangeAction::RenamedOld;
        case FILE_ACTION_RENAMED_NEW_NAME:
            return indexwatch::ChangeAction::RenamedNew;
        default:
            return indexwatch::ChangeAction::Other;
    }
}

} // namespace

bool StartMenuWatcher::start(std::span<const std::wstring> directories) {
    stop();

    std::size_t used = 0;
    for (const std::wstring& directory : directories) {
        if (used >= kMaxDirectories) break;
        if (directory.empty()) continue;

        Entry& entry = entries_[used];
        const HANDLE dir = CreateFileW(
            directory.c_str(), FILE_LIST_DIRECTORY,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED,
            nullptr);
        if (dir == INVALID_HANDLE_VALUE) {
            stop();
            return false;
        }

        const HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (event == nullptr) {
            CloseHandle(dir);
            stop();
            return false;
        }

        entry.directory = dir;
        entry.event = event;
        waitHandles_[used] = event;
        // From here on stop() owns both handles, including on allocation failure.
        count_ = used + 1;

        try {
            entry.buffer.assign(kBufferDwords, 0);
        } catch (...) {
            stop();
            return false;
        }

        if (!arm(dir, event, entry.buffer, entry.overlapped)) {
            stop();
            return false;
        }
        entry.pending = true;
        ++used;
    }

    count_ = used;
    return used > 0;
}

std::span<const HANDLE> StartMenuWatcher::waitHandles() const noexcept {
    return {waitHandles_.data(), count_};
}

bool StartMenuWatcher::ownsHandle(HANDLE handle) const noexcept {
    for (std::size_t i = 0; i < count_; ++i) {
        if (waitHandles_[i] == handle) return true;
    }
    return false;
}

bool StartMenuWatcher::acknowledge(HANDLE handle) {
    std::size_t index = kMaxDirectories;
    for (std::size_t i = 0; i < count_; ++i) {
        if (waitHandles_[i] == handle) {
            index = i;
            break;
        }
    }
    if (index == kMaxDirectories) return false;

    Entry& entry = entries_[index];
    DWORD bytes = 0;
    const BOOL completed =
        GetOverlappedResult(entry.directory, &entry.overlapped, &bytes, FALSE);
    const DWORD error = completed != FALSE ? ERROR_SUCCESS : GetLastError();

    if (error == ERROR_OPERATION_ABORTED) {
        entry.pending = false;
        return false;
    }
    if (error == ERROR_IO_PENDING) return false;

    const bool overflow = (error == ERROR_NOTIFY_ENUM_DIR) ||
                          (completed != FALSE && bytes == 0);
    bool rebuild = false;

    if (overflow) {
        rebuild = true;
    } else if (completed != FALSE) {
        const std::size_t capacity = entry.buffer.size() * sizeof(DWORD);
        if (bytes > capacity) {
            rebuild = true;
        } else {
            // deque keeps earlier name strings alive while changes grows, so
            // FileChange views stay valid through the needsRebuild call.
            std::deque<std::wstring> names;
            std::vector<indexwatch::FileChange> changes;
            const auto* base =
                reinterpret_cast<const std::byte*>(entry.buffer.data());
            std::size_t offset = 0;
            while (offset + sizeof(FILE_NOTIFY_INFORMATION) <= bytes) {
                const auto* info =
                    reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(base +
                                                                     offset);
                const std::size_t nameBytes = info->FileNameLength;
                const std::size_t headerBytes =
                    offsetof(FILE_NOTIFY_INFORMATION, FileName);
                if (nameBytes % sizeof(wchar_t) != 0 ||
                    nameBytes > bytes - offset - headerBytes) {
                    rebuild = true;
                    break;
                }
                names.emplace_back(info->FileName, nameBytes / sizeof(wchar_t));
                changes.push_back(
                    indexwatch::FileChange{mapAction(info->Action), names.back()});
                if (info->NextEntryOffset == 0) break;
                if (info->NextEntryOffset < sizeof(FILE_NOTIFY_INFORMATION) ||
                    info->NextEntryOffset > bytes - offset) {
                    rebuild = true;
                    break;
                }
                offset += info->NextEntryOffset;
            }
            rebuild = rebuild || indexwatch::needsRebuild(changes, overflow);
        }
    }

    entry.pending = arm(entry.directory, entry.event, entry.buffer,
                        entry.overlapped);
    return rebuild;
}

void StartMenuWatcher::stop() noexcept {
    for (std::size_t i = 0; i < count_; ++i) {
        Entry& entry = entries_[i];
        if (entry.pending && entry.directory != nullptr) {
            const BOOL cancelled = CancelIoEx(entry.directory, &entry.overlapped);
            const DWORD error = cancelled != FALSE ? ERROR_SUCCESS
                                                   : GetLastError();
            // ERROR_NOT_FOUND means the request already completed; either way
            // GetOverlappedResult returns without waiting. Other cancel
            // failures must not turn shutdown into an indefinite wait.
            if (cancelled != FALSE || error == ERROR_NOT_FOUND) {
                DWORD bytes = 0;
                (void)GetOverlappedResult(entry.directory, &entry.overlapped,
                                          &bytes, TRUE);
            }
        }
        if (entry.event != nullptr) (void)CloseHandle(entry.event);
        if (entry.directory != nullptr) (void)CloseHandle(entry.directory);
        entry.directory = nullptr;
        entry.event = nullptr;
        entry.overlapped = OVERLAPPED{};
        std::vector<DWORD> empty;
        entry.buffer.swap(empty);
        entry.pending = false;
        waitHandles_[i] = nullptr;
    }
    count_ = 0;
}

StartMenuWatcher::~StartMenuWatcher() {
    stop();
}

} // namespace tapir::util
