#include "core/dst_decoder.hpp"
#include "core/iso_file.hpp"
#include "core/sacd_model.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <vector>

namespace {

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

std::uint8_t ReverseByte(std::uint8_t value) {
    std::uint8_t reversed = 0;
    for (int bit = 0; bit < 8; ++bit) {
        reversed = static_cast<std::uint8_t>((reversed << 1) | (value & 0x01));
        value = static_cast<std::uint8_t>(value >> 1);
    }
    return reversed;
}

std::vector<std::uint8_t> ReferenceAudio(
    std::uint32_t channels,
    std::uint32_t frames,
    const std::vector<std::uint8_t>& interleaved,
    std::uint8_t pad) {
    const std::uint64_t channel_bytes = static_cast<std::uint64_t>(frames) * sacdmmvfs::kSacdFrameBytesPerChannel;
    const std::uint64_t blocks = (channel_bytes + 4096 - 1) / 4096;
    const std::uint64_t audio_bytes = blocks * 4096 * channels;
    std::vector<std::uint8_t> audio(static_cast<std::size_t>(audio_bytes), pad);
    for (std::uint64_t index = 0; index < channel_bytes; ++index) {
        const std::uint64_t group = index / 4096;
        const std::uint64_t within = index % 4096;
        for (std::uint32_t channel = 0; channel < channels; ++channel) {
            const std::size_t source = static_cast<std::size_t>(index * channels + channel);
            const std::size_t destination = static_cast<std::size_t>(group * 4096 * channels + static_cast<std::uint64_t>(channel) * 4096 + within);
            audio[destination] = ReverseByte(interleaved[source]);
        }
    }
    return audio;
}

std::vector<std::uint8_t> ReadAudio(sacdmmvfs::VirtualDsfStream& stream) {
    std::vector<std::uint8_t> audio(static_cast<std::size_t>(stream.AudioBytes()));
    std::size_t filled = 0;
    const std::size_t chunks[] = {1, 100, 2016, 4095, 4096, 4704, 8192};
    std::size_t chunk_index = 0;
    while (filled < audio.size()) {
        const std::size_t ask = std::min(chunks[chunk_index % 7], audio.size() - filled);
        const std::size_t got = stream.Read(sacdmmvfs::kDsfFileHeaderBytes + filled, std::span<std::uint8_t>(audio.data() + filled, ask));
        REQUIRE(got == ask);
        filled += got;
        ++chunk_index;
    }
    return audio;
}

void PutBe16(std::uint8_t* destination, std::uint16_t value) {
    destination[0] = static_cast<std::uint8_t>(value >> 8);
    destination[1] = static_cast<std::uint8_t>(value);
}

std::uint32_t LoadLe32(const std::uint8_t* source) {
    return static_cast<std::uint32_t>(source[0]) | (static_cast<std::uint32_t>(source[1]) << 8) |
           (static_cast<std::uint32_t>(source[2]) << 16) | (static_cast<std::uint32_t>(source[3]) << 24);
}

}  // namespace

