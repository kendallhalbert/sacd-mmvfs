#include "catalog/id3_synthesizer.hpp"
#include "core/config.hpp"

#include <catch2/catch_test_macros.hpp>

#include <windows.h>

#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace {

std::uint32_t Be32(const std::uint8_t* bytes) {
    return (static_cast<std::uint32_t>(bytes[0]) << 24) | (static_cast<std::uint32_t>(bytes[1]) << 16) |
           (static_cast<std::uint32_t>(bytes[2]) << 8) | bytes[3];
}

std::string WidePayloadToUtf8(const std::vector<std::uint8_t>& payload) {
    REQUIRE(payload.size() >= 3);
    REQUIRE(payload[0] == 0x01);
    REQUIRE(payload[1] == 0xFF);
    REQUIRE(payload[2] == 0xFE);
    REQUIRE((payload.size() - 3) % 2 == 0);
    std::wstring wide;
    wide.reserve((payload.size() - 3) / 2);
    for (std::size_t index = 3; index < payload.size(); index += 2) {
        wide.push_back(static_cast<wchar_t>(payload[index] | (static_cast<wchar_t>(payload[index + 1]) << 8)));
    }
    if (wide.empty()) {
        return {};
    }
    const int count = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    REQUIRE(count > 0);
    std::string utf8(static_cast<std::size_t>(count), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), utf8.data(), count, nullptr, nullptr);
    return utf8;
}

std::map<std::string, std::string> TextFrames(const std::vector<std::uint8_t>& tag) {
    REQUIRE(tag.size() >= 10);
    CHECK(tag[0] == 'I');
    CHECK(tag[1] == 'D');
    CHECK(tag[2] == '3');
    CHECK(tag[3] == 0x03);
    CHECK(tag[4] == 0x00);
    CHECK(tag[5] == 0x00);
    std::uint32_t body = 0;
    REQUIRE(sacdmmvfs::DecodeSynchsafe32(tag.data() + 6, body));
    REQUIRE(tag.size() == 10u + body);
    std::uint8_t encoded[4] = {};
    sacdmmvfs::EncodeSynchsafe32(body, encoded);
    CHECK(std::memcmp(tag.data() + 6, encoded, 4) == 0);

    std::map<std::string, std::string> frames;
    std::size_t offset = 10;
    std::uint32_t consumed = 0;
    while (offset + 10 <= tag.size()) {
        if (tag[offset] == 0) {
            break;
        }
        const std::string id(reinterpret_cast<const char*>(tag.data() + offset), 4);
        const std::uint32_t size = Be32(tag.data() + offset + 4);
        CHECK(tag[offset + 8] == 0);
        CHECK(tag[offset + 9] == 0);
        REQUIRE(offset + 10 + size <= tag.size());
        std::vector<std::uint8_t> payload(tag.begin() + static_cast<std::ptrdiff_t>(offset + 10), tag.begin() + static_cast<std::ptrdiff_t>(offset + 10 + size));
        if (size > 128) {
            CHECK((tag[offset + 7] & 0x80) != 0);
            CHECK(tag[offset + 4] == 0);
            CHECK(tag[offset + 5] == 0);
            CHECK(tag[offset + 6] == 0);
        }
        frames[id] = WidePayloadToUtf8(payload);
        offset += 10u + size;
        consumed += 10u + size;
    }
    CHECK(consumed == body);
    return frames;
}

sacdmmvfs::Id3Fields BaseFields() {
    sacdmmvfs::Id3Fields fields;
    fields.title = "Title";
    fields.artist = "Artist";
    fields.album_artist = "Album Artist";
    fields.album = "Dark Side";
    fields.composer = "Composer";
    fields.publisher = "Label";
    fields.isrc = "USABC2400001";
    fields.track_number = 2;
    fields.track_count = 12;
    fields.disc_number = 1;
    fields.disc_count = 2;
    fields.year = 2020;
    fields.mch_album_suffix = "[5.1]";
    return fields;
}

}  // namespace

