#pragma once

#include "core/config.hpp"

#include <memory>

namespace sacdmmvfs {

struct HostState;

// WinFsp user-mode filesystem. Mount serves the cached catalog immediately and
// verifies ISO roots on a background thread.
class WinFspHost {
public:
    WinFspHost();
    ~WinFspHost();

    WinFspHost(const WinFspHost&) = delete;
    WinFspHost& operator=(const WinFspHost&) = delete;

    void Mount(const ServiceConfig& config);
    void Unmount();

private:
    std::unique_ptr<HostState> state_;
};

}  // namespace sacdmmvfs