TEST_CASE("uncompressed 3-in-14 stereo seeks by sector and maps to DSF", "[dst]") {
    constexpr std::uint32_t channels = 2;
    constexpr std::uint32_t frames = 3;
    constexpr std::uint32_t audio_per_sector = 2016;
    constexpr std::uint32_t sectors = 14;
    std::vector<std::uint8_t> interleaved(static_cast<std::size_t>(frames) * 4704 * channels);
    for (std::size_t index = 0; index < interleaved.size(); ++index) {
        interleaved[index] = static_cast<std::uint8_t>(index * 17u + 3u);
    }
    std::vector<std::uint8_t> image(sectors * 2048u);
    for (std::uint32_t sector = 0; sector < sectors; ++sector) {
        std::uint8_t* bytes = image.data() + sector * 2048u;
        bytes[0] = 0x40;
        PutBe16(bytes + 1, 0x381B);
        PutBe16(bytes + 3, 0x17E0);
        std::memset(bytes + 5, 0x5A, 27);
        std::memcpy(bytes + 32, interleaved.data() + static_cast<std::size_t>(sector) * audio_per_sector, audio_per_sector);
    }

    sacdmmvfs::Disc disc;
    disc.sector_size = 2048;
    sacdmmvfs::Area area;
    area.type = sacdmmvfs::AreaType::Stereo;
    area.frame_format = sacdmmvfs::FrameFormat::Dsd3In14;
    area.channel_count = channels;
    area.track_start_lsn = 0;
    area.track_end_lsn = sectors - 1;
    sacdmmvfs::Track track;
    track.number = 1;
    track.start_lsn = 0;
    track.length_lsn = sectors;
    track.frame_count = frames;
    area.tracks.push_back(track);

    auto iso = std::make_shared<sacdmmvfs::MemoryIso>(std::move(image));
    auto stream = sacdmmvfs::OpenTrackStream(iso, disc, area, track, {}, 0x00);
    CHECK(stream->UsesDirectSectorSeek());
    CHECK(stream->Channels() == 2);
    CHECK(stream->FrameCount() == frames);
    const auto audio = ReadAudio(*stream);
    CHECK(audio == ReferenceAudio(channels, frames, interleaved, 0x00));
    std::uint8_t header[92] = {};
    REQUIRE(stream->Read(0, header) == 92);
    CHECK(std::memcmp(header, "DSD ", 4) == 0);
    CHECK(LoadLe32(header + 0x3C) == 1);
    CHECK(LoadLe32(header + 0x48) == 4096);
    CHECK(LoadLe32(header + 0x38) == 2822400);
}

TEST_CASE("uncompressed track starts at its frame timecode", "[dst]") {
    constexpr std::uint32_t channels = 2;
    constexpr std::uint32_t frames = 3;
    constexpr std::uint32_t audio_per_sector = 2016;
    constexpr std::uint32_t lead = 1344;
    constexpr std::uint32_t head = audio_per_sector - lead;
    constexpr std::uint32_t sectors = 15;
    const std::uint32_t track_bytes = frames * 4704 * channels;
    std::vector<std::uint8_t> interleaved(track_bytes);
    for (std::size_t index = 0; index < interleaved.size(); ++index) {
        interleaved[index] = static_cast<std::uint8_t>(index * 17u + 9u);
    }
    std::vector<std::uint8_t> image(static_cast<std::size_t>(sectors) * 2048u);
    std::size_t copied = 0;
    for (std::uint32_t sector = 0; sector < sectors; ++sector) {
        std::uint8_t* bytes = image.data() + sector * 2048u;
        if (sector == 0) {
            bytes[0] = 0x64;
            PutBe16(bytes + 1, 0x3816);
            PutBe16(bytes + 3, 0x1540);
            PutBe16(bytes + 5, 0x92A0);
            std::memset(bytes + 10, 0x5A, 22);
            std::memset(bytes + 32, 0xEE, lead);
            std::memcpy(bytes + 32 + lead, interleaved.data(), head);
            copied = head;
            continue;
        }
        bytes[0] = 0x44;
        PutBe16(bytes + 1, 0x3818);
        PutBe16(bytes + 3, 0x17E0);
        bytes[7] = 1;
        std::memset(bytes + 8, 0x5A, 24);
        const std::uint32_t take = std::min<std::uint32_t>(audio_per_sector, track_bytes - static_cast<std::uint32_t>(copied));
        std::memcpy(bytes + 32, interleaved.data() + copied, take);
        if (take < audio_per_sector) {
            std::memset(bytes + 32 + take, 0x11, audio_per_sector - take);
        }
        copied += take;
    }
    REQUIRE(copied == track_bytes);

    sacdmmvfs::Disc disc;
    disc.sector_size = 2048;
    sacdmmvfs::Area area;
    area.type = sacdmmvfs::AreaType::Stereo;
    area.frame_format = sacdmmvfs::FrameFormat::Dsd3In14;
    area.channel_count = channels;
    area.track_start_lsn = 0;
    area.track_end_lsn = sectors - 1;
    sacdmmvfs::Track track;
    track.number = 2;
    track.start_lsn = 0;
    track.length_lsn = sectors;
    track.frame_count = frames;
    track.start_frame = 0;
    area.tracks.push_back(track);

    auto iso = std::make_shared<sacdmmvfs::MemoryIso>(image);
    auto stream = sacdmmvfs::OpenTrackStream(iso, disc, area, track, {}, 0x00);
    CHECK(stream->UsesDirectSectorSeek());
    const auto expected = ReferenceAudio(channels, frames, interleaved, 0x00);
    CHECK(ReadAudio(*stream) == expected);

    area.frame_format = sacdmmvfs::FrameFormat::Dsd3In16;
    auto sequential = sacdmmvfs::OpenTrackStream(iso, disc, area, track, {}, 0x00);
    CHECK_FALSE(sequential->UsesDirectSectorSeek());
    CHECK(ReadAudio(*sequential) == expected);
}

