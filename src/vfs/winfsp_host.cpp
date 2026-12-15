#include "vfs/winfsp_host.hpp"

#include "catalog/catalog_store.hpp"
#include "catalog/sidecar_store.hpp"
#include "core/config.hpp"
#include "core/dst_decoder.hpp"
#include "core/iso_file.hpp"
#include "core/scarlet_book_parser.hpp"
#include "service/service_log.hpp"
#include "vfs/io_failure_log.hpp"
#include "vfs/iso_watcher.hpp"
#include "vfs/tag_write_session.hpp"

#include <windows.h>
#include <winternl.h>

#ifndef PNTSTATUS
typedef NTSTATUS* PNTSTATUS;
#endif

#include <winfsp/winfsp.h>
#include <sddl.h>

#include <algorithm>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sacdmmvfs {
namespace {

constexpr long kNtCantWait = static_cast<long>(0xC00000D8L);
constexpr std::uint64_t kAllocationUnit = 4096;
constexpr std::uint64_t kFreeBytes = 1ull << 40;

enum class NodeKind {
    Directory,
    Track,
    Artwork,
};

struct FsNode {
    NodeKind kind = NodeKind::Directory;
    std::wstring name;
    std::wstring path;
    std::uint64_t index = 0;
    bool content_dir = false;
    std::string prefix;
    AreaType area = AreaType::Stereo;
    std::int64_t track_id = 0;
    std::uint8_t track_num = 0;
    std::uint8_t channel_count = 0;
    std::uint32_t frame_count = 0;
    std::uint32_t start_lsn = 0;
    std::uint32_t end_lsn = 0;
    std::uint32_t start_frame = 0;
    FrameFormat frame_format = FrameFormat::Dst;
    std::uint64_t audio_bytes = 0;
    std::uint64_t iso_mtime = 0;
    std::wstring iso_path;
    std::vector<std::uint8_t> active_id3;
    bool has_sidecar = false;
    std::uint64_t sidecar_size = 0;
    std::uint64_t sidecar_mtime = 0;
    std::wstring artwork_path;
    std::vector<std::shared_ptr<FsNode>> children;
};

struct OpenHandle {
    std::shared_ptr<FsNode> node;
    std::unique_ptr<TagWriteSession> session;
    std::unique_ptr<VirtualDsfStream> stream;
    // WinFsp reads one file on several threads. The DSF block cache and the DST
    // decoder are stateful, so those reads must run one at a time.
    std::mutex io;
    ReadFailureOnce read_failure;
    HANDLE artwork = INVALID_HANDLE_VALUE;
    PVOID dir_buffer = nullptr;

    ~OpenHandle() {
        if (dir_buffer != nullptr) {
            FspFileSystemDeleteDirectoryBuffer(&dir_buffer);
        }
        if (artwork != INVALID_HANDLE_VALUE) {
            CloseHandle(artwork);
        }
    }
};

struct IsoCache {
    std::shared_ptr<FileIso> file;
    std::uint32_t sector_size = kSacdLsnSize;
    std::uint32_t sector_offset = 0;
    std::uint32_t stereo_track_start_lsn = 0;
    std::uint32_t stereo_track_end_lsn = 0;
    std::uint32_t multichannel_track_start_lsn = 0;
    std::uint32_t multichannel_track_end_lsn = 0;
};

std::wstring LowerCopy(std::wstring value) {
    if (!value.empty()) {
        CharLowerBuffW(value.data(), static_cast<DWORD>(value.size()));
    }
    return value;
}

std::wstring NormalizePath(PWSTR file_name) {
    if (file_name == nullptr || file_name[0] == L'\0') {
        return L"\\";
    }
    std::wstring path(file_name);
    while (path.size() > 1 && (path.back() == L'\\' || path.back() == L'/')) {
        path.pop_back();
    }
    return path;
}

bool SplitPath(const std::wstring& path, std::wstring& parent, std::wstring& name) {
    if (path.size() <= 1) {
        return false;
    }
    const std::size_t slash = path.rfind(L'\\');
    if (slash == std::wstring::npos) {
        return false;
    }
    name = path.substr(slash + 1);
    parent = slash == 0 ? std::wstring(L"\\") : path.substr(0, slash);
    return !name.empty() && name != L"." && name != L"..";
}

std::uint64_t AllocationOf(std::uint64_t size) {
    if (size == 0) {
        return 0;
    }
    return (size + kAllocationUnit - 1) & ~(kAllocationUnit - 1);
}

std::uint64_t TrackBytes(const FsNode& node) {
    return kDsfFileHeaderBytes + node.audio_bytes + node.active_id3.size();
}

std::uint64_t VisibleWriteTime(const FsNode& node, std::uint64_t volume_creation_time) {
    if (node.kind != NodeKind::Track) {
        return volume_creation_time;
    }
    return node.iso_mtime > node.sidecar_mtime ? node.iso_mtime : node.sidecar_mtime;
}

void EnsureDirectory(const std::wstring& directory) {
    if (directory.size() <= 3) {
        return;
    }
    const DWORD attributes = GetFileAttributesW(directory.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES) {
        return;
    }
    const std::size_t slash = directory.find_last_of(L"\\/");
    if (slash != std::wstring::npos && slash > 0) {
        EnsureDirectory(directory.substr(0, slash));
    }
    CreateDirectoryW(directory.c_str(), nullptr);
}

std::wstring WinFspDiskDevice() {
    const char* narrow = FSP_FSCTL_DISK_DEVICE_NAME;
    std::wstring wide;
    while (*narrow != '\0') {
        wide.push_back(static_cast<wchar_t>(static_cast<unsigned char>(*narrow)));
        ++narrow;
    }
    return wide;
}

long WinStatus(DWORD error) {
    return static_cast<long>(FspNtStatusFromWin32(error));
}

}  // namespace

struct HostState {
    ServiceLog log;
    ServiceConfig config;
    std::unique_ptr<CatalogStore> catalog;
    std::unique_ptr<SidecarStore> sidecars;
    FSP_FILE_SYSTEM* filesystem = nullptr;
    std::shared_ptr<FsNode> root;
    std::unordered_map<std::wstring, std::shared_ptr<FsNode>> by_path;
    std::mutex mu;
    std::mutex iso_mu;
    std::unordered_map<std::wstring, std::shared_ptr<IsoCache>> iso_cache;
    std::unique_ptr<IsoWatcher> watcher;
    std::thread initial_sync;
    std::atomic<bool> stop{false};
    PSECURITY_DESCRIPTOR security = nullptr;
    DWORD security_size = 0;
    std::uint64_t next_index = 1;

    ~HostState() { Unmount(); }

    void Mount(const ServiceConfig& incoming);
    void Unmount();
    void SyncNow();

    std::shared_ptr<FsNode> FindUnlocked(const std::wstring& path) const;
    void ReplaceTreeUnlocked(const VirtualTree& tree);
    void FillFileInfo(const FsNode& node, const OpenHandle* handle, FSP_FSCTL_FILE_INFO* info) const;
    long CommitTag(OpenHandle& handle, FSP_FSCTL_FILE_INFO* info);
    void EnsureStream(OpenHandle& handle);
    void Publish(const IsoSyncDiff& diff, ULONG single_action, const std::wstring* single_path);
    long CopySecurity(PSECURITY_DESCRIPTOR descriptor, SIZE_T* size) const;
    TagWriteSession& SessionOf(OpenHandle& handle) const;
};

std::shared_ptr<FsNode> HostState::FindUnlocked(const std::wstring& path) const {
    const auto found = by_path.find(LowerCopy(path));
    if (found == by_path.end()) {
        return nullptr;
    }
    return found->second;
}

