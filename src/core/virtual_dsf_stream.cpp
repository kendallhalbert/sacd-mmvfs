#include "core/virtual_dsf_stream.hpp"

#include "core/bit_reverse.hpp"
#include "core/iso_file.hpp"
#include "core/sacd_model.hpp"

#include <algorithm>
#include <cstring>
#include <utility>

namespace sacdmmvfs {
namespace {

class MemoryInterleaved final : public InterleavedAudio {
public:
    MemoryInterleaved(std::uint32_t channels, std::uint32_t frames, std::vector<std::uint8_t> bytes)
        : channels_(channels), frames_(frames), bytes_(std::move(bytes)) {}

    std::uint32_t Channels() const override { return channels_; }
    std::uint32_t FrameCount() const override { return frames_; }

    std::size_t ReadInterleaved(std::uint64_t offset, std::span<std::uint8_t> destination) override {
        if (destination.empty() || offset >= bytes_.size()) {
            return 0;
        }
        const std::size_t available = bytes_.size() - static_cast<std::size_t>(offset);
        const std::size_t count = destination.size() < available ? destination.size() : available;
        std::memcpy(destination.data(), bytes_.data() + static_cast<std::size_t>(offset), count);
        return count;
    }

private:
    std::uint32_t channels_ = 0;
    std::uint32_t frames_ = 0;
    std::vector<std::uint8_t> bytes_;
};

void StoreLe32(std::uint8_t* destination, std::uint32_t value) {
    destination[0] = static_cast<std::uint8_t>(value);
    destination[1] = static_cast<std::uint8_t>(value >> 8);
    destination[2] = static_cast<std::uint8_t>(value >> 16);
    destination[3] = static_cast<std::uint8_t>(value >> 24);
}

void StoreLe64(std::uint8_t* destination, std::uint64_t value) {
    for (int shift = 0; shift < 8; ++shift) {
        destination[shift] = static_cast<std::uint8_t>(value >> (8 * shift));
    }
}

std::vector<std::uint8_t> BuildHeaderBody(
    std::uint32_t channels,
    std::uint32_t frames,
    std::uint64_t audio_bytes,
    std::uint64_t id3_bytes) {
    std::vector<std::uint8_t> header(static_cast<std::size_t>(kDsfFileHeaderBytes), 0);
    std::uint8_t* bytes = header.data();
    std::memcpy(bytes + 0x00, "DSD ", 4);
    StoreLe64(bytes + 0x04, 28);
    StoreLe64(bytes + 0x0C, kDsfFileHeaderBytes + audio_bytes + id3_bytes);
    StoreLe64(bytes + 0x14, id3_bytes == 0 ? 0 : kDsfFileHeaderBytes + audio_bytes);
    std::memcpy(bytes + 0x1C, "fmt ", 4);
    StoreLe64(bytes + 0x20, 52);
    StoreLe32(bytes + 0x28, 1);
    StoreLe32(bytes + 0x2C, 0);
    StoreLe32(bytes + 0x30, DsfChannelType(static_cast<std::uint8_t>(channels)));
    StoreLe32(bytes + 0x34, channels);
    StoreLe32(bytes + 0x38, kSacdSampleRate);
    StoreLe32(bytes + 0x3C, 1);
    StoreLe64(bytes + 0x40, static_cast<std::uint64_t>(frames) * kSacdFrameSamples);
    StoreLe32(bytes + 0x48, kDsfBlockBytes);
    StoreLe32(bytes + 0x4C, 0);
    std::memcpy(bytes + 0x50, "data", 4);
    StoreLe64(bytes + 0x54, 12 + audio_bytes);
    return header;
}

}  // namespace

std::vector<std::uint8_t> BuildDsfHeader(
    std::uint32_t channels,
    std::uint32_t frames,
    std::uint64_t audio_bytes,
    std::uint64_t id3_bytes) {
    return BuildHeaderBody(channels, frames, audio_bytes, id3_bytes);
}

VirtualDsfStream::VirtualDsfStream(std::unique_ptr<InterleavedAudio> audio, std::vector<std::uint8_t> id3, std::uint8_t pad_byte)
    : audio_(std::move(audio)), id3_(std::move(id3)), pad_byte_(pad_byte) {
    if (!audio_) {
        throw ScarletBookError("DSF stream has no audio source");
    }
    channels_ = audio_->Channels();
    frames_ = audio_->FrameCount();
    if (frames_ == 0 || DsfChannelType(static_cast<std::uint8_t>(channels_)) == 0 || channels_ > 6) {
        throw ScarletBookError("DSF channel count or frame count is unsupported");
    }
    const std::uint64_t channel_bytes = static_cast<std::uint64_t>(frames_) * kSacdFrameBytesPerChannel;
    blocks_per_channel_ = (channel_bytes + kDsfBlockBytes - 1) / kDsfBlockBytes;
    audio_bytes_ = blocks_per_channel_ * kDsfBlockBytes * channels_;
    header_ = BuildDsfHeader(channels_, frames_, audio_bytes_, id3_.size());
}

bool VirtualDsfStream::UsesDirectSectorSeek() const {
    return audio_->UsesDirectSectorSeek();
}

void VirtualDsfStream::EnsureGroup(std::uint64_t group) {
    if (cached_group_ == group) {
        return;
    }
    const std::uint64_t group_bytes = static_cast<std::uint64_t>(kDsfBlockBytes) * channels_;
    group_.assign(static_cast<std::size_t>(group_bytes), pad_byte_);
    const std::uint64_t channel_base = group * kDsfBlockBytes;
    const std::uint64_t valid = static_cast<std::uint64_t>(frames_) * kSacdFrameBytesPerChannel;
    if (channel_base < valid) {
        const std::uint64_t need = std::min<std::uint64_t>(kDsfBlockBytes, valid - channel_base);
        std::vector<std::uint8_t> raw(static_cast<std::size_t>(need * channels_));
        const std::size_t got = audio_->ReadInterleaved(channel_base * channels_, raw);
        if (got > raw.size() || got % channels_ != 0) {
            throw ScarletBookError("audio source ended before the DSF block");
        }
        // The TOC frame count can run past the area's last sector. That tail
        // stays the block pad; a short sector earlier in the track still throws.
        const std::uint64_t samples = got / channels_;
        const std::uint64_t count = samples < need ? samples : need;
        for (std::uint64_t index = 0; index < count; ++index) {
            for (std::uint32_t channel = 0; channel < channels_; ++channel) {
                const std::size_t source = static_cast<std::size_t>(index * channels_ + channel);
                const std::size_t destination = static_cast<std::size_t>(static_cast<std::uint64_t>(channel) * kDsfBlockBytes + index);
                group_[destination] = kBitReverse[raw[source]];
            }
        }
    }
    cached_group_ = group;
}

std::size_t VirtualDsfStream::Read(std::uint64_t offset, std::span<std::uint8_t> destination) {
    std::size_t filled = 0;
    const std::uint64_t file_size = FileSize();
    while (filled < destination.size()) {
        const std::uint64_t position = offset + static_cast<std::uint64_t>(filled);
        if (position >= file_size) {
            break;
        }
        const std::uint64_t remain = file_size - position;
        std::size_t chunk = destination.size() - filled;
        if (static_cast<std::uint64_t>(chunk) > remain) {
            chunk = static_cast<std::size_t>(remain);
        }
        if (position < kDsfFileHeaderBytes) {
            const std::size_t header_left = static_cast<std::size_t>(kDsfFileHeaderBytes - position);
            const std::size_t count = chunk < header_left ? chunk : header_left;
            std::memcpy(destination.data() + filled, header_.data() + static_cast<std::size_t>(position), count);
            filled += count;
        } else if (position < kDsfFileHeaderBytes + audio_bytes_) {
            const std::uint64_t audio_offset = position - kDsfFileHeaderBytes;
            const std::uint64_t group_bytes = static_cast<std::uint64_t>(kDsfBlockBytes) * channels_;
            const std::uint64_t group = audio_offset / group_bytes;
            const std::uint64_t within = audio_offset % group_bytes;
            EnsureGroup(group);
            const std::uint64_t group_left = group_bytes - within;
            std::size_t count = chunk;
            if (static_cast<std::uint64_t>(count) > group_left) {
                count = static_cast<std::size_t>(group_left);
            }
            std::memcpy(destination.data() + filled, group_.data() + static_cast<std::size_t>(within), count);
            filled += count;
        } else {
            const std::uint64_t id3_offset = position - kDsfFileHeaderBytes - audio_bytes_;
            std::memcpy(destination.data() + filled, id3_.data() + static_cast<std::size_t>(id3_offset), chunk);
            filled += chunk;
        }
    }
    return filled;
}

std::unique_ptr<VirtualDsfStream> MakeVirtualDsf(
    std::uint32_t channels,
    std::uint32_t frames,
    std::vector<std::uint8_t> interleaved_msb,
    std::vector<std::uint8_t> id3,
    std::uint8_t pad_byte) {
    const std::uint64_t expect = static_cast<std::uint64_t>(frames) * kSacdFrameBytesPerChannel * channels;
    if (interleaved_msb.size() != expect) {
        throw ScarletBookError("interleaved audio size does not match the frame count");
    }
    auto audio = std::make_unique<MemoryInterleaved>(channels, frames, std::move(interleaved_msb));
    return std::make_unique<VirtualDsfStream>(std::move(audio), std::move(id3), pad_byte);
}

}  // namespace sacdmmvfs
