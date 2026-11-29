#include "vfs/iso_watcher.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace sacdmmvfs {
namespace {

constexpr ULONGLONG kDebounceMs = 1500;

}  // namespace

IsoWatcher::IsoWatcher(
    std::vector<std::wstring> local_roots,
    std::vector<std::wstring> unc_roots,
    std::uint32_t poll_seconds,
    std::function<void()> on_stable_change)
    : local_roots_(std::move(local_roots)),
      unc_roots_(std::move(unc_roots)),
      poll_seconds_(poll_seconds == 0 ? 15 : poll_seconds),
      on_stable_change_(std::move(on_stable_change)) {
    stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
}

IsoWatcher::~IsoWatcher() {
    Stop();
    if (stop_event_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(stop_event_));
        stop_event_ = nullptr;
    }
}

void IsoWatcher::Start() {
    if (running_.exchange(true)) {
        return;
    }
    if (stop_event_ != nullptr) {
        ResetEvent(static_cast<HANDLE>(stop_event_));
    }
    for (const std::wstring& root : local_roots_) {
        threads_.emplace_back([this, root] { WatchDirectory(root); });
    }
    if (!unc_roots_.empty()) {
        threads_.emplace_back([this] { PollUnc(); });
    }
}

void IsoWatcher::Stop() {
    running_.store(false);
    if (stop_event_ != nullptr) {
        SetEvent(static_cast<HANDLE>(stop_event_));
    }
    for (std::thread& thread : threads_) {
        if (thread.joinable()) {
            thread.join();
        }
    }
    threads_.clear();
}

void IsoWatcher::WatchDirectory(std::wstring root) {
    const HANDLE stop = static_cast<HANDLE>(stop_event_);
    while (running_.load()) {
        const HANDLE directory = CreateFileW(
            root.c_str(),
            FILE_LIST_DIRECTORY,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr,
            OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED,
            nullptr);
        if (directory == INVALID_HANDLE_VALUE) {
            if (WaitForSingleObject(stop, 2000) == WAIT_OBJECT_0) {
                return;
            }
            continue;
        }

        const HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        std::vector<std::uint8_t> buffer(64u * 1024u);
        OVERLAPPED overlapped{};
        overlapped.hEvent = ready;
        bool read_pending = false;
        bool change_pending = false;
        ULONGLONG deadline = 0;
        HANDLE waits[2] = {ready, stop};

        auto issue = [&]() {
            ResetEvent(ready);
            const BOOL ok = ReadDirectoryChangesW(
                directory,
                buffer.data(),
                static_cast<DWORD>(buffer.size()),
                TRUE,
                FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_SIZE |
                    FILE_NOTIFY_CHANGE_LAST_WRITE,
                nullptr,
                &overlapped,
                nullptr);
            read_pending = ok != FALSE || GetLastError() == ERROR_IO_PENDING;
            if (!read_pending && WaitForSingleObject(stop, 1000) == WAIT_OBJECT_0) {
                return;
            }
        };
        issue();

        while (running_.load() && read_pending) {
            DWORD timeout = INFINITE;
            if (change_pending) {
                const ULONGLONG now = GetTickCount64();
                timeout = now >= deadline ? 0 : static_cast<DWORD>(deadline - now);
            }
            const DWORD waited = WaitForMultipleObjects(2, waits, FALSE, timeout);
            if (waited == WAIT_OBJECT_0 + 1) {
                CancelIoEx(directory, &overlapped);
                break;
            }
            if (waited == WAIT_OBJECT_0) {
                DWORD transferred = 0;
                GetOverlappedResult(directory, &overlapped, &transferred, FALSE);
                read_pending = false;
                change_pending = true;
                deadline = GetTickCount64() + kDebounceMs;
                issue();
                continue;
            }
            if (waited == WAIT_TIMEOUT && change_pending) {
                change_pending = false;
                try {
                    if (on_stable_change_) {
                        on_stable_change_();
                    }
                } catch (...) {
                }
            }
        }

        CloseHandle(ready);
        CloseHandle(directory);
        if (!running_.load()) {
            return;
        }
    }
}

void IsoWatcher::PollUnc() {
    const HANDLE stop = static_cast<HANDLE>(stop_event_);
    const DWORD slice_ms = 200;
    const DWORD slices = poll_seconds_ * (1000 / slice_ms);
    while (running_.load()) {
        for (DWORD index = 0; index < slices; ++index) {
            if (WaitForSingleObject(stop, slice_ms) == WAIT_OBJECT_0 || !running_.load()) {
                return;
            }
        }
        try {
            if (on_stable_change_) {
                on_stable_change_();
            }
        } catch (...) {
        }
    }
}

}  // namespace sacdmmvfs