void HostState::ReplaceTreeUnlocked(const VirtualTree& tree) {
    auto next_root = std::make_shared<FsNode>();
    next_root->kind = NodeKind::Directory;
    next_root->path = L"\\";
    next_root->index = next_index++;
    std::unordered_map<std::wstring, std::shared_ptr<FsNode>> next_map;
    next_map.emplace(L"\\", next_root);

    const auto ensure_dir = [&](const std::shared_ptr<FsNode>& parent, const std::wstring& name) {
        const std::wstring path = parent->path == L"\\" ? L"\\" + name : parent->path + L"\\" + name;
        const auto found = next_map.find(LowerCopy(path));
        if (found != next_map.end()) {
            return found->second;
        }
        auto node = std::make_shared<FsNode>();
        node->kind = NodeKind::Directory;
        node->name = name;
        node->path = path;
        node->index = next_index++;
        parent->children.push_back(node);
        next_map.emplace(LowerCopy(path), node);
        return node;
    };

    for (const CatalogIso& iso : tree.isos) {
        std::shared_ptr<FsNode> album = next_root;
        std::wstring component;
        const auto descend = [&]() {
            if (component.empty()) {
                return;
            }
            album = ensure_dir(album, component);
            component.clear();
        };
        for (wchar_t ch : iso.album_folder_name) {
            if (ch == L'\\' || ch == L'/') {
                descend();
            } else {
                component.push_back(ch);
            }
        }
        descend();
        if (album == next_root) {
            album = ensure_dir(next_root, L"Album");
        }
        album->iso_mtime = iso.mtime_ft;
        album->iso_path = iso.source_path;
        for (const CatalogArea& area : iso.areas) {
            std::shared_ptr<FsNode> parent = album;
            if (!area.folder_name.empty()) {
                auto folder = std::make_shared<FsNode>();
                folder->kind = NodeKind::Directory;
                folder->name = area.folder_name;
                folder->path = album->path + L"\\" + area.folder_name;
                folder->content_dir = true;
                folder->prefix = iso.iso_sha256_prefix;
                folder->area = area.area_type;
                folder->iso_mtime = iso.mtime_ft;
                folder->iso_path = iso.source_path;
                folder->index = next_index++;
                album->children.push_back(folder);
                parent = folder;
                next_map.emplace(LowerCopy(folder->path), folder);
            } else {
                album->content_dir = true;
                album->prefix = iso.iso_sha256_prefix;
                album->area = area.area_type;
            }
            for (const CatalogTrack& track : area.tracks) {
                auto node = std::make_shared<FsNode>();
                node->kind = NodeKind::Track;
                node->name = track.filename;
                node->path = parent->path + L"\\" + track.filename;
                node->index = next_index++;
                node->prefix = iso.iso_sha256_prefix;
                node->area = area.area_type;
                node->track_id = track.id;
                node->track_num = track.track_num;
                node->channel_count = area.channel_count;
                node->frame_count = track.frame_count;
                node->start_lsn = track.start_lsn;
                node->end_lsn = track.end_lsn;
                node->start_frame = track.start_frame;
                node->frame_format = area.frame_format;
                node->audio_bytes = track.audio_bytes;
                node->iso_mtime = iso.mtime_ft;
                node->iso_path = iso.source_path;
                node->has_sidecar = track.has_sidecar;
                node->sidecar_size = track.sidecar_size;
                node->sidecar_mtime = track.sidecar_mtime_ft;
                const TrackSidecarRef ref{iso.iso_sha256_prefix, area.area_type, track.track_num};
                const ResolvedTrack resolved = sidecars->ResolveTrack(track.audio_bytes, 0, ref, track.default_id3);
                node->active_id3 = resolved.id3;
                if (resolved.presence == SidecarPresence::Absent) {
                    node->has_sidecar = false;
                    node->sidecar_size = 0;
                    node->sidecar_mtime = 0;
                } else {
                    node->has_sidecar = true;
                    node->sidecar_size = resolved.id3.size();
                    node->sidecar_mtime = resolved.last_write_ft;
                }
                parent->children.push_back(node);
                next_map.emplace(LowerCopy(node->path), node);
            }
        }
    }

    root = std::move(next_root);
    by_path = std::move(next_map);
}

void HostState::FillFileInfo(const FsNode& node, const OpenHandle* handle, FSP_FSCTL_FILE_INFO* info) const {
    std::memset(info, 0, sizeof(*info));
    info->FileAttributes = node.kind == NodeKind::Directory ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_ARCHIVE;
    info->CreationTime = config.volume_creation_time;
    info->IndexNumber = node.index;
    if (node.kind == NodeKind::Artwork && handle != nullptr && handle->artwork != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER size{};
        GetFileSizeEx(handle->artwork, &size);
        FILETIME write{};
        GetFileTime(handle->artwork, nullptr, nullptr, &write);
        info->FileSize = static_cast<UINT64>(size.QuadPart);
        info->LastWriteTime = (static_cast<UINT64>(write.dwHighDateTime) << 32) | write.dwLowDateTime;
    } else if (node.kind == NodeKind::Track) {
        if (handle != nullptr && handle->session) {
            info->FileSize = handle->session->FileSize();
            info->LastWriteTime = handle->session->has_explicit_last_write_time()
                                      ? handle->session->explicit_last_write_time()
                                      : VisibleWriteTime(node, config.volume_creation_time);
        } else {
            info->FileSize = TrackBytes(node);
            info->LastWriteTime = VisibleWriteTime(node, config.volume_creation_time);
        }
    }
    info->AllocationSize = AllocationOf(info->FileSize);
    info->LastAccessTime = info->LastWriteTime == 0 ? config.volume_creation_time : info->LastWriteTime;
    info->ChangeTime = info->LastAccessTime;
    if (info->LastWriteTime == 0) {
        info->LastWriteTime = config.volume_creation_time;
    }
}

TagWriteSession& HostState::SessionOf(OpenHandle& handle) const {
    if (!handle.session) {
        auto header = BuildDsfHeader(
            handle.node->channel_count,
            handle.node->frame_count,
            handle.node->audio_bytes,
            handle.node->active_id3.size());
        handle.session = std::make_unique<TagWriteSession>(
            handle.node->audio_bytes, std::move(header), handle.node->active_id3);
    }
    return *handle.session;
}

long HostState::CopySecurity(PSECURITY_DESCRIPTOR descriptor, SIZE_T* size) const {
    if (size == nullptr || security == nullptr) {
        return kNtSuccess;
    }
    if (*size < security_size) {
        *size = security_size;
        return kNtBufferOverflow;
    }
    if (descriptor != nullptr) {
        std::memcpy(descriptor, security, security_size);
    }
    *size = security_size;
    return kNtSuccess;
}

