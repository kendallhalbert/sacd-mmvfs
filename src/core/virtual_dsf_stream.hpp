#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace sacdmmvfs {

inline constexpr std::uint64_t kDsfFileHeaderBytes = 92;

// Contiguous MSB-first SACD audio: Ch0[0], Ch1[0], ... per byte time.
// Each instance is independent. DST implementations keep their own decoder.
class InterleavedAudio {
public:
    virtual ~InterleavedAudio() = default;
    virtual std::uint32_t Channels() const = 0;
    virtual std::uint32_t FrameCount() const = 0;
    virtual std::size_t ReadInterleaved(std::uint64_t offset, std::span<std::uint8_t> destination) = 0;
    virtual bool UsesDirectSectorSeek() const { return false; }
};

// Arbitrary-offset Sony DSF v1.01 reader. Read is non-const because the stream
// caches one decoded block group. Each WinFsp handle must own its own instance.
class VirtualDsfStream {
public:
    VirtualDsfStream(std::unique_ptr<InterleavedAudio> audio, std::vector<std::uint8_t> id3, std::uint8_t pad_byte);

    std::uint32_t Channels() const { return channels_; }
    std::uint32_t FrameCount() const { return frames_; }
    std::uint64_t AudioBytes() const { return audio_bytes_; }
    std::uint64_t Id3Bytes() const { return id3_.size(); }
    std::uint64_t BlocksPerChannel() const { return blocks_per_channel_; }
    bool UsesDirectSectorSeek() const;

    std::uint64_t FileSize() const {
        return kDsfFileHeaderBytes + audio_bytes_ + id3_.size();
    }

    std::span<const std::uint8_t> Header() const { return header_; }

    // Copies virtual file bytes at `offset`. A short read means EOF.
    std::size_t Read(std::uint64_t offset, std::span<std::uint8_t> destination);

private:
    void EnsureGroup(std::uint64_t group);

    std::unique_ptr<InterleavedAudio> audio_;
    std::vector<std::uint8_t> id3_;
    std::uint8_t pad_byte_ = 0;
    std::uint32_t channels_ = 0;
    std::uint32_t frames_ = 0;
    std::uint64_t blocks_per_channel_ = 0;
    std::uint64_t audio_bytes_ = 0;
    std::vector<std::uint8_t> header_;
    std::vector<std::uint8_t> group_;
    std::uint64_t cached_group_ = ~std::uint64_t{0};
};

// 92-byte Sony DSF v1.01 header. `total_file_size` and `metadata_offset` follow `id3_bytes`.
std::vector<std::uint8_t> BuildDsfHeader(
    std::uint32_t channels,
    std::uint32_t frames,
    std::uint64_t audio_bytes,
    std::uint64_t id3_bytes);

// In-memory MSB-first audio. `interleaved_msb` must be frames * 4704 * channels bytes.
std::unique_ptr<VirtualDsfStream> MakeVirtualDsf(
    std::uint32_t channels,
    std::uint32_t frames,
    std::vector<std::uint8_t> interleaved_msb,
    std::vector<std::uint8_t> id3,
    std::uint8_t pad_byte);

}  // namespace sacdmmvfs
