#include "core/bit_reverse.hpp"
#include "core/sacd_model.hpp"
#include "core/virtual_dsf_stream.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <cstring>
#include <random>
#include <vector>

namespace {

std::uint8_t ReverseByte(std::uint8_t value) {
    std::uint8_t reversed = 0;
    for (int bit = 0; bit < 8; ++bit) {
        reversed = static_cast<std::uint8_t>((reversed << 1) | (value & 0x01));
        value = static_cast<std::uint8_t>(value >> 1);
    }
    return reversed;
}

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

std::uint32_t LoadLe32(const std::uint8_t* source) {
    return static_cast<std::uint32_t>(source[0]) | (static_cast<std::uint32_t>(source[1]) << 8) |
           (static_cast<std::uint32_t>(source[2]) << 16) | (static_cast<std::uint32_t>(source[3]) << 24);
}

std::uint64_t LoadLe64(const std::uint8_t* source) {
    std::uint64_t value = 0;
    for (int shift = 0; shift < 8; ++shift) {
        value |= static_cast<std::uint64_t>(source[shift]) << (8 * shift);
    }
    return value;
}

std::vector<std::uint8_t> Pattern(std::uint32_t channels, std::uint32_t frames, std::uint32_t seed) {
    const std::size_t count = static_cast<std::size_t>(frames) * sacdmmvfs::kSacdFrameBytesPerChannel * channels;
    std::vector<std::uint8_t> bytes(count);
    std::uint32_t state = seed;
    for (std::size_t index = 0; index < count; ++index) {
        state = state * 1664525u + 1013904223u;
        bytes[index] = static_cast<std::uint8_t>(state >> 24);
    }
    return bytes;
}

std::vector<std::uint8_t> ReferenceDsf(
    std::uint32_t channels,
    std::uint32_t frames,
    const std::vector<std::uint8_t>& interleaved,
    const std::vector<std::uint8_t>& id3,
    std::uint8_t pad) {
    const std::uint64_t channel_bytes = static_cast<std::uint64_t>(frames) * sacdmmvfs::kSacdFrameBytesPerChannel;
    const std::uint64_t blocks = (channel_bytes + sacdmmvfs::kDsfBlockBytes - 1) / sacdmmvfs::kDsfBlockBytes;
    const std::uint64_t audio_bytes = blocks * sacdmmvfs::kDsfBlockBytes * channels;
    std::vector<std::uint8_t> file(static_cast<std::size_t>(sacdmmvfs::kDsfFileHeaderBytes + audio_bytes + id3.size()), pad);
    std::uint8_t* bytes = file.data();
    std::memcpy(bytes + 0x00, "DSD ", 4);
    StoreLe64(bytes + 0x04, 28);
    StoreLe64(bytes + 0x0C, file.size());
    StoreLe64(bytes + 0x14, id3.empty() ? 0 : sacdmmvfs::kDsfFileHeaderBytes + audio_bytes);
    std::memcpy(bytes + 0x1C, "fmt ", 4);
    StoreLe64(bytes + 0x20, 52);
    StoreLe32(bytes + 0x28, 1);
    StoreLe32(bytes + 0x2C, 0);
    StoreLe32(bytes + 0x30, sacdmmvfs::DsfChannelType(static_cast<std::uint8_t>(channels)));
    StoreLe32(bytes + 0x34, channels);
    StoreLe32(bytes + 0x38, sacdmmvfs::kSacdSampleRate);
    StoreLe32(bytes + 0x3C, 1);
    StoreLe64(bytes + 0x40, static_cast<std::uint64_t>(frames) * sacdmmvfs::kSacdFrameSamples);
    StoreLe32(bytes + 0x48, sacdmmvfs::kDsfBlockBytes);
    StoreLe32(bytes + 0x4C, 0);
    std::memcpy(bytes + 0x50, "data", 4);
    StoreLe64(bytes + 0x54, 12 + audio_bytes);
    for (std::uint64_t index = 0; index < channel_bytes; ++index) {
        const std::uint64_t group = index / sacdmmvfs::kDsfBlockBytes;
        const std::uint64_t within = index % sacdmmvfs::kDsfBlockBytes;
        for (std::uint32_t channel = 0; channel < channels; ++channel) {
            const std::size_t source = static_cast<std::size_t>(index * channels + channel);
            const std::size_t destination = static_cast<std::size_t>(
                sacdmmvfs::kDsfFileHeaderBytes + group * sacdmmvfs::kDsfBlockBytes * channels +
                static_cast<std::uint64_t>(channel) * sacdmmvfs::kDsfBlockBytes + within);
            file[destination] = ReverseByte(interleaved[source]);
        }
    }
    if (!id3.empty()) {
        std::memcpy(file.data() + sacdmmvfs::kDsfFileHeaderBytes + audio_bytes, id3.data(), id3.size());
    }
    return file;
}

void CheckHeader(const std::vector<std::uint8_t>& file, std::uint32_t channels, std::uint32_t frames, bool has_id3) {
    REQUIRE(file.size() >= sacdmmvfs::kDsfFileHeaderBytes);
    const std::uint8_t* bytes = file.data();
    CHECK(std::memcmp(bytes + 0x00, "DSD ", 4) == 0);
    CHECK(LoadLe64(bytes + 0x04) == 28);
    CHECK(LoadLe64(bytes + 0x0C) == file.size());
    const std::uint64_t audio_bytes = LoadLe64(bytes + 0x54) - 12;
    CHECK(LoadLe64(bytes + 0x14) == (has_id3 ? sacdmmvfs::kDsfFileHeaderBytes + audio_bytes : 0));
    CHECK(std::memcmp(bytes + 0x1C, "fmt ", 4) == 0);
    CHECK(LoadLe64(bytes + 0x20) == 52);
    CHECK(LoadLe32(bytes + 0x28) == 1);
    CHECK(LoadLe32(bytes + 0x2C) == 0);
    CHECK(LoadLe32(bytes + 0x30) == sacdmmvfs::DsfChannelType(static_cast<std::uint8_t>(channels)));
    CHECK(LoadLe32(bytes + 0x34) == channels);
    CHECK(LoadLe32(bytes + 0x38) == 2822400);
    CHECK(LoadLe32(bytes + 0x3C) == 1);
    CHECK(LoadLe64(bytes + 0x40) == static_cast<std::uint64_t>(frames) * 37632);
    CHECK(LoadLe32(bytes + 0x48) == 4096);
    CHECK(LoadLe32(bytes + 0x4C) == 0);
    CHECK(std::memcmp(bytes + 0x50, "data", 4) == 0);
    CHECK(sacdmmvfs::kDsfFileHeaderBytes + audio_bytes + (has_id3 ? file.size() - (sacdmmvfs::kDsfFileHeaderBytes + audio_bytes) : 0) == file.size());
}

std::vector<std::uint8_t> ReadAll(sacdmmvfs::VirtualDsfStream& stream) {
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(stream.FileSize()));
    REQUIRE(stream.Read(0, bytes) == bytes.size());
    std::uint8_t extra = 0xAB;
    CHECK(stream.Read(stream.FileSize(), std::span<std::uint8_t>(&extra, 1)) == 0);
    CHECK(extra == 0xAB);
    return bytes;
}

}  // namespace

