#pragma once

#include "core/config.hpp"
#include "core/sacd_model.hpp"

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace sacdmmvfs {

inline constexpr int kCatalogSchemaVersion = 1;

class CatalogError : public std::runtime_error {
public:
    explicit CatalogError(const std::string& message);
};

struct CatalogTrack {
    std::int64_t id = 0;
    std::uint8_t track_num = 0;
    std::wstring filename;
    std::uint32_t start_lsn = 0;
    std::uint32_t end_lsn = 0;
    std::uint32_t start_frame = 0;
    std::uint32_t frame_count = 0;
    std::uint64_t audio_bytes = 0;
    std::vector<std::uint8_t> default_id3;
    bool has_sidecar = false;
    std::uint64_t sidecar_size = 0;
    std::uint64_t sidecar_mtime_ft = 0;
};

struct CatalogArea {
    std::int64_t id = 0;
    AreaType area_type = AreaType::Stereo;
    std::uint8_t channel_count = 0;
    FrameFormat frame_format = FrameFormat::Dst;
    std::wstring folder_name;
    std::vector<CatalogTrack> tracks;
};

struct CatalogIso {
    std::int64_t id = 0;
    std::wstring source_path;
    std::string iso_sha256_prefix;
    std::uint64_t file_size = 0;
    std::uint64_t mtime_ft = 0;
    // Relative path under the ISO root, one or more NTFS components separated by backslashes.
    // Directories on the share are kept, and the final component is the .iso file name.
    std::wstring album_folder_name;
    std::vector<CatalogArea> areas;
};

struct VirtualTree {
    std::vector<CatalogIso> isos;
};

struct IsoSyncDiff {
    std::vector<std::wstring> added;
    std::vector<std::wstring> updated;
    std::vector<std::wstring> removed;
};

// Strip characters Windows rejects, trailing dots and spaces, and reserved device names.
// An empty result becomes `fallback` (itself sanitized, or "Untitled").
std::wstring SanitizeNtfsComponent(std::wstring_view name, std::wstring_view fallback);

// First 16 hex characters of SHA-256 over the UTF-8 path. Sidecar directories stay with the path.
std::string IsoSha256Prefix(std::wstring_view absolute_path);

std::uint64_t DsfAudioBytes(std::uint32_t frame_count, std::uint8_t channel_count);

std::wstring VirtualTrackPath(const CatalogIso& iso, const CatalogArea& area, const CatalogTrack& track);

class CatalogStore {
public:
    explicit CatalogStore(std::wstring database_path);
    ~CatalogStore();

    CatalogStore(const CatalogStore&) = delete;
    CatalogStore& operator=(const CatalogStore&) = delete;

    VirtualTree LoadVirtualTree();
    IsoSyncDiff SyncIsoRoots(const std::vector<std::wstring>& iso_roots, const ServiceConfig& config);
    void ReplaceIso(CatalogIso iso);
    void UpdateTrackSidecar(std::int64_t track_id, bool has_sidecar, std::uint64_t sidecar_size, std::uint64_t sidecar_mtime_ft);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sacdmmvfs
