#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace sacdmmvfs {

// NTSTATUS values used by the tag-write state machine. Numeric so this header
// does not pull in ntstatus.h ahead of WinFsp.
inline constexpr long kNtSuccess = 0;
inline constexpr long kNtAccessDenied = static_cast<long>(0xC0000022L);
inline constexpr long kNtInvalidParameter = static_cast<long>(0xC000000DL);
inline constexpr long kNtObjectNameNotFound = static_cast<long>(0xC0000034L);
inline constexpr long kNtObjectPathNotFound = static_cast<long>(0xC000003AL);
inline constexpr long kNtObjectNameCollision = static_cast<long>(0xC0000035L);
inline constexpr long kNtFileIsADirectory = static_cast<long>(0xC00000BAL);
inline constexpr long kNtNotADirectory = static_cast<long>(0xC0000103L);
inline constexpr long kNtInvalidDeviceRequest = static_cast<long>(0xC0000010L);
inline constexpr long kNtUnexpectedIoError = static_cast<long>(0xC00000E9L);
inline constexpr long kNtBufferOverflow = static_cast<long>(0x80000005L);
inline constexpr long kNtUnsuccessful = static_cast<long>(0xC0000001L);
inline constexpr long kNtEndOfFile = static_cast<long>(0xC0000011L);

// In-place DSF tag editor. Bytes 0..27 are shadowed, 28..91 must match the
// immutable fmt/data header, the audio payload is rejected, and the ID3 tail
// is staged until Commit.
class TagWriteSession {
public:
    TagWriteSession(std::uint64_t audio_bytes, std::vector<std::uint8_t> header, std::vector<std::uint8_t> id3);

    long Write(std::uint64_t offset, std::span<const std::uint8_t> data, std::uint32_t* bytes_written);
    long SetEndOfFile(std::uint64_t new_size, bool set_allocation_size);
    void NoteLastWriteTime(std::uint64_t filetime);

    bool dirty() const { return dirty_; }
    bool has_explicit_last_write_time() const { return explicit_last_write_; }
    std::uint64_t explicit_last_write_time() const { return explicit_last_write_time_; }
    std::uint64_t AudioBytes() const { return audio_bytes_; }
    std::uint64_t FileSize() const;
    std::vector<std::uint8_t> Header() const;
    const std::vector<std::uint8_t>& StagedId3() const { return staged_; }

    // On success, `id3` is the payload to store. An empty payload means a 0-byte sidecar.
    long Commit(std::vector<std::uint8_t>& id3) const;
    void AcceptCommit();

private:
    void RecomputeDirty();

    std::uint64_t audio_bytes_ = 0;
    std::vector<std::uint8_t> header_;
    std::vector<std::uint8_t> original_id3_;
    std::uint8_t shadow_[28] = {};
    std::vector<std::uint8_t> staged_;
    bool dirty_ = false;
    bool explicit_last_write_ = false;
    std::uint64_t explicit_last_write_time_ = 0;
};

// True when a dirty handle recorded an explicit LastWriteTime and the service
// is configured to keep MediaMonkey's timestamp.
bool ShouldApplySidecarTimestamp(const TagWriteSession& session, bool honor_mm_timestamp_reset);

}  // namespace sacdmmvfs