TEST_CASE("bit reversal matches the independent byte swap", "[dsf]") {
    for (int value = 0; value < 256; ++value) {
        CHECK(sacdmmvfs::kBitReverse[static_cast<std::size_t>(value)] == ReverseByte(static_cast<std::uint8_t>(value)));
    }
    CHECK(sacdmmvfs::kBitReverse[0x01] == 0x80);
    CHECK(sacdmmvfs::kBitReverse[0x80] == 0x01);
    CHECK(sacdmmvfs::kBitReverse[0xF0] == 0x0F);
    CHECK(sacdmmvfs::kBitReverse[0x69] == 0x96);
}

TEST_CASE("aligned stereo DSF mapping", "[dsf]") {
    constexpr std::uint32_t frames = 128;
    constexpr std::uint32_t channels = 2;
    const auto interleaved = Pattern(channels, frames, 0x1111u);
    const std::uint64_t channel_bytes = static_cast<std::uint64_t>(frames) * 4704;
    REQUIRE(channel_bytes % 4096 == 0);
    auto stream = sacdmmvfs::MakeVirtualDsf(channels, frames, interleaved, {}, 0x00);
    CHECK(stream->BlocksPerChannel() == channel_bytes / 4096);
    CHECK(stream->AudioBytes() == channel_bytes * channels);
    CHECK(stream->Id3Bytes() == 0);
    const auto actual = ReadAll(*stream);
    const auto expected = ReferenceDsf(channels, frames, interleaved, {}, 0x00);
    CheckHeader(actual, channels, frames, false);
    CHECK(actual == expected);
}