void HostState::EnsureStream(OpenHandle& handle) {
    if (handle.stream) {
        return;
    }
    std::shared_ptr<IsoCache> cache;
    {
        std::lock_guard<std::mutex> lock(iso_mu);
        const auto found = iso_cache.find(handle.node->iso_path);
        if (found != iso_cache.end()) {
            cache = found->second;
        } else {
            cache = std::make_shared<IsoCache>();
            cache->file = std::make_shared<FileIso>(handle.node->iso_path);
            const Disc disc = ParseScarletBook(*cache->file, handle.node->iso_path);
            cache->sector_size = disc.sector_size;
            cache->sector_offset = disc.sector_offset;
            if (disc.stereo) {
                cache->stereo_track_start_lsn = disc.stereo->track_start_lsn;
                cache->stereo_track_end_lsn = disc.stereo->track_end_lsn;
            }
            if (disc.multichannel) {
                cache->multichannel_track_start_lsn = disc.multichannel->track_start_lsn;
                cache->multichannel_track_end_lsn = disc.multichannel->track_end_lsn;
            }
            iso_cache.emplace(handle.node->iso_path, cache);
        }
    }
    Disc disc;
    disc.sector_size = cache->sector_size;
    disc.sector_offset = cache->sector_offset;
    Area area;
    area.type = handle.node->area;
    area.channel_count = handle.node->channel_count;
    area.frame_format = handle.node->frame_format;
    // The catalog does not store the area audio range. Without it the DST search
    // starts 48 sectors before the track and can parse a non-audio sector.
    if (area.type == AreaType::Stereo) {
        area.track_start_lsn = cache->stereo_track_start_lsn;
        area.track_end_lsn = cache->stereo_track_end_lsn;
    } else {
        area.track_start_lsn = cache->multichannel_track_start_lsn;
        area.track_end_lsn = cache->multichannel_track_end_lsn;
    }
    Track track;
    track.number = handle.node->track_num;
    track.start_lsn = handle.node->start_lsn;
    track.length_lsn = handle.node->end_lsn >= handle.node->start_lsn ? handle.node->end_lsn - handle.node->start_lsn + 1 : 0;
    track.start_frame = handle.node->start_frame;
    track.frame_count = handle.node->frame_count;
    std::shared_ptr<const IsoRandomAccess> iso = cache->file;
    handle.stream = OpenTrackStream(std::move(iso), disc, area, track, handle.node->active_id3, config.final_block_pad_byte);
}

long HostState::CommitTag(OpenHandle& handle, FSP_FSCTL_FILE_INFO* info) {
    TagWriteSession& session = *handle.session;
    std::vector<std::uint8_t> id3;
    const long valid = session.Commit(id3);
    if (valid != kNtSuccess) {
        log.Error(FormatTagCommitFailure(handle.node->path, "rejected virtual DSF tag write"));
        return valid;
    }
    const bool apply_time = ShouldApplySidecarTimestamp(session, config.honor_mm_timestamp_reset);
    const std::uint64_t requested_time = session.explicit_last_write_time();
    const TrackSidecarRef ref{handle.node->prefix, handle.node->area, handle.node->track_num};
    try {
        std::lock_guard<std::mutex> lock(mu);
        sidecars->WriteId3Atomic(ref, id3);
        if (apply_time) {
            sidecars->SetSidecarTimestamp(ref, requested_time);
        }
        const ResolvedTrack resolved = sidecars->ResolveTrack(handle.node->audio_bytes, 0, ref, id3);
        const std::uint64_t sidecar_time = apply_time ? requested_time : resolved.last_write_ft;
        if (handle.node->track_id != 0 && catalog) {
            catalog->UpdateTrackSidecar(handle.node->track_id, true, id3.size(), sidecar_time);
        }
        auto apply_node = [&](const std::shared_ptr<FsNode>& node) {
            if (!node) {
                return;
            }
            node->active_id3 = id3;
            node->has_sidecar = true;
            node->sidecar_size = id3.size();
            node->sidecar_mtime = sidecar_time;
        };
        apply_node(handle.node);
        apply_node(FindUnlocked(handle.node->path));
    } catch (const std::exception& error) {
        log.Error(FormatTagCommitFailure(handle.node->path, error.what()));
        return kNtUnexpectedIoError;
    }
    session.AcceptCommit();
    if (info != nullptr) {
        std::lock_guard<std::mutex> lock(mu);
        FillFileInfo(*handle.node, &handle, info);
    }
    Publish({}, FILE_ACTION_MODIFIED, &handle.node->path);
    return kNtSuccess;
}

void HostState::Publish(const IsoSyncDiff& diff, ULONG single_action, const std::wstring* single_path) {
    if (filesystem == nullptr) {
        return;
    }
    std::vector<std::pair<std::wstring, ULONG>> changes;
    if (single_path != nullptr) {
        changes.emplace_back(*single_path, single_action);
    }
    for (const std::wstring& path : diff.added) {
        changes.emplace_back(path, FILE_ACTION_ADDED);
    }
    for (const std::wstring& path : diff.removed) {
        changes.emplace_back(path, FILE_ACTION_REMOVED);
    }
    for (const std::wstring& path : diff.updated) {
        changes.emplace_back(path, FILE_ACTION_MODIFIED);
    }
    if (changes.empty()) {
        return;
    }
    long began = static_cast<long>(FspFileSystemNotifyBegin(filesystem, 1000));
    if (began == kNtCantWait) {
        Sleep(50);
        began = static_cast<long>(FspFileSystemNotifyBegin(filesystem, 1000));
    }
    if (began != kNtSuccess) {
        log.Error("WinFsp change notification was not started");
        return;
    }
    std::vector<std::uint8_t> buffer(128u * 1024u);
    ULONG used = 0;
    const auto flush = [&]() {
        if (used == 0) {
            return;
        }
        FspFileSystemNotify(filesystem, reinterpret_cast<FSP_FSCTL_NOTIFY_INFO*>(buffer.data()), used);
        used = 0;
    };
    for (const auto& change : changes) {
        const std::size_t name_bytes = change.first.size() * sizeof(wchar_t);
        const std::size_t record = sizeof(FSP_FSCTL_NOTIFY_INFO) + name_bytes;
        if (record > 0xFFFF) {
            continue;
        }
        std::vector<std::uint8_t> raw(record);
        auto* info = reinterpret_cast<FSP_FSCTL_NOTIFY_INFO*>(raw.data());
        info->Size = static_cast<UINT16>(record);
        info->Filter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_SIZE |
                       FILE_NOTIFY_CHANGE_LAST_WRITE;
        info->Action = change.second;
        std::memcpy(info->FileNameBuf, change.first.data(), name_bytes);
        if (FspFileSystemAddNotifyInfo(info, buffer.data(), static_cast<ULONG>(buffer.size()), &used) == FALSE) {
            flush();
            FspFileSystemAddNotifyInfo(info, buffer.data(), static_cast<ULONG>(buffer.size()), &used);
        }
    }
    flush();
    FspFileSystemNotifyEnd(filesystem);
}

NTSTATUS HostGetVolumeInfo(FSP_FILE_SYSTEM* filesystem, FSP_FSCTL_VOLUME_INFO* volume);
NTSTATUS HostSetVolumeLabel(FSP_FILE_SYSTEM* filesystem, PWSTR volume_label, FSP_FSCTL_VOLUME_INFO* volume);
NTSTATUS HostGetSecurityByName(
    FSP_FILE_SYSTEM* filesystem,
    PWSTR file_name,
    PUINT32 attributes,
    PSECURITY_DESCRIPTOR descriptor,
    SIZE_T* descriptor_size);
NTSTATUS HostCreate(
    FSP_FILE_SYSTEM* filesystem,
    PWSTR file_name,
    UINT32 create_options,
    UINT32 granted_access,
    UINT32 file_attributes,
    PSECURITY_DESCRIPTOR descriptor,
    UINT64 allocation_size,
    PVOID* context,
    FSP_FSCTL_FILE_INFO* info);
NTSTATUS HostOpen(
    FSP_FILE_SYSTEM* filesystem,
    PWSTR file_name,
    UINT32 create_options,
    UINT32 granted_access,
    PVOID* context,
    FSP_FSCTL_FILE_INFO* info);
