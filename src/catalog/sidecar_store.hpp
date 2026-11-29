#pragma once

#include "core/sacd_model.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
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

struct ResolvedTrack {
    SidecarPresence presence = SidecarPresence::Absent;
    std::vector<std::uint8_t> id3;
    std::uint64_t file_size = 0;
    std::uint64_t last_write_ft = 0;
};

class SidecarStore {
public:
    explicit SidecarStore(std::wstring data_dir);

    SidecarPresence Presence(const TrackSidecarRef& track) const;
    std::vector<std::uint8_t> ReadId3(const TrackSidecarRef& track) const;
    void WriteId3Atomic(const TrackSidecarRef& track, std::span<const std::uint8_t> id3);
    void SetSidecarTimestamp(const TrackSidecarRef& track, std::uint64_t filetime);

    // Absent serves default_id3. A 0-byte sidecar serves an empty tag.
    // file_size is 92 + audio_bytes + id3.size(). last_write_ft is max(iso, sidecar).
    ResolvedTrack ResolveTrack(
        std::uint64_t audio_bytes,
        std::uint64_t iso_mtime_ft,
        const TrackSidecarRef& track,
        const std::vector<std::uint8_t>& default_id3) const;

    std::wstring Id3Path(const TrackSidecarRef& track) const;
    std::wstring ArtworkDirectory(std::string_view iso_sha256_prefix, AreaType area) const;
    void WriteArtworkAtomic(std::string_view iso_sha256_prefix, AreaType area, std::wstring_view filename, std::span<const std::uint8_t> bytes);

    static bool IsWhitelistedArtwork(std::wstring_view filename);

private:
    std::wstring data_dir_;
};

}  // namespace sacdmmvfs