TEST_CASE("multi-sector DST frames reassemble through a per-instance decoder", "[dst]") {
    constexpr std::uint32_t channels = 2;
    constexpr std::uint32_t frame_bytes = 4704 * channels;
    std::vector<std::uint8_t> interleaved(frame_bytes);
    for (std::size_t index = 0; index < interleaved.size(); ++index) {
        interleaved[index] = static_cast<std::uint8_t>(index * 3u + 1u);
    }
    std::vector<std::uint8_t> unit(1 + frame_bytes);
    unit[0] = 0x00;
    std::memcpy(unit.data() + 1, interleaved.data(), interleaved.size());

    const std::uint32_t lengths[5] = {2041, 2045, 2045, 2045, 1233};
    std::vector<std::uint8_t> image(5u * 2048u);
    std::size_t consumed = 0;
    for (std::uint32_t sector = 0; sector < 5; ++sector) {
        std::uint8_t* bytes = image.data() + sector * 2048u;
        const std::uint32_t length = lengths[sector];
        if (sector == 0) {
            bytes[0] = 0x25;
            PutBe16(bytes + 1, static_cast<std::uint16_t>(0x9000u | length));
            bytes[3] = 0;
            bytes[4] = 0;
            bytes[5] = 0;
            bytes[6] = static_cast<std::uint8_t>(5u << 2);
            std::memcpy(bytes + 7, unit.data() + consumed, length);
        } else {
            bytes[0] = 0x21;
            PutBe16(bytes + 1, static_cast<std::uint16_t>(0x1000u | length));
            std::memcpy(bytes + 3, unit.data() + consumed, length);
        }
        consumed += length;
    }
    REQUIRE(consumed == unit.size());

    sacdmmvfs::Disc disc;
    disc.sector_size = 2048;
    sacdmmvfs::Area area;
    area.frame_format = sacdmmvfs::FrameFormat::Dst;
    area.channel_count = channels;
    area.track_end_lsn = 4;
    sacdmmvfs::Track track;
    track.number = 1;
    track.start_lsn = 0;
    track.length_lsn = 5;
    track.frame_count = 1;
    track.start_frame = 0;

    auto iso = std::make_shared<sacdmmvfs::MemoryIso>(std::move(image));
    auto first = sacdmmvfs::OpenTrackStream(iso, disc, area, track, {}, 0x00);
    auto second = sacdmmvfs::OpenTrackStream(iso, disc, area, track, {}, 0x00);
    CHECK_FALSE(first->UsesDirectSectorSeek());
    const auto audio = ReadAudio(*first);
    const auto again = ReadAudio(*second);
    const auto expected = ReferenceAudio(channels, 1, interleaved, 0x00);
    CHECK(audio == expected);
    CHECK(again == expected);
}