NTSTATUS HostOverwrite(
    FSP_FILE_SYSTEM* filesystem,
    PVOID context,
    UINT32 file_attributes,
    BOOLEAN replace_file_attributes,
    UINT64 allocation_size,
    FSP_FSCTL_FILE_INFO* info);
VOID HostCleanup(FSP_FILE_SYSTEM* filesystem, PVOID context, PWSTR file_name, ULONG flags);
VOID HostClose(FSP_FILE_SYSTEM* filesystem, PVOID context);
NTSTATUS HostRead(FSP_FILE_SYSTEM* filesystem, PVOID context, PVOID buffer, UINT64 offset, ULONG length, PULONG transferred);
NTSTATUS HostWrite(
    FSP_FILE_SYSTEM* filesystem,
    PVOID context,
    PVOID buffer,
    UINT64 offset,
    ULONG length,
    BOOLEAN write_to_end,
    BOOLEAN constrained,
    PULONG transferred,
    FSP_FSCTL_FILE_INFO* info);
NTSTATUS HostFlush(FSP_FILE_SYSTEM* filesystem, PVOID context, FSP_FSCTL_FILE_INFO* info);
NTSTATUS HostGetFileInfo(FSP_FILE_SYSTEM* filesystem, PVOID context, FSP_FSCTL_FILE_INFO* info);
NTSTATUS HostSetBasicInfo(
    FSP_FILE_SYSTEM* filesystem,
    PVOID context,
    UINT32 file_attributes,
    UINT64 creation_time,
    UINT64 last_access_time,
    UINT64 last_write_time,
    UINT64 change_time,
    FSP_FSCTL_FILE_INFO* info);
NTSTATUS HostSetFileSize(FSP_FILE_SYSTEM* filesystem, PVOID context, UINT64 new_size, BOOLEAN allocation, FSP_FSCTL_FILE_INFO* info);
NTSTATUS HostCanDelete(FSP_FILE_SYSTEM* filesystem, PVOID context, PWSTR file_name);
NTSTATUS HostRename(FSP_FILE_SYSTEM* filesystem, PVOID context, PWSTR file_name, PWSTR new_file_name, BOOLEAN replace);
NTSTATUS HostGetSecurity(FSP_FILE_SYSTEM* filesystem, PVOID context, PSECURITY_DESCRIPTOR descriptor, SIZE_T* size);
NTSTATUS HostSetSecurity(FSP_FILE_SYSTEM* filesystem, PVOID context, SECURITY_INFORMATION information, PSECURITY_DESCRIPTOR descriptor);
NTSTATUS HostReadDirectory(
    FSP_FILE_SYSTEM* filesystem,
    PVOID context,
    PWSTR pattern,
    PWSTR marker,
    PVOID buffer,
    ULONG length,
    PULONG transferred);
VOID HostDispatcherStopped(FSP_FILE_SYSTEM* filesystem, BOOLEAN normally);

void HostState::SyncNow() {
    if (stop.load() || catalog == nullptr) {
        return;
    }
    IsoSyncDiff diff;
    try {
        std::lock_guard<std::mutex> lock(mu);
        diff = catalog->SyncIsoRoots(config.iso_roots, config);
        ReplaceTreeUnlocked(catalog->LoadVirtualTree());
    } catch (const std::exception& error) {
        log.Error(error.what());
        return;
    }
    Publish(diff, 0, nullptr);
}

void HostState::Unmount() {
    stop.store(true);
    if (watcher) {
        watcher->Stop();
        watcher.reset();
    }
    if (initial_sync.joinable()) {
        initial_sync.join();
    }
    if (filesystem != nullptr) {
        FspFileSystemStopDispatcher(filesystem);
        FspFileSystemRemoveMountPoint(filesystem);
        FspFileSystemDelete(filesystem);
        filesystem = nullptr;
    }
    if (security != nullptr) {
        LocalFree(security);
        security = nullptr;
        security_size = 0;
    }
    {
        std::lock_guard<std::mutex> lock(iso_mu);
        iso_cache.clear();
    }
    catalog.reset();
    sidecars.reset();
}

void HostState::Mount(const ServiceConfig& incoming) {
    Unmount();
    stop.store(false);
    config = incoming;
    log.Open(config.data_dir + L"\\logs\\sacd-mmvfs.log");
    EnsureDirectory(config.data_dir);
    catalog = std::make_unique<CatalogStore>(config.data_dir + L"\\catalog.db");
    sidecars = std::make_unique<SidecarStore>(config.data_dir);
    {
        std::lock_guard<std::mutex> lock(mu);
        ReplaceTreeUnlocked(catalog->LoadVirtualTree());
    }
    // Owner and group are required. Generic rights such as GA are rejected by WinFsp.
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"O:BAG:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;WD)", SDDL_REVISION_1, &security, &security_size) == FALSE) {
        throw std::runtime_error("failed to build the volume security descriptor");
    }

    FSP_FSCTL_VOLUME_PARAMS params{};
    params.Version = sizeof(params);
    params.SectorSize = 4096;
    params.SectorsPerAllocationUnit = 1;
    params.MaxComponentLength = 255;
    params.VolumeCreationTime = config.volume_creation_time;
    params.VolumeSerialNumber = config.volume_serial;
    params.FileInfoTimeout = 1000;
    params.CaseSensitiveSearch = 0;
    params.CasePreservedNames = 1;
    params.UnicodeOnDisk = 1;
    params.PersistentAcls = 0;
    params.PostCleanupWhenModifiedOnly = 1;
    params.FlushAndPurgeOnCleanup = 1;
    params.UmFileContextIsUserContext2 = 1;
    wcscpy_s(params.FileSystemName, L"SACD");

    static FSP_FILE_SYSTEM_INTERFACE iface{};
    iface.GetVolumeInfo = &HostGetVolumeInfo;
    iface.SetVolumeLabel = &HostSetVolumeLabel;
    iface.GetSecurityByName = &HostGetSecurityByName;
    iface.Create = &HostCreate;
    iface.Open = &HostOpen;
    iface.Overwrite = &HostOverwrite;
    iface.Cleanup = &HostCleanup;
    iface.Close = &HostClose;
    iface.Read = &HostRead;
    iface.Write = &HostWrite;
    iface.Flush = &HostFlush;
    iface.GetFileInfo = &HostGetFileInfo;
    iface.SetBasicInfo = &HostSetBasicInfo;
    iface.SetFileSize = &HostSetFileSize;
    iface.CanDelete = &HostCanDelete;
    iface.Rename = &HostRename;
    iface.GetSecurity = &HostGetSecurity;
    iface.SetSecurity = &HostSetSecurity;
    iface.ReadDirectory = &HostReadDirectory;
    iface.DispatcherStopped = &HostDispatcherStopped;

    static const std::wstring device = WinFspDiskDevice();
    NTSTATUS status = FspFileSystemCreate(const_cast<wchar_t*>(device.c_str()), &params, &iface, &filesystem);
    if (status != STATUS_SUCCESS || filesystem == nullptr) {
        throw std::runtime_error("FspFileSystemCreate failed");
    }
    filesystem->UserContext = this;
    status = FspFileSystemSetMountPoint(
        filesystem, config.mount_point.empty() ? nullptr : config.mount_point.data());
    if (status != STATUS_SUCCESS) {
        FspFileSystemDelete(filesystem);
        filesystem = nullptr;
        throw std::runtime_error("FspFileSystemSetMountPoint failed");
    }
    status = FspFileSystemStartDispatcher(filesystem, 0);
    if (status != STATUS_SUCCESS) {
        FspFileSystemRemoveMountPoint(filesystem);
        FspFileSystemDelete(filesystem);
        filesystem = nullptr;
        throw std::runtime_error("FspFileSystemStartDispatcher failed");
    }

    std::vector<std::wstring> local_roots;
    std::vector<std::wstring> unc_roots;
    for (const std::wstring& iso_root : config.iso_roots) {
        const ClassifiedPath classified = ClassifyIsoRoot(iso_root);
        if (classified.kind == IsoRootKind::Unc) {
            unc_roots.push_back(classified.normalized);
        } else if (classified.kind == IsoRootKind::Local) {
            local_roots.push_back(classified.normalized);
        }
    }
    watcher = std::make_unique<IsoWatcher>(std::move(local_roots), std::move(unc_roots), config.smb_poll_interval_sec, [this] { SyncNow(); });
    watcher->Start();
    initial_sync = std::thread([this] { SyncNow(); });
    log.Info("mounted SACD virtual volume");
}