TEST_CASE("ID3v2.3 text frames use synchsafe tag size, be32 frame size, and UTF-16LE", "[id3]") {
    sacdmmvfs::Id3Fields fields = BaseFields();
    fields.composer = std::string(80, 'A');
    const auto tag = sacdmmvfs::SynthesizeId3v23(fields);
    const auto frames = TextFrames(tag);
    CHECK(frames.at("TIT2") == "Title");
    CHECK(frames.at("TPE1") == "Artist");
    CHECK(frames.at("TPE2") == "Album Artist");
    CHECK(frames.at("TRCK") == "02/12");
    CHECK(frames.at("TPOS") == "01/02");
    CHECK(frames.at("TYER") == "2020");
    CHECK(frames.at("TCOM") == fields.composer);
    CHECK(frames.at("TSRC") == "USABC2400001");
    CHECK(frames.at("TPUB") == "Label");
    CHECK(frames.at("TCOM").size() == 80);
}

TEST_CASE("TALB suffix follows area_mode and channel layout", "[id3]") {
    sacdmmvfs::Id3Fields fields = BaseFields();
    fields.disc_count = 1;
    fields.area_mode = sacdmmvfs::AreaMode::Both;
    fields.multichannel = true;
    CHECK(TextFrames(sacdmmvfs::SynthesizeId3v23(fields)).at("TALB") == "Dark Side [5.1]");
    CHECK(TextFrames(sacdmmvfs::SynthesizeId3v23(fields)).count("TPOS") == 0);

    fields.multichannel = false;
    CHECK(TextFrames(sacdmmvfs::SynthesizeId3v23(fields)).at("TALB") == "Dark Side");

    fields.multichannel = true;
    fields.area_mode = sacdmmvfs::AreaMode::StereoOnly;
    CHECK(TextFrames(sacdmmvfs::SynthesizeId3v23(fields)).at("TALB") == "Dark Side");

    fields.area_mode = sacdmmvfs::AreaMode::MultichannelOnly;
    CHECK(TextFrames(sacdmmvfs::SynthesizeId3v23(fields)).at("TALB") == "Dark Side");
}

TEST_CASE("default ID3 uses Scarlet Book credits and the multichannel album suffix", "[id3]") {
    sacdmmvfs::Disc disc;
    disc.text.album_title = "Sync Album";
    disc.text.album_artist = "Sync Artist";
    disc.text.album_publisher = "Label";
    disc.album_set_size = 2;
    disc.album_sequence_number = 1;
    disc.disc_date_year = 1999;
    sacdmmvfs::Area area;
    area.type = sacdmmvfs::AreaType::Multichannel;
    sacdmmvfs::Track track;
    track.number = 3;
    track.text.title = "Surround";
    track.text.performer = "Player";
    track.text.composer = "Writer";
    track.isrc.country = "US";
    track.isrc.owner = "ABC";
    track.isrc.year = "24";
    track.isrc.designation = "00001";
    area.tracks = {track, track, track};

    sacdmmvfs::ServiceConfig config;
    config.area_mode = sacdmmvfs::AreaMode::Both;
    config.mch_album_suffix = "[5.1]";
    const auto frames = TextFrames(sacdmmvfs::SynthesizeDefaultId3(disc, area, track, config));
    CHECK(frames.at("TIT2") == "Surround");
    CHECK(frames.at("TPE1") == "Player");
    CHECK(frames.at("TPE2") == "Sync Artist");
    CHECK(frames.at("TALB") == "Sync Album [5.1]");
    CHECK(frames.at("TRCK") == "03/03");
    CHECK(frames.at("TPOS") == "01/02");
    CHECK(frames.at("TYER") == "1999");
    CHECK(frames.at("TCOM") == "Writer");
    CHECK(frames.at("TSRC") == "USABC2400001");
    CHECK(frames.at("TPUB") == "Label");

    config.area_mode = sacdmmvfs::AreaMode::MultichannelOnly;
    CHECK(TextFrames(sacdmmvfs::SynthesizeDefaultId3(disc, area, track, config)).at("TALB") == "Sync Album");
}
