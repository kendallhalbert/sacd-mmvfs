#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace sacdmmvfs {

// Watches local ISO roots with a 1,500 ms debounce and UNC roots on a poll timer.
// `on_stable_change` runs after a burst of changes settles, or after each poll.
class IsoWatcher {
public:
    IsoWatcher(
        std::vector<std::wstring> local_roots,
        std::vector<std::wstring> unc_roots,
        std::uint32_t poll_seconds,
        std::function<void()> on_stable_change);
    ~IsoWatcher();

    IsoWatcher(const IsoWatcher&) = delete;
    IsoWatcher& operator=(const IsoWatcher&) = delete;

    void Start();
    void Stop();

private:
    void WatchDirectory(std::wstring root);
    void PollUnc();

    std::vector<std::wstring> local_roots_;
    std::vector<std::wstring> unc_roots_;
    std::uint32_t poll_seconds_ = 15;
    std::function<void()> on_stable_change_;
    std::atomic<bool> running_{false};
    void* stop_event_ = nullptr;
    std::vector<std::thread> threads_;
};

}  // namespace sacdmmvfs