HostState* StateOf(FSP_FILE_SYSTEM* filesystem) {
    return static_cast<HostState*>(filesystem->UserContext);
}

long Guard(FSP_FILE_SYSTEM* filesystem, const auto& function) {
    try {
        return function(*StateOf(filesystem));
    } catch (const std::exception& error) {
        if (filesystem != nullptr && filesystem->UserContext != nullptr) {
            StateOf(filesystem)->log.Error(error.what());
        }
        return kNtUnexpectedIoError;
    } catch (...) {
        return kNtUnexpectedIoError;
    }
}

void SetNormalizedName(FSP_FSCTL_FILE_INFO* info, const std::wstring& path) {
    FSP_FSCTL_OPEN_FILE_INFO* open = FspFileSystemGetOpenFileInfo(info);
    if (open->NormalizedName == nullptr || open->NormalizedNameSize < path.size() * sizeof(wchar_t)) {
        return;
    }
    std::memcpy(open->NormalizedName, path.data(), path.size() * sizeof(wchar_t));
    open->NormalizedNameSize = static_cast<UINT16>(path.size() * sizeof(wchar_t));
}

NTSTATUS HostGetVolumeInfo(FSP_FILE_SYSTEM* filesystem, FSP_FSCTL_VOLUME_INFO* volume) {
    return Guard(filesystem, [&](HostState& state) {
        std::uint64_t used = 0;
        {
            std::lock_guard<std::mutex> lock(state.mu);
            for (const auto& entry : state.by_path) {
                if (entry.second->kind == NodeKind::Track) {
                    used += TrackBytes(*entry.second);
                }
            }
        }
        std::memset(volume, 0, sizeof(*volume));
        volume->TotalSize = used + kFreeBytes;
        volume->FreeSize = kFreeBytes;
        const wchar_t label[] = L"SACD";
        volume->VolumeLabelLength = static_cast<UINT16>((sizeof(label) / sizeof(wchar_t) - 1) * sizeof(wchar_t));
        std::memcpy(volume->VolumeLabel, label, volume->VolumeLabelLength);
        return kNtSuccess;
    });
}

NTSTATUS HostSetVolumeLabel(FSP_FILE_SYSTEM*, PWSTR, FSP_FSCTL_VOLUME_INFO*) {
    return kNtAccessDenied;
}