TEST_CASE("DST search honors the area audio start", "[dst]") {
    constexpr std::uint32_t channels = 2;
    constexpr std::uint32_t frame_bytes = 4704 * channels;
    constexpr std::uint32_t start_lsn = 50;
    std::vector<std::uint8_t> interleaved(frame_bytes);
    for (std::size_t index = 0; index < interleaved.size(); ++index) {
        interleaved[index] = static_cast<std::uint8_t>(index * 3u + 1u);
    }
    std::vector<std::uint8_t> unit(1 + frame_bytes);
    unit[0] = 0x00;
    std::memcpy(unit.data() + 1, interleaved.data(), interleaved.size());

    const std::uint32_t lengths[5] = {2041, 2045, 2045, 2045, 1233};
    std::vector<std::uint8_t> image(static_cast<std::size_t>(start_lsn + 5) * 2048u);
    image[2u * 2048u] = 0xFD;
    std::memset(image.data() + 2u * 2048u + 1, 0xFF, 32);
    std::size_t consumed = 0;
    for (std::uint32_t sector = 0; sector < 5; ++sector) {
        std::uint8_t* bytes = image.data() + static_cast<std::size_t>(start_lsn + sector) * 2048u;
        const std::uint32_t length = lengths[sector];
        if (sector == 0) {
            bytes[0] = 0x25;
            PutBe16(bytes + 1, static_cast<std::uint16_t>(0x9000u | length));
            bytes[3] = 0;
            bytes[4] = 0;
            bytes[5] = 0;
            bytes[6] = static_cast<std::uint8_t>(5u << 2);
            std::memcpy(bytes + 7, unit.data() + consumed, length);
        } else {
            bytes[0] = 0x21;
            PutBe16(bytes + 1, static_cast<std::uint16_t>(0x1000u | length));
            std::memcpy(bytes + 3, unit.data() + consumed, length);
        }
        consumed += length;
    }
    REQUIRE(consumed == unit.size());

    sacdmmvfs::Disc disc;
    disc.sector_size = 2048;
    sacdmmvfs::Area area;
    area.frame_format = sacdmmvfs::FrameFormat::Dst;
    area.channel_count = channels;
    area.track_start_lsn = 10;
    area.track_end_lsn = start_lsn + 4;
    sacdmmvfs::Track track;
    track.number = 1;
    track.start_lsn = start_lsn;
    track.length_lsn = 5;
    track.frame_count = 1;
    track.start_frame = 0;

    auto iso = std::make_shared<sacdmmvfs::MemoryIso>(image);
    auto bounded = sacdmmvfs::OpenTrackStream(iso, disc, area, track, {}, 0x00);
    CHECK(ReadAudio(*bounded) == ReferenceAudio(channels, 1, interleaved, 0x00));

    area.track_start_lsn = 0;
    auto unbounded = sacdmmvfs::OpenTrackStream(iso, disc, area, track, {}, 0x00);
    std::vector<std::uint8_t> probe(16);
    CHECK_THROWS_AS(unbounded->Read(sacdmmvfs::kDsfFileHeaderBytes, probe), sacdmmvfs::ScarletBookError);
}

