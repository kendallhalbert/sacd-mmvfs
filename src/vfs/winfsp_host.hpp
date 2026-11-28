#pragma once

#include "core/config.hpp"

namespace sacdmmvfs {

// WinFsp user-mode filesystem host. The service implementation arrives in Sprint 3.
class WinFspHost {
public:
    virtual ~WinFspHost() = default;

    virtual void Mount(const ServiceConfig& config) = 0;
    virtual void Unmount() = 0;
};

}  // namespace sacdmmvfs
