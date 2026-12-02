#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct sqlite3;

namespace sacdmmvfs {

// MediaMonkey stores the Windows volume serial as a signed 32-bit integer.
std::int32_t SignedVolumeSerial(std::uint32_t serial);

// MediaMonkey Songs.Rating for a POPM rating byte. Empty when the byte is not in the table.
std::optional<int> PopmByteToMmRating(std::uint8_t byte);

struct TxxxFrame {
    std::string description;
    std::string value;
};

struct PopmFrame {
    std::string email;
    std::uint8_t rating_byte = 0;
    std::optional<int> mm_rating;
    std::optional<std::uint64_t> counter;
};

struct CommFrame {
    std::string language;
    std::string description;
    std::string text;
};

struct ApicFrame {
    std::string mime;
    std::uint8_t picture_type = 0;
    std::string description;
    std::size_t image_bytes = 0;
};

struct ParseResult {
    bool ok = false;
    std::string error;
    int major = 0;
    int revision = 0;
    std::string title;
    std::string artist;
    std::string album;
    std::vector<TxxxFrame> txxx;
    std::vector<PopmFrame> popm;
    std::vector<CommFrame> comm;
    std::vector<ApicFrame> apic;
};

ParseResult ParseId3(const std::uint8_t* data, std::size_t size);

const TxxxFrame* FindTxxx(const ParseResult& tag, std::string_view description);

struct DsfSidecarCheck {
    bool ok = false;
    std::string error;
    std::uint64_t total_file_size = 0;
    std::uint64_t metadata_offset = 0;
};

// metadata_offset + sidecar_size == total_file_size, and an empty sidecar requires metadata_offset 0.
DsfSidecarCheck CheckDsfHeader(const std::uint8_t* dsf, std::size_t dsf_size, std::size_t sidecar_size);

struct GainSidecar {
    std::string song_path;
    ParseResult tag;
};

struct TagExpectation {
    std::string song_path;
    std::optional<std::string> title;
    std::optional<std::string> artist;
    std::optional<std::string> album;
    std::optional<int> rating;
    std::vector<std::pair<std::string, std::string>> custom;
    bool require_cover = false;
};

struct DbExpectations {
    std::uint32_t volume_serial = 0;
    bool check_distinct_albums = false;
    bool require_replaygain = false;
    double gain_tolerance_db = 0.02;
    std::optional<int> min_dsf_count;
    std::vector<GainSidecar> gains;
    std::vector<TagExpectation> tags;
};

struct DbReport {
    bool ok = false;
    std::vector<std::string> failures;
    int dsf_count = 0;
    std::int32_t expected_serial = 0;
    bool serial_found = false;
};

// Reads an already-open database. Does not close it.
DbReport InspectDatabase(sqlite3* database, const DbExpectations& expect);

}  // namespace sacdmmvfs