void WriteStereoDstFrame(std::vector<std::uint8_t>& image, std::uint32_t start_lsn, const std::vector<std::uint8_t>& unit) {
    const std::uint32_t lengths[5] = {2041, 2045, 2045, 2045, 1233};
    std::size_t consumed = 0;
    for (std::uint32_t sector = 0; sector < 5; ++sector) {
        std::uint8_t* bytes = image.data() + static_cast<std::size_t>(start_lsn + sector) * 2048u;
        const std::uint32_t length = lengths[sector];
        if (sector == 0) {
            bytes[0] = 0x25;
            PutBe16(bytes + 1, static_cast<std::uint16_t>(0x9000u | length));
            bytes[3] = 0;
            bytes[4] = 0;
            bytes[5] = 0;
            bytes[6] = static_cast<std::uint8_t>(5u << 2);
            std::memcpy(bytes + 7, unit.data() + consumed, length);
        } else {
            bytes[0] = 0x21;
            PutBe16(bytes + 1, static_cast<std::uint16_t>(0x1000u | length));
            std::memcpy(bytes + 3, unit.data() + consumed, length);
        }
        consumed += length;
    }
    REQUIRE(consumed == unit.size());
}

void PoisonAudioSector(std::vector<std::uint8_t>& image, std::uint32_t lsn) {
    image[static_cast<std::size_t>(lsn) * 2048u] = 0xFD;
    std::memset(image.data() + static_cast<std::size_t>(lsn) * 2048u + 1, 0xFF, 32);
}

std::vector<std::uint8_t> StereoDstUnit() {
    constexpr std::uint32_t frame_bytes = 4704 * 2;
    std::vector<std::uint8_t> interleaved(frame_bytes);
    for (std::size_t index = 0; index < interleaved.size(); ++index) {
        interleaved[index] = static_cast<std::uint8_t>(index * 3u + 1u);
    }
    std::vector<std::uint8_t> unit(1 + frame_bytes);
    unit[0] = 0x00;
    std::memcpy(unit.data() + 1, interleaved.data(), interleaved.size());
    return unit;
}

TEST_CASE("DST search includes a track that starts on the area audio sector", "[dst]") {
    constexpr std::uint32_t channels = 2;
    constexpr std::uint32_t start_lsn = 48;
    const std::vector<std::uint8_t> unit = StereoDstUnit();
    std::vector<std::uint8_t> image(static_cast<std::size_t>(start_lsn + 5) * 2048u);
    PoisonAudioSector(image, 8);
    WriteStereoDstFrame(image, start_lsn, unit);

    sacdmmvfs::Disc disc;
    disc.sector_size = 2048;
    sacdmmvfs::Area area;
    area.frame_format = sacdmmvfs::FrameFormat::Dst;
    area.channel_count = channels;
    area.track_start_lsn = start_lsn;
    area.track_end_lsn = start_lsn + 4;
    sacdmmvfs::Track track;
    track.number = 1;
    track.start_lsn = start_lsn;
    track.length_lsn = 5;
    track.frame_count = 1;
    track.start_frame = 0;

    auto iso = std::make_shared<sacdmmvfs::MemoryIso>(std::move(image));
    auto stream = sacdmmvfs::OpenTrackStream(iso, disc, area, track, {}, 0x00);
    const std::vector<std::uint8_t> interleaved(unit.begin() + 1, unit.end());
    CHECK(ReadAudio(*stream) == ReferenceAudio(channels, 1, interleaved, 0x00));
}

TEST_CASE("DST search for a later track stays inside the audio area", "[dst]") {
    constexpr std::uint32_t channels = 2;
    constexpr std::uint32_t start_lsn = 200;
    const std::vector<std::uint8_t> unit = StereoDstUnit();
    std::vector<std::uint8_t> image(static_cast<std::size_t>(start_lsn + 5) * 2048u);
    PoisonAudioSector(image, 120);
    WriteStereoDstFrame(image, start_lsn, unit);

    sacdmmvfs::Disc disc;
    disc.sector_size = 2048;
    sacdmmvfs::Area area;
    area.frame_format = sacdmmvfs::FrameFormat::Dst;
    area.channel_count = channels;
    area.track_start_lsn = 100;
    area.track_end_lsn = start_lsn + 4;
    sacdmmvfs::Track track;
    track.number = 2;
    track.start_lsn = start_lsn;
    track.length_lsn = 5;
    track.frame_count = 1;
    track.start_frame = 0;

    auto iso = std::make_shared<sacdmmvfs::MemoryIso>(std::move(image));
    auto stream = sacdmmvfs::OpenTrackStream(iso, disc, area, track, {}, 0x00);
    const std::vector<std::uint8_t> interleaved(unit.begin() + 1, unit.end());
    CHECK(ReadAudio(*stream) == ReferenceAudio(channels, 1, interleaved, 0x00));
}