bool StoredArtworkExists(HostState& state, const std::wstring& path) {
    std::wstring parent_path;
    std::wstring name;
    if (!SplitPath(path, parent_path, name) || !SidecarStore::IsWhitelistedArtwork(name) || state.sidecars == nullptr) {
        return false;
    }
    std::shared_ptr<FsNode> parent;
    {
        std::lock_guard<std::mutex> lock(state.mu);
        parent = state.FindUnlocked(parent_path);
    }
    if (!parent || !parent->content_dir) {
        return false;
    }
    std::wstring real_path;
    try {
        real_path = state.sidecars->ArtworkDirectory(parent->prefix, parent->area) + L"\\" + name;
    } catch (const std::exception&) {
        return false;
    }
    const DWORD attributes = GetFileAttributesW(real_path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

NTSTATUS HostGetSecurityByName(
    FSP_FILE_SYSTEM* filesystem,
    PWSTR file_name,
    PUINT32 attributes,
    PSECURITY_DESCRIPTOR descriptor,
    SIZE_T* descriptor_size) {
    return Guard(filesystem, [&](HostState& state) {
        const std::wstring path = NormalizePath(file_name);
        std::shared_ptr<FsNode> node;
        {
            std::lock_guard<std::mutex> lock(state.mu);
            node = state.FindUnlocked(path);
        }
        if (!node && StoredArtworkExists(state, path)) {
            if (attributes != nullptr) {
                *attributes = FILE_ATTRIBUTE_ARCHIVE;
            }
            return state.CopySecurity(descriptor, descriptor_size);
        }
        if (!node) {
            std::wstring parent;
            std::wstring name;
            if (!SplitPath(path, parent, name)) {
                return kNtObjectNameNotFound;
            }
            std::shared_ptr<FsNode> parent_node;
            {
                std::lock_guard<std::mutex> lock(state.mu);
                parent_node = state.FindUnlocked(parent);
            }
            if (!parent_node) {
                return kNtObjectPathNotFound;
            }
            return kNtObjectNameNotFound;
        }
        if (attributes != nullptr) {
            *attributes = node->kind == NodeKind::Directory ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_ARCHIVE;
        }
        return state.CopySecurity(descriptor, descriptor_size);
    });
}

std::shared_ptr<FsNode> MakeArtworkNode(const FsNode& parent, const std::wstring& name, const std::wstring& path, const std::wstring& real_path) {
    auto node = std::make_shared<FsNode>();
    node->kind = NodeKind::Artwork;
    node->name = name;
    node->path = path;
    node->prefix = parent.prefix;
    node->area = parent.area;
    node->artwork_path = real_path;
    node->index = parent.index + 1;
    return node;
}

NTSTATUS HostCreate(
    FSP_FILE_SYSTEM* filesystem,
    PWSTR file_name,
    UINT32 create_options,
    UINT32,
    UINT32,
    PSECURITY_DESCRIPTOR,
    UINT64,
    PVOID* context,
    FSP_FSCTL_FILE_INFO* info) {
    return Guard(filesystem, [&](HostState& state) {
        if ((create_options & FILE_DIRECTORY_FILE) != 0) {
            return kNtAccessDenied;
        }
        const std::wstring path = NormalizePath(file_name);
        std::wstring parent_path;
        std::wstring name;
        if (!SplitPath(path, parent_path, name) || !SidecarStore::IsWhitelistedArtwork(name)) {
            return kNtAccessDenied;
        }
        std::shared_ptr<FsNode> parent;
        {
            std::lock_guard<std::mutex> lock(state.mu);
            if (state.FindUnlocked(path)) {
                return kNtObjectNameCollision;
            }
            parent = state.FindUnlocked(parent_path);
        }
        if (!parent || !parent->content_dir) {
            return kNtAccessDenied;
        }
        const std::wstring directory = state.sidecars->ArtworkDirectory(parent->prefix, parent->area);
        EnsureDirectory(directory);
        const std::wstring real_path = directory + L"\\" + name;
        const HANDLE artwork = CreateFileW(
            real_path.c_str(),
            GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr,
            CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (artwork == INVALID_HANDLE_VALUE) {
            return GetLastError() == ERROR_FILE_EXISTS ? kNtObjectNameCollision : WinStatus(GetLastError());
        }
        auto handle = std::make_unique<OpenHandle>();
        handle->node = MakeArtworkNode(*parent, name, path, real_path);
        handle->artwork = artwork;
        state.FillFileInfo(*handle->node, handle.get(), info);
        SetNormalizedName(info, path);
        *context = handle.release();
        return kNtSuccess;
    });
}

NTSTATUS HostOpen(
    FSP_FILE_SYSTEM* filesystem,
    PWSTR file_name,
    UINT32,
    UINT32,
    PVOID* context,
    FSP_FSCTL_FILE_INFO* info) {
    return Guard(filesystem, [&](HostState& state) {
        const std::wstring path = NormalizePath(file_name);
        std::shared_ptr<FsNode> node;
        {
            std::lock_guard<std::mutex> lock(state.mu);
            node = state.FindUnlocked(path);
        }
        auto handle = std::make_unique<OpenHandle>();
        if (!node) {
            std::wstring parent_path;
            std::wstring name;
            if (!SplitPath(path, parent_path, name) || !SidecarStore::IsWhitelistedArtwork(name)) {
                return kNtObjectNameNotFound;
            }
            std::shared_ptr<FsNode> parent;
            {
                std::lock_guard<std::mutex> lock(state.mu);
                parent = state.FindUnlocked(parent_path);
            }
            if (!parent) {
                return kNtObjectPathNotFound;
            }
            if (!parent->content_dir) {
                return kNtObjectNameNotFound;
            }
            const std::wstring real_path = state.sidecars->ArtworkDirectory(parent->prefix, parent->area) + L"\\" + name;
            const HANDLE artwork = CreateFileW(
                real_path.c_str(),
                GENERIC_READ | GENERIC_WRITE,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                nullptr,
                OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL,
                nullptr);
            if (artwork == INVALID_HANDLE_VALUE) {
                return GetLastError() == ERROR_FILE_NOT_FOUND ? kNtObjectNameNotFound : WinStatus(GetLastError());
            }
            handle->node = MakeArtworkNode(*parent, name, path, real_path);
            handle->artwork = artwork;
        } else {
            handle->node = std::move(node);
        }
        state.FillFileInfo(*handle->node, handle.get(), info);
        SetNormalizedName(info, handle->node->path);
        *context = handle.release();
        return kNtSuccess;
    });
}

NTSTATUS HostOverwrite(FSP_FILE_SYSTEM* filesystem, PVOID context, UINT32, BOOLEAN, UINT64, FSP_FSCTL_FILE_INFO* info) {
    return Guard(filesystem, [&](HostState& state) {
        auto* handle = static_cast<OpenHandle*>(context);
        if (handle->node->kind != NodeKind::Artwork || handle->artwork == INVALID_HANDLE_VALUE) {
            return kNtAccessDenied;
        }
        LARGE_INTEGER zero{};
        if (SetFilePointerEx(handle->artwork, zero, nullptr, FILE_BEGIN) == FALSE || SetEndOfFile(handle->artwork) == FALSE) {
            return WinStatus(GetLastError());
        }
        state.FillFileInfo(*handle->node, handle, info);
        return kNtSuccess;
    });
}

VOID HostCleanup(FSP_FILE_SYSTEM* filesystem, PVOID context, PWSTR, ULONG flags) {
    auto* handle = static_cast<OpenHandle*>(context);
    if (handle == nullptr) {
        return;
    }
    try {
        if ((flags & FspCleanupDelete) != 0 && handle->node->kind == NodeKind::Artwork) {
            if (handle->artwork != INVALID_HANDLE_VALUE) {
                CloseHandle(handle->artwork);
                handle->artwork = INVALID_HANDLE_VALUE;
            }
            DeleteFileW(handle->node->artwork_path.c_str());
        }
        if (handle->session && handle->session->dirty()) {
            StateOf(filesystem)->CommitTag(*handle, nullptr);
        }
    } catch (const std::exception& error) {
        const std::wstring path = handle->node ? handle->node->path : std::wstring();
        StateOf(filesystem)->log.Error(FormatTagCommitFailure(path, error.what()));
    } catch (...) {
        const std::wstring path = handle->node ? handle->node->path : std::wstring();
        StateOf(filesystem)->log.Error(FormatTagCommitFailure(path, "unknown tag commit failure"));
    }
}

VOID HostClose(FSP_FILE_SYSTEM*, PVOID context) {
    delete static_cast<OpenHandle*>(context);
}

NTSTATUS HostRead(FSP_FILE_SYSTEM* filesystem, PVOID context, PVOID buffer, UINT64 offset, ULONG length, PULONG transferred) {
    return Guard(filesystem, [&](HostState& state) {
        auto* handle = static_cast<OpenHandle*>(context);
        std::lock_guard<std::mutex> io(handle->io);
        const auto log_read_failure = [&](std::string_view error) {
            const std::wstring path = handle->node ? handle->node->path : std::wstring();
            const std::string line = handle->read_failure.Record(path, offset, length, error);
            if (!line.empty()) {
                state.log.Error(line);
            }
        };
        try {
        *transferred = 0;
        if (handle->node->kind == NodeKind::Directory) {
            return kNtFileIsADirectory;
        }
        if (handle->node->kind == NodeKind::Artwork) {
            LARGE_INTEGER position{};
            position.QuadPart = static_cast<LONGLONG>(offset);
            if (SetFilePointerEx(handle->artwork, position, nullptr, FILE_BEGIN) == FALSE) {
                return WinStatus(GetLastError());
            }
            DWORD got = 0;
            if (ReadFile(handle->artwork, buffer, length, &got, nullptr) == FALSE) {
                if (GetLastError() == ERROR_HANDLE_EOF) {
                    return kNtSuccess;
                }
                return WinStatus(GetLastError());
            }
            *transferred = got;
            return kNtSuccess;
        }
        std::vector<std::uint8_t> header;
        std::vector<std::uint8_t> id3;
        std::uint64_t audio_bytes = 0;
        std::uint64_t file_size = 0;
        if (handle->session) {
            header = handle->session->Header();
            id3 = handle->session->StagedId3();
            audio_bytes = handle->session->AudioBytes();
            file_size = handle->session->FileSize();
        } else {
            std::lock_guard<std::mutex> lock(state.mu);
            audio_bytes = handle->node->audio_bytes;
            id3 = handle->node->active_id3;
            header = BuildDsfHeader(handle->node->channel_count, handle->node->frame_count, audio_bytes, id3.size());
            file_size = kDsfFileHeaderBytes + audio_bytes + id3.size();
        }
        auto* out = static_cast<std::uint8_t*>(buffer);
        ULONG filled = 0;
        while (filled < length) {
            const std::uint64_t position = offset + filled;
            if (position >= file_size) {
                break;
            }
            ULONG chunk = length - filled;
            const std::uint64_t remain = file_size - position;
            if (static_cast<std::uint64_t>(chunk) > remain) {
                chunk = static_cast<ULONG>(remain);
            }
            if (position < kDsfFileHeaderBytes) {
                const ULONG header_left = static_cast<ULONG>(kDsfFileHeaderBytes - position);
                const ULONG count = chunk < header_left ? chunk : header_left;
                std::memcpy(out + filled, header.data() + static_cast<std::size_t>(position), count);
                filled += count;
            } else if (position < kDsfFileHeaderBytes + audio_bytes) {
                state.EnsureStream(*handle);
                const std::uint64_t audio_left = kDsfFileHeaderBytes + audio_bytes - position;
                const ULONG count = static_cast<std::uint64_t>(chunk) < audio_left ? chunk : static_cast<ULONG>(audio_left);
                const std::size_t got = handle->stream->Read(position, std::span<std::uint8_t>(out + filled, count));
                if (got != count) {
                    log_read_failure("short read");
                    return kNtUnexpectedIoError;
                }
                filled += count;
            } else {
                const std::uint64_t id3_offset = position - kDsfFileHeaderBytes - audio_bytes;
                const ULONG count = chunk;
                std::memcpy(out + filled, id3.data() + static_cast<std::size_t>(id3_offset), count);
                filled += count;
            }
        }
        *transferred = filled;
        return kNtSuccess;
        } catch (const std::exception& error) {
            log_read_failure(error.what());
            return kNtUnexpectedIoError;
        } catch (...) {
            log_read_failure("unknown read failure");
            return kNtUnexpectedIoError;
        }
    });
}

NTSTATUS HostWrite(
    FSP_FILE_SYSTEM* filesystem,
    PVOID context,
    PVOID buffer,
    UINT64 offset,
    ULONG length,
    BOOLEAN write_to_end,
    BOOLEAN constrained,
    PULONG transferred,
    FSP_FSCTL_FILE_INFO* info) {
    return Guard(filesystem, [&](HostState& state) {
        auto* handle = static_cast<OpenHandle*>(context);
        std::lock_guard<std::mutex> io(handle->io);
        *transferred = 0;
        if (handle->node->kind == NodeKind::Directory) {
            return kNtFileIsADirectory;
        }
        if (handle->node->kind == NodeKind::Artwork) {
            if (write_to_end) {
                LARGE_INTEGER size{};
                if (GetFileSizeEx(handle->artwork, &size) == FALSE) {
                    return WinStatus(GetLastError());
                }
                offset = static_cast<UINT64>(size.QuadPart);
            }
            LARGE_INTEGER position{};
            position.QuadPart = static_cast<LONGLONG>(offset);
            if (SetFilePointerEx(handle->artwork, position, nullptr, FILE_BEGIN) == FALSE) {
                return WinStatus(GetLastError());
            }
            DWORD got = 0;
            if (WriteFile(handle->artwork, buffer, length, &got, nullptr) == FALSE) {
                return WinStatus(GetLastError());
            }
            *transferred = got;
            state.FillFileInfo(*handle->node, handle, info);
            return kNtSuccess;
        }
        TagWriteSession& session = state.SessionOf(*handle);
        if (write_to_end) {
            offset = session.FileSize();
        }
        if (constrained) {
            const std::uint64_t file_size = session.FileSize();
            if (offset >= file_size) {
                state.FillFileInfo(*handle->node, handle, info);
                return kNtSuccess;
            }
            if (offset + length > file_size) {
                length = static_cast<ULONG>(file_size - offset);
            }
        }
        std::uint32_t written = 0;
        const long status = session.Write(
            offset, std::span<const std::uint8_t>(static_cast<const std::uint8_t*>(buffer), length), &written);
        if (status != kNtSuccess) {
            return status;
        }
        *transferred = written;
        state.FillFileInfo(*handle->node, handle, info);
        return kNtSuccess;
    });
}

NTSTATUS HostFlush(FSP_FILE_SYSTEM* filesystem, PVOID context, FSP_FSCTL_FILE_INFO* info) {
    if (context == nullptr) {
        return kNtSuccess;
    }
    return Guard(filesystem, [&](HostState& state) {
        auto* handle = static_cast<OpenHandle*>(context);
        if (handle->node->kind == NodeKind::Artwork) {
            FlushFileBuffers(handle->artwork);
            state.FillFileInfo(*handle->node, handle, info);
            return kNtSuccess;
        }
        if (handle->node->kind == NodeKind::Track && handle->session && handle->session->dirty()) {
            return state.CommitTag(*handle, info);
        }
        state.FillFileInfo(*handle->node, handle, info);
        return kNtSuccess;
    });
}

NTSTATUS HostGetFileInfo(FSP_FILE_SYSTEM* filesystem, PVOID context, FSP_FSCTL_FILE_INFO* info) {
    return Guard(filesystem, [&](HostState& state) {
        auto* handle = static_cast<OpenHandle*>(context);
        std::lock_guard<std::mutex> lock(state.mu);
        state.FillFileInfo(*handle->node, handle, info);
        return kNtSuccess;
    });
}

NTSTATUS HostSetBasicInfo(
    FSP_FILE_SYSTEM* filesystem,
    PVOID context,
    UINT32,
    UINT64,
    UINT64,
    UINT64 last_write,
    UINT64,
    FSP_FSCTL_FILE_INFO* info) {
    return Guard(filesystem, [&](HostState& state) {
        auto* handle = static_cast<OpenHandle*>(context);
        if (handle->node->kind == NodeKind::Track && last_write != 0) {
            state.SessionOf(*handle).NoteLastWriteTime(last_write);
        } else if (handle->node->kind == NodeKind::Artwork && last_write != 0 && handle->artwork != INVALID_HANDLE_VALUE) {
            FILETIME stamp{};
            stamp.dwLowDateTime = static_cast<DWORD>(last_write);
            stamp.dwHighDateTime = static_cast<DWORD>(last_write >> 32);
            SetFileTime(handle->artwork, nullptr, nullptr, &stamp);
        }
        state.FillFileInfo(*handle->node, handle, info);
        return kNtSuccess;
    });
}

NTSTATUS HostSetFileSize(FSP_FILE_SYSTEM* filesystem, PVOID context, UINT64 new_size, BOOLEAN allocation, FSP_FSCTL_FILE_INFO* info) {
    return Guard(filesystem, [&](HostState& state) {
        auto* handle = static_cast<OpenHandle*>(context);
        if (handle->node->kind == NodeKind::Directory) {
            return kNtFileIsADirectory;
        }
        if (handle->node->kind == NodeKind::Artwork) {
            LARGE_INTEGER current{};
            if (GetFileSizeEx(handle->artwork, &current) == FALSE) {
                return WinStatus(GetLastError());
            }
            if (allocation && static_cast<std::uint64_t>(current.QuadPart) <= new_size) {
                state.FillFileInfo(*handle->node, handle, info);
                return kNtSuccess;
            }
            LARGE_INTEGER next{};
            next.QuadPart = static_cast<LONGLONG>(new_size);
            if (SetFilePointerEx(handle->artwork, next, nullptr, FILE_BEGIN) == FALSE || SetEndOfFile(handle->artwork) == FALSE) {
                return WinStatus(GetLastError());
            }
            state.FillFileInfo(*handle->node, handle, info);
            return kNtSuccess;
        }
        const long status = state.SessionOf(*handle).SetEndOfFile(new_size, allocation != FALSE);
        if (status != kNtSuccess) {
            return status;
        }
        state.FillFileInfo(*handle->node, handle, info);
        return kNtSuccess;
    });
}

NTSTATUS HostCanDelete(FSP_FILE_SYSTEM* filesystem, PVOID context, PWSTR) {
    return Guard(filesystem, [&](HostState&) {
        auto* handle = static_cast<OpenHandle*>(context);
        return handle->node->kind == NodeKind::Artwork ? kNtSuccess : kNtAccessDenied;
    });
}

NTSTATUS HostRename(FSP_FILE_SYSTEM* filesystem, PVOID context, PWSTR, PWSTR new_file_name, BOOLEAN replace) {
    return Guard(filesystem, [&](HostState& state) {
        auto* handle = static_cast<OpenHandle*>(context);
        if (handle->node->kind != NodeKind::Artwork) {
            return kNtAccessDenied;
        }
        const std::wstring path = NormalizePath(new_file_name);
        std::wstring parent_path;
        std::wstring name;
        if (!SplitPath(path, parent_path, name) || !SidecarStore::IsWhitelistedArtwork(name)) {
            return kNtAccessDenied;
        }
        std::wstring current_parent;
        std::wstring current_name;
        if (!SplitPath(handle->node->path, current_parent, current_name) || LowerCopy(current_parent) != LowerCopy(parent_path)) {
            return kNtAccessDenied;
        }
        const std::wstring directory = state.sidecars->ArtworkDirectory(handle->node->prefix, handle->node->area);
        const std::wstring destination = directory + L"\\" + name;
        const DWORD flags = replace ? MOVEFILE_REPLACE_EXISTING : 0;
        if (MoveFileExW(handle->node->artwork_path.c_str(), destination.c_str(), flags) == FALSE) {
            return GetLastError() == ERROR_ALREADY_EXISTS ? kNtObjectNameCollision : WinStatus(GetLastError());
        }
        handle->node->name = name;
        handle->node->path = path;
        handle->node->artwork_path = destination;
        return kNtSuccess;
    });
}

NTSTATUS HostGetSecurity(FSP_FILE_SYSTEM* filesystem, PVOID, PSECURITY_DESCRIPTOR descriptor, SIZE_T* size) {
    return Guard(filesystem, [&](HostState& state) { return state.CopySecurity(descriptor, size); });
}

NTSTATUS HostSetSecurity(FSP_FILE_SYSTEM*, PVOID, SECURITY_INFORMATION, PSECURITY_DESCRIPTOR) {
    return kNtInvalidDeviceRequest;
}

NTSTATUS HostReadDirectory(
    FSP_FILE_SYSTEM* filesystem,
    PVOID context,
    PWSTR,
    PWSTR marker,
    PVOID buffer,
    ULONG length,
    PULONG transferred) {
    return Guard(filesystem, [&](HostState& state) {
        auto* handle = static_cast<OpenHandle*>(context);
        if (handle->node->kind != NodeKind::Directory) {
            return kNtNotADirectory;
        }
        NTSTATUS result = STATUS_SUCCESS;
        if (FspFileSystemAcquireDirectoryBuffer(&handle->dir_buffer, marker == nullptr, &result)) {
            std::vector<std::shared_ptr<FsNode>> children;
            std::wstring artwork_dir;
            {
                std::lock_guard<std::mutex> lock(state.mu);
                const std::shared_ptr<FsNode> live = state.FindUnlocked(handle->node->path);
                const FsNode* directory = live ? live.get() : handle->node.get();
                children = directory->children;
                if (directory->content_dir) {
                    artwork_dir = state.sidecars->ArtworkDirectory(directory->prefix, directory->area);
                }
            }
            if (!artwork_dir.empty()) {
                WIN32_FIND_DATAW found{};
                const HANDLE search = FindFirstFileW((artwork_dir + L"\\*").c_str(), &found);
                if (search != INVALID_HANDLE_VALUE) {
                    do {
                        if (std::wcscmp(found.cFileName, L".") == 0 || std::wcscmp(found.cFileName, L"..") == 0) {
                            continue;
                        }
                        if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                            continue;
                        }
                        if (!SidecarStore::IsWhitelistedArtwork(found.cFileName)) {
                            continue;
                        }
                        bool exists = false;
                        for (const std::shared_ptr<FsNode>& child : children) {
                            if (_wcsicmp(child->name.c_str(), found.cFileName) == 0) {
                                exists = true;
                                break;
                            }
                        }
                        if (exists) {
                            continue;
                        }
                        auto image = std::make_shared<FsNode>();
                        image->kind = NodeKind::Artwork;
                        image->name = found.cFileName;
                        image->path = handle->node->path == L"\\" ? L"\\" + image->name : handle->node->path + L"\\" + image->name;
                        image->artwork_path = artwork_dir + L"\\" + image->name;
                        const HANDLE file = CreateFileW(
                            image->artwork_path.c_str(),
                            GENERIC_READ,
                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr,
                            OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL,
                            nullptr);
                        if (file != INVALID_HANDLE_VALUE) {
                            LARGE_INTEGER size{};
                            GetFileSizeEx(file, &size);
                            FILETIME write{};
                            GetFileTime(file, nullptr, nullptr, &write);
                            CloseHandle(file);
                            image->audio_bytes = static_cast<std::uint64_t>(size.QuadPart);
                            image->sidecar_mtime = (static_cast<std::uint64_t>(write.dwHighDateTime) << 32) | write.dwLowDateTime;
                        }
                        children.push_back(std::move(image));
                    } while (FindNextFileW(search, &found) != FALSE);
                    FindClose(search);
                }
            }
            std::sort(children.begin(), children.end(), [](const std::shared_ptr<FsNode>& left, const std::shared_ptr<FsNode>& right) {
                return _wcsicmp(left->name.c_str(), right->name.c_str()) < 0;
            });
            for (const std::shared_ptr<FsNode>& child : children) {
                alignas(FSP_FSCTL_DIR_INFO) unsigned char raw[sizeof(FSP_FSCTL_DIR_INFO) + 260 * sizeof(wchar_t)] = {};
                auto* dir = reinterpret_cast<FSP_FSCTL_DIR_INFO*>(raw);
                FSP_FSCTL_FILE_INFO file_info{};
                if (child->kind == NodeKind::Artwork && child->artwork_path.size() > 0 && child->audio_bytes > 0) {
                    file_info.FileAttributes = FILE_ATTRIBUTE_ARCHIVE;
                    file_info.FileSize = child->audio_bytes;
                    file_info.AllocationSize = AllocationOf(file_info.FileSize);
                    file_info.CreationTime = state.config.volume_creation_time;
                    file_info.LastWriteTime = child->sidecar_mtime == 0 ? state.config.volume_creation_time : child->sidecar_mtime;
                    file_info.LastAccessTime = file_info.LastWriteTime;
                    file_info.ChangeTime = file_info.LastWriteTime;
                } else {
                    std::lock_guard<std::mutex> lock(state.mu);
                    state.FillFileInfo(*child, nullptr, &file_info);
                }
                const std::size_t name_bytes = child->name.size() * sizeof(wchar_t);
                dir->Size = static_cast<UINT16>(sizeof(FSP_FSCTL_DIR_INFO) + name_bytes);
                dir->FileInfo = file_info;
                std::memcpy(dir->FileNameBuf, child->name.data(), name_bytes);
                if (FspFileSystemFillDirectoryBuffer(&handle->dir_buffer, dir, &result) == FALSE) {
                    break;
                }
            }
            FspFileSystemReleaseDirectoryBuffer(&handle->dir_buffer);
        }
        if (result != STATUS_SUCCESS) {
            return static_cast<long>(result);
        }
        FspFileSystemReadDirectoryBuffer(&handle->dir_buffer, marker, buffer, length, transferred);
        return kNtSuccess;
    });
}

VOID HostDispatcherStopped(FSP_FILE_SYSTEM* filesystem, BOOLEAN normally) {
    FspFileSystemStopServiceIfNecessary(filesystem, normally);
}

// Trampoline declarations used by HostState::Mount before their definitions.
// The real functions are defined above; this comment keeps the call graph local.

}  // namespace sacdmmvfs

namespace sacdmmvfs {

WinFspHost::WinFspHost() : state_(std::make_unique<HostState>()) {}

WinFspHost::~WinFspHost() = default;

void WinFspHost::Mount(const ServiceConfig& config) {
    state_->Mount(config);
}

void WinFspHost::Unmount() {
    if (state_) {
        state_->Unmount();
    }
}

}  // namespace sacdmmvfs
