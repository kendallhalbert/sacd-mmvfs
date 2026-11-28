#pragma once

#include "core/sacd_model.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace sacdmmvfs {

// Sidecar layout under data_dir:
//   sidecars\<iso_sha256_prefix>\<area>_trackNN.id3
//   sidecars\<iso_sha256_prefix>\artwork\<area>\*.jpg|jpeg|png|webp
//
// Absent: the sidecar file does not exist. Serve the synthesized Scarlet Book tag.
// Empty: the sidecar file exists and is 0 bytes. Serve no ID3 (metadata_offset = 0).
// Present: the sidecar file holds the raw ID3v2 bytes written by the tagger.
enum class SidecarPresence {
    Absent,
    Empty,
    Present,
};

struct TrackSidecarRef {
    std::string iso_sha256_prefix;
    AreaType area = AreaType::Stereo;
    std::uint8_t track_num = 0;
};

class SidecarStore {
public:
    virtual ~SidecarStore() = default;

    virtual SidecarPresence Presence(const TrackSidecarRef& track) const = 0;
    virtual std::vector<std::uint8_t> ReadId3(const TrackSidecarRef& track) const = 0;
    virtual void WriteId3Atomic(const TrackSidecarRef& track, std::span<const std::uint8_t> id3) = 0;
    virtual void SetSidecarTimestamp(const TrackSidecarRef& track, std::uint64_t filetime) = 0;
};

}  // namespace sacdmmvfs
