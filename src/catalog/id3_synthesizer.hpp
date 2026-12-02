#pragma once

#include "core/config.hpp"
#include "core/sacd_model.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace sacdmmvfs {

inline void EncodeSynchsafe32(std::uint32_t value, std::uint8_t out[4]) {
    out[0] = static_cast<std::uint8_t>((value >> 21) & 0x7F);
    out[1] = static_cast<std::uint8_t>((value >> 14) & 0x7F);
    out[2] = static_cast<std::uint8_t>((value >> 7) & 0x7F);
    out[3] = static_cast<std::uint8_t>(value & 0x7F);
}

inline bool DecodeSynchsafe32(const std::uint8_t in[4], std::uint32_t& out) {
    if ((in[0] | in[1] | in[2] | in[3]) & 0x80) {
        return false;
    }
    out = (static_cast<std::uint32_t>(in[0]) << 21) | (static_cast<std::uint32_t>(in[1]) << 14) |
          (static_cast<std::uint32_t>(in[2]) << 7) | static_cast<std::uint32_t>(in[3]);
    return true;
}

// Fields are UTF-8. Empty strings are omitted. TRCK is emitted as NN/TT.
// TALB gains " " + mch_album_suffix only when area_mode is Both and the track is multichannel.
struct Id3Fields {
    std::string title;
    std::string artist;
    std::string album_artist;
    std::string album;
    std::string composer;
    std::string publisher;
    std::string isrc;
    std::uint32_t track_number = 0;
    std::uint32_t track_count = 0;
    std::uint32_t disc_number = 0;
    std::uint32_t disc_count = 0;
    std::uint32_t year = 0;
    bool multichannel = false;
    AreaMode area_mode = AreaMode::Both;
    std::string mch_album_suffix = "[5.1]";
};

std::vector<std::uint8_t> SynthesizeId3v23(const Id3Fields& fields);

std::vector<std::uint8_t> SynthesizeDefaultId3(
    const Disc& disc,
    const Area& area,
    const Track& track,
    const ServiceConfig& config);

// Copies text frames from synthesized into sidecar when that frame is missing or empty.
// A non-empty text frame, and every non-text frame, stay as they are.
// Returns nullopt when sidecar is not a plain ID3v2.3 or v2.4 tag, or nothing was missing.
std::optional<std::vector<std::uint8_t>> FillMissingTextFrames(
    std::span<const std::uint8_t> sidecar,
    std::span<const std::uint8_t> synthesized);

}  // namespace sacdmmvfs
