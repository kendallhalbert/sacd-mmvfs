#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace sacdmmvfs {

inline constexpr std::uint64_t kDsfFileHeaderBytes = 92;

// Arbitrary-offset reader for one virtual Sony DSF file.
// Each WinFsp handle owns its own instance. Implementations arrive in Sprint 1.
class VirtualDsfStream {
public:
    virtual ~VirtualDsfStream() = default;

    virtual std::uint64_t AudioBytes() const = 0;
    virtual std::uint64_t Id3Bytes() const = 0;

    virtual std::uint64_t FileSize() const {
        return kDsfFileHeaderBytes + AudioBytes() + Id3Bytes();
    }

    // Copies the virtual file bytes at `offset` into `destination`.
    // Returns the number of bytes written. A short read means EOF.
    virtual std::size_t Read(std::uint64_t offset, std::span<std::uint8_t> destination) const = 0;
};

}  // namespace sacdmmvfs