namespace {

constexpr std::uint32_t kStereoAudioPerSector = 2016;

void WriteConstantStereoSector(std::uint8_t* bytes, const std::uint8_t* audio) {
    bytes[0] = 0x40;
    PutBe16(bytes + 1, 0x381B);
    PutBe16(bytes + 3, 0x17E0);
    std::memset(bytes + 5, 0x5A, 27);
    std::memcpy(bytes + 32, audio, kStereoAudioPerSector);
}

void WriteShortStereoSector(std::uint8_t* bytes, const std::uint8_t* audio, std::uint32_t audio_bytes) {
    bytes[0] = 0x40;
    PutBe16(bytes + 1, 0x381B);
    PutBe16(bytes + 3, static_cast<std::uint16_t>(0x1000u | audio_bytes));
    std::memset(bytes + 5, 0x5A, 27);
    std::memcpy(bytes + 32, audio, audio_bytes);
}

}  // namespace

TEST_CASE("last uncompressed sector of the area may be short", "[dst]") {
    constexpr std::uint32_t channels = 2;
    constexpr std::uint32_t short_audio = 1344;
    constexpr std::uint32_t earlier_frames = 3;
    constexpr std::uint32_t earlier_sectors = 14;
    constexpr std::uint32_t tail_full_sectors = 4;
    constexpr std::uint32_t sectors = earlier_sectors + tail_full_sectors + 1;
    const std::uint32_t earlier_bytes = earlier_frames * 4704 * channels;
    const std::uint32_t tail_bytes = tail_full_sectors * kStereoAudioPerSector + short_audio;
    REQUIRE(earlier_bytes == earlier_sectors * kStereoAudioPerSector);
    REQUIRE(tail_bytes == 4704u * channels);

    std::vector<std::uint8_t> earlier(earlier_bytes);
    std::vector<std::uint8_t> tail(tail_bytes);
    for (std::size_t index = 0; index < earlier.size(); ++index) {
        earlier[index] = static_cast<std::uint8_t>(index * 17u + 3u);
    }
    for (std::size_t index = 0; index < tail.size(); ++index) {
        tail[index] = static_cast<std::uint8_t>(index * 13u + 5u);
    }
    std::vector<std::uint8_t> image(static_cast<std::size_t>(sectors) * 2048u);
    for (std::uint32_t sector = 0; sector < earlier_sectors; ++sector) {
        WriteConstantStereoSector(image.data() + static_cast<std::size_t>(sector) * 2048u, earlier.data() + static_cast<std::size_t>(sector) * kStereoAudioPerSector);
    }
    for (std::uint32_t sector = 0; sector < tail_full_sectors; ++sector) {
        const std::uint32_t lsn = earlier_sectors + sector;
        WriteConstantStereoSector(
            image.data() + static_cast<std::size_t>(lsn) * 2048u,
            tail.data() + static_cast<std::size_t>(sector) * kStereoAudioPerSector);
    }
    WriteShortStereoSector(
        image.data() + static_cast<std::size_t>(sectors - 1) * 2048u,
        tail.data() + static_cast<std::size_t>(tail_full_sectors) * kStereoAudioPerSector,
        short_audio);

    sacdmmvfs::Disc disc;
    disc.sector_size = 2048;
    sacdmmvfs::Area area;
    area.type = sacdmmvfs::AreaType::Stereo;
    area.frame_format = sacdmmvfs::FrameFormat::Dsd3In14;
    area.channel_count = channels;
    area.track_start_lsn = 0;
    area.track_end_lsn = sectors - 1;
    auto iso = std::make_shared<sacdmmvfs::MemoryIso>(image);

    sacdmmvfs::Track earlier_track;
    earlier_track.number = 1;
    earlier_track.start_lsn = 0;
    earlier_track.length_lsn = earlier_sectors;
    earlier_track.frame_count = earlier_frames;
    auto earlier_stream = sacdmmvfs::OpenTrackStream(iso, disc, area, earlier_track, {}, 0x00);
    CHECK(earlier_stream->UsesDirectSectorSeek());
    CHECK(ReadAudio(*earlier_stream) == ReferenceAudio(channels, earlier_frames, earlier, 0x00));

    sacdmmvfs::Track closing;
    closing.number = 2;
    closing.start_lsn = earlier_sectors;
    closing.length_lsn = tail_full_sectors + 1;
    closing.frame_count = 1;
    auto closing_stream = sacdmmvfs::OpenTrackStream(iso, disc, area, closing, {}, 0x00);
    CHECK(closing_stream->UsesDirectSectorSeek());
    CHECK(ReadAudio(*closing_stream) == ReferenceAudio(channels, 1, tail, 0x00));
}