TEST_CASE("unaligned stereo and six-channel tails use the requested pad byte", "[dsf]") {
    const std::vector<std::uint8_t> id3 = {0x49, 0x44, 0x33, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    const auto stereo = Pattern(2, 1, 0x2222u);
    auto padded = sacdmmvfs::MakeVirtualDsf(2, 1, stereo, id3, 0x69);
    const auto stereo_file = ReadAll(*padded);
    const auto stereo_expected = ReferenceDsf(2, 1, stereo, id3, 0x69);
    CheckHeader(stereo_file, 2, 1, true);
    CHECK(stereo_file == stereo_expected);
    REQUIRE(padded->BlocksPerChannel() == 2);
    const std::uint64_t first_pad = sacdmmvfs::kDsfFileHeaderBytes + 4096ull * 2 + (4704 - 4096);
    CHECK(stereo_file[static_cast<std::size_t>(first_pad)] == 0x69);
    CHECK(stereo_file[static_cast<std::size_t>(first_pad - 1)] == ReverseByte(stereo[static_cast<std::size_t>(4703 * 2)]));

    auto zeros = sacdmmvfs::MakeVirtualDsf(2, 1, stereo, {}, 0x00);
    const auto zero_file = ReadAll(*zeros);
    CHECK(zero_file[static_cast<std::size_t>(sacdmmvfs::kDsfFileHeaderBytes + 4096ull * 2 + (4704 - 4096))] == 0x00);
    CHECK(zero_file == ReferenceDsf(2, 1, stereo, {}, 0x00));

    const auto six = Pattern(6, 1, 0x6666u);
    auto mch = sacdmmvfs::MakeVirtualDsf(6, 1, six, {}, 0x69);
    CHECK(mch->Channels() == 6);
    const auto mch_file = ReadAll(*mch);
    CheckHeader(mch_file, 6, 1, false);
    CHECK(LoadLe32(mch_file.data() + 0x30) == 7);
    CHECK(LoadLe32(mch_file.data() + 0x34) == 6);
    CHECK(mch_file == ReferenceDsf(6, 1, six, {}, 0x69));
}

TEST_CASE("randomized DSF reads match the contiguous reference", "[dsf]") {
    const std::vector<std::uint8_t> id3 = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    const auto interleaved = Pattern(2, 1, 0x5ACDu);
    const auto expected = ReferenceDsf(2, 1, interleaved, id3, 0x69);
    auto stream = sacdmmvfs::MakeVirtualDsf(2, 1, interleaved, id3, 0x69);
    std::mt19937 rng(0x5ACD0001u);
    std::uniform_int_distribution<std::uint32_t> offset_dist(0, static_cast<std::uint32_t>(expected.size()));
    std::uniform_int_distribution<std::uint32_t> length_dist(1, 8192);
    for (int sample = 0; sample < 5000; ++sample) {
        const std::uint64_t offset = offset_dist(rng);
        const std::uint32_t length = length_dist(rng);
        std::vector<std::uint8_t> got(length, 0xCD);
        const std::size_t count = stream->Read(offset, got);
        const std::uint64_t remain = offset >= expected.size() ? 0 : expected.size() - offset;
        const std::size_t expect_count = remain < length ? static_cast<std::size_t>(remain) : static_cast<std::size_t>(length);
        REQUIRE(count == expect_count);
        for (std::size_t index = 0; index < count; ++index) {
            REQUIRE(got[index] == expected[static_cast<std::size_t>(offset) + index]);
        }
    }
}
