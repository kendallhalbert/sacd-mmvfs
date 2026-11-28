#pragma once

#include "core/sacd_model.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace sacdmmvfs {

inline constexpr int kCatalogSchemaVersion = 1;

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

// SQLite catalog of virtual albums. The concrete store arrives in Sprint 2.
class CatalogStore {
public:
    virtual ~CatalogStore() = default;

    virtual VirtualTree LoadVirtualTree() = 0;
    virtual IsoSyncDiff SyncIsoRoots(const std::vector<std::wstring>& iso_roots) = 0;
};

}  // namespace sacdmmvfs