TEST_CASE("a short uncompressed sector before the area end still fails", "[dst]") {
    constexpr std::uint32_t channels = 2;
    std::vector<std::uint8_t> audio(kStereoAudioPerSector);
    for (std::size_t index = 0; index < audio.size(); ++index) {
        audio[index] = static_cast<std::uint8_t>(index + 1u);
    }
    std::vector<std::uint8_t> image(3u * 2048u);
    WriteConstantStereoSector(image.data(), audio.data());
    WriteShortStereoSector(image.data() + 2048, audio.data(), 1000);
    WriteConstantStereoSector(image.data() + 4096, audio.data());

    sacdmmvfs::Disc disc;
    disc.sector_size = 2048;
    sacdmmvfs::Area area;
    area.frame_format = sacdmmvfs::FrameFormat::Dsd3In14;
    area.channel_count = channels;
    area.track_end_lsn = 2;
    sacdmmvfs::Track track;
    track.number = 1;
    track.start_lsn = 0;
    track.length_lsn = 3;
    track.frame_count = 1;
    auto iso = std::make_shared<sacdmmvfs::MemoryIso>(std::move(image));
    auto stream = sacdmmvfs::OpenTrackStream(iso, disc, area, track, {}, 0x00);
    CHECK(stream->UsesDirectSectorSeek());
    std::vector<std::uint8_t> probe(64);
    bool threw = false;
    try {
        stream->Read(sacdmmvfs::kDsfFileHeaderBytes, std::span<std::uint8_t>(probe));
    } catch (const sacdmmvfs::ScarletBookError& error) {
        threw = true;
        CHECK(std::string(error.what()) == "uncompressed sector audio size is not constant");
    }
    CHECK(threw);
}

TEST_CASE("TOC frames past the short area end stay the DSF pad", "[dst]") {
    constexpr std::uint32_t channels = 2;
    constexpr std::uint32_t short_audio = 1344;
    constexpr std::uint32_t full_sectors = 4;
    constexpr std::uint8_t pad = 0x69;
    const std::uint32_t present = full_sectors * kStereoAudioPerSector + short_audio;
    REQUIRE(present == 4704u * channels);
    std::vector<std::uint8_t> present_bytes(present);
    for (std::size_t index = 0; index < present_bytes.size(); ++index) {
        present_bytes[index] = static_cast<std::uint8_t>(index * 17u + 3u);
    }
    std::vector<std::uint8_t> image(5u * 2048u);
    for (std::uint32_t sector = 0; sector < full_sectors; ++sector) {
        WriteConstantStereoSector(
            image.data() + static_cast<std::size_t>(sector) * 2048u,
            present_bytes.data() + static_cast<std::size_t>(sector) * kStereoAudioPerSector);
    }
    WriteShortStereoSector(image.data() + 4u * 2048u, present_bytes.data() + full_sectors * kStereoAudioPerSector, short_audio);

    sacdmmvfs::Disc disc;
    disc.sector_size = 2048;
    sacdmmvfs::Area area;
    area.frame_format = sacdmmvfs::FrameFormat::Dsd3In14;
    area.channel_count = channels;
    area.track_end_lsn = 4;
    sacdmmvfs::Track track;
    track.number = 1;
    track.start_lsn = 0;
    track.length_lsn = 5;
    track.frame_count = 2;
    auto iso = std::make_shared<sacdmmvfs::MemoryIso>(std::move(image));
    auto stream = sacdmmvfs::OpenTrackStream(iso, disc, area, track, {}, pad);

    std::vector<std::uint8_t> interleaved(static_cast<std::size_t>(track.frame_count) * 4704u * channels, ReverseByte(pad));
    std::memcpy(interleaved.data(), present_bytes.data(), present_bytes.size());
    CHECK(ReadAudio(*stream) == ReferenceAudio(channels, track.frame_count, interleaved, pad));
}

TEST_CASE("DST track ends on the area audio sector", "[dst]") {
    constexpr std::uint32_t channels = 2;
    const std::vector<std::uint8_t> unit = StereoDstUnit();
    std::vector<std::uint8_t> image(6u * 2048u);
    WriteStereoDstFrame(image, 0, unit);
    PoisonAudioSector(image, 5);

    sacdmmvfs::Disc disc;
    disc.sector_size = 2048;
    sacdmmvfs::Area area;
    area.frame_format = sacdmmvfs::FrameFormat::Dst;
    area.channel_count = channels;
    area.track_end_lsn = 4;
    sacdmmvfs::Track track;
    track.number = 1;
    track.start_lsn = 0;
    track.length_lsn = 5;
    track.frame_count = 1;
    track.start_frame = 0;

    auto iso = std::make_shared<sacdmmvfs::MemoryIso>(std::move(image));
    auto stream = sacdmmvfs::OpenTrackStream(iso, disc, area, track, {}, 0x00);
    const std::vector<std::uint8_t> interleaved(unit.begin() + 1, unit.end());
    CHECK(ReadAudio(*stream) == ReferenceAudio(channels, 1, interleaved, 0x00));
}

TEST_CASE("DST sector count does not read past the area audio end", "[dst]") {
    constexpr std::uint32_t channels = 2;
    const std::vector<std::uint8_t> unit = StereoDstUnit();
    std::vector<std::uint8_t> image(21u * 2048u);
    WriteStereoDstFrame(image, 0, unit);
    WriteStereoDstFrame(image, 5, unit);
    image[6] = static_cast<std::uint8_t>(20u << 2);
    image[5u * 2048u + 5] = 1;
    PoisonAudioSector(image, 20);

    sacdmmvfs::Disc disc;
    disc.sector_size = 2048;
    sacdmmvfs::Area area;
    area.frame_format = sacdmmvfs::FrameFormat::Dst;
    area.channel_count = channels;
    area.track_end_lsn = 9;
    sacdmmvfs::Track track;
    track.number = 1;
    track.start_lsn = 0;
    track.length_lsn = 10;
    track.frame_count = 2;
    track.start_frame = 0;

    auto iso = std::make_shared<sacdmmvfs::MemoryIso>(std::move(image));
    auto stream = sacdmmvfs::OpenTrackStream(iso, disc, area, track, {}, 0x00);
    std::vector<std::uint8_t> interleaved(unit.begin() + 1, unit.end());
    interleaved.insert(interleaved.end(), unit.begin() + 1, unit.end());
    CHECK(ReadAudio(*stream) == ReferenceAudio(channels, 2, interleaved, 0x00));
}
