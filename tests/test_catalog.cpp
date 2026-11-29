#include "catalog/catalog_store.hpp"
#include "core/iso_file.hpp"
#include "core/scarlet_book_parser.hpp"
#include "core/virtual_dsf_stream.hpp"

#include <catch2/catch_test_macros.hpp>

#include <windows.h>

#include <chrono>
#include <cstring>
#include <string>
#include <vector>

namespace {

std::wstring MakeTempDir(const wchar_t* name) {
    wchar_t temp[MAX_PATH] = {};
    REQUIRE(GetTempPathW(MAX_PATH, temp) != 0);
    const std::wstring dir = std::wstring(temp) + name + std::to_wstring(GetCurrentProcessId());
    if (CreateDirectoryW(dir.c_str(), nullptr) == FALSE) {
        REQUIRE(GetLastError() == ERROR_ALREADY_EXISTS);
    }
    return dir;
}

void RemoveTree(const std::wstring& directory) {
    WIN32_FIND_DATAW data{};
    const HANDLE find = FindFirstFileW((directory + L"\\*").c_str(), &data);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (std::wcscmp(data.cFileName, L".") == 0 || std::wcscmp(data.cFileName, L"..") == 0) {
                continue;
            }
            const std::wstring child = directory + L"\\" + data.cFileName;
            if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                RemoveTree(child);
            } else {
                DeleteFileW(child.c_str());
            }
        } while (FindNextFileW(find, &data) != FALSE);
        FindClose(find);
    }
    RemoveDirectoryW(directory.c_str());
}

struct TempDir {
    std::wstring path;
    ~TempDir() { RemoveTree(path); }
};

void Place(std::vector<std::uint8_t>& image, std::uint64_t offset, const void* data, std::size_t size) {
    if (image.size() < offset + size) {
        image.resize(static_cast<std::size_t>(offset + size));
    }
    std::memcpy(image.data() + static_cast<std::size_t>(offset), data, size);
}

void Put8(std::vector<std::uint8_t>& image, std::uint64_t offset, std::uint8_t value) {
    Place(image, offset, &value, 1);
}

void PutBe16(std::vector<std::uint8_t>& image, std::uint64_t offset, std::uint16_t value) {
    const std::uint8_t bytes[2] = {static_cast<std::uint8_t>(value >> 8), static_cast<std::uint8_t>(value)};
    Place(image, offset, bytes, 2);
}

void PutBe32(std::vector<std::uint8_t>& image, std::uint64_t offset, std::uint32_t value) {
    const std::uint8_t bytes[4] = {
        static_cast<std::uint8_t>(value >> 24),
        static_cast<std::uint8_t>(value >> 16),
        static_cast<std::uint8_t>(value >> 8),
        static_cast<std::uint8_t>(value),
    };
    Place(image, offset, bytes, 4);
}

void WriteFileBytes(const std::wstring& path, const std::vector<std::uint8_t>& bytes) {
    HANDLE handle = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(handle != INVALID_HANDLE_VALUE);
    DWORD written = 0;
    REQUIRE(WriteFile(handle, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) != FALSE);
    REQUIRE(written == bytes.size());
    CloseHandle(handle);
}

std::vector<std::uint8_t> StereoIso() {
    std::vector<std::uint8_t> image(524u * 2048u);
    const std::uint64_t master = 510ull * 2048u;
    Place(image, master, "SACDMTOC", 8);
    PutBe16(image, master + 0x010, 1);
    PutBe16(image, master + 0x012, 1);
    PutBe32(image, master + 0x040, 520);
    PutBe16(image, master + 0x054, 4);
    PutBe16(image, master + 0x078, 2020);
    Put8(image, master + 0x080, 1);
    Place(image, master + 0x088, "en", 2);
    Put8(image, master + 0x08A, 2);

    const std::uint64_t text = 511ull * 2048u;
    Place(image, text, "SACDText", 8);
    PutBe16(image, text + 0x010, 0x030);
    Place(image, text + 0x030, "Sync Album", 11);

    const std::uint64_t area = 520ull * 2048u;
    Place(image, area, "TWOCHTOC", 8);
    PutBe16(image, area + 0x00A, 4);
    Put8(image, area + 0x014, 0x04);
    Put8(image, area + 0x015, 2);
    Put8(image, area + 0x020, 2);
    Put8(image, area + 0x045, 1);
    PutBe32(image, area + 0x048, 1000);
    PutBe32(image, area + 0x04C, 1014);
    Place(image, area + 0x058, "en", 2);
    Put8(image, area + 0x05A, 2);

    const std::uint64_t trl1 = 521ull * 2048u;
    Place(image, trl1, "SACDTRL1", 8);
    PutBe32(image, trl1 + 0x008, 1000);
    PutBe32(image, trl1 + 0x404, 14);

    const std::uint64_t trl2 = 522ull * 2048u;
    Place(image, trl2, "SACDTRL2", 8);
    Put8(image, trl2 + 0x406, 1);

    const std::uint64_t titles = 523ull * 2048u;
    Place(image, titles, "SACDTTxt", 8);
    PutBe16(image, titles + 8, 16);
    Put8(image, titles + 16, 1);
    Put8(image, titles + 20, 0x01);
    Put8(image, titles + 21, 0x20);
    Place(image, titles + 22, "Opening", 8);
    return image;
}

bool Contains(const std::vector<std::wstring>& paths, const std::wstring& needle) {
    for (const std::wstring& path : paths) {
        if (path == needle) {
            return true;
        }
    }
    return false;
}

sacdmmvfs::CatalogIso SampleIso(std::wstring path, std::wstring folder, std::wstring filename) {
    sacdmmvfs::CatalogIso iso;
    iso.source_path = std::move(path);
    iso.iso_sha256_prefix = "0123456789abcdef";
    iso.file_size = 100;
    iso.mtime_ft = 50;
    iso.album_folder_name = std::move(folder);
    sacdmmvfs::CatalogArea area;
    area.area_type = sacdmmvfs::AreaType::Stereo;
    area.channel_count = 2;
    area.frame_format = sacdmmvfs::FrameFormat::Dsd3In14;
    area.folder_name = L"Stereo";
    sacdmmvfs::CatalogTrack track;
    track.track_num = 1;
    track.filename = std::move(filename);
    track.frame_count = 1;
    track.audio_bytes = sacdmmvfs::DsfAudioBytes(1, 2);
    track.default_id3 = {1, 2, 3, 4};
    area.tracks.push_back(std::move(track));
    iso.areas.push_back(std::move(area));
    return iso;
}

}  // namespace

TEST_CASE("NTFS names drop illegal characters, device names, and trailing dots", "[catalog]") {
    CHECK(sacdmmvfs::SanitizeNtfsComponent(L"CON", L"Album") == L"CON_");
    CHECK(sacdmmvfs::SanitizeNtfsComponent(L"nul", L"Album") == L"nul_");
    CHECK(sacdmmvfs::SanitizeNtfsComponent(L"aux.", L"Album") == L"aux_");
    CHECK(sacdmmvfs::SanitizeNtfsComponent(L"COM1", L"Album") == L"COM1_");
    CHECK(sacdmmvfs::SanitizeNtfsComponent(L"LPT3.txt", L"Album") == L"LPT3_.txt");
    CHECK(sacdmmvfs::SanitizeNtfsComponent(L"Hello<>:\"/\\|?*World...", L"Album") == L"HelloWorld");
    CHECK(sacdmmvfs::SanitizeNtfsComponent(L"  ...  ", L"Album") == L"Album");
    CHECK(sacdmmvfs::SanitizeNtfsComponent(L"Album. ", L"Album") == L"Album");
}

TEST_CASE("duplicate album folders gain a stable hash suffix", "[catalog]") {
    TempDir temp{MakeTempDir(L"sacd-mmvfs-names-")};
    const std::wstring db = temp.path + L"\\catalog.db";
    {
        sacdmmvfs::CatalogStore store(db);
        store.ReplaceIso(SampleIso(L"C:\\A.iso", L"CON<>", L"01 - Hello<>:\"/\\|?*World....dsf"));
        store.ReplaceIso(SampleIso(L"C:\\B.iso", L"CON", L"01 - Opening.dsf"));
    }
    sacdmmvfs::CatalogStore store(db);
    const sacdmmvfs::VirtualTree tree = store.LoadVirtualTree();
    REQUIRE(tree.isos.size() == 2);
    const sacdmmvfs::CatalogIso* first = nullptr;
    const sacdmmvfs::CatalogIso* second = nullptr;
    for (const sacdmmvfs::CatalogIso& iso : tree.isos) {
        if (iso.source_path == L"C:\\A.iso") {
            first = &iso;
        }
        if (iso.source_path == L"C:\\B.iso") {
            second = &iso;
        }
    }
    REQUIRE(first != nullptr);
    REQUIRE(second != nullptr);
    CHECK(first->album_folder_name == L"CON_");
    CHECK(second->album_folder_name.rfind(L"CON_", 0) == 0);
    CHECK(second->album_folder_name.size() > std::wstring(L"CON_").size());
    REQUIRE(first->areas.size() == 1);
    CHECK(first->areas[0].tracks[0].filename == L"01 - HelloWorld.dsf");
}

TEST_CASE("catalog sync reparses only changed ISOs", "[catalog]") {
    TempDir temp{MakeTempDir(L"sacd-mmvfs-sync-")};
    const std::wstring iso_path = temp.path + L"\\album.iso";
    const auto image = StereoIso();
    WriteFileBytes(iso_path, image);

    sacdmmvfs::ServiceConfig config;
    config.area_mode = sacdmmvfs::AreaMode::Both;
    config.mch_album_suffix = "[5.1]";
    config.data_dir = temp.path;
    config.iso_roots = {temp.path};

    sacdmmvfs::CatalogStore store(temp.path + L"\\catalog.db");
    const sacdmmvfs::IsoSyncDiff added = store.SyncIsoRoots(config.iso_roots, config);
    const std::wstring track_path = L"\\Sync Album\\Stereo\\01 - Opening.dsf";
    CHECK(Contains(added.added, track_path));
    CHECK(added.updated.empty());
    CHECK(added.removed.empty());

    sacdmmvfs::VirtualTree tree = store.LoadVirtualTree();
    REQUIRE(tree.isos.size() == 1);
    CHECK(tree.isos[0].album_folder_name == L"Sync Album");
    REQUIRE(tree.isos[0].areas.size() == 1);
    CHECK(tree.isos[0].areas[0].folder_name == L"Stereo");
    REQUIRE(tree.isos[0].areas[0].tracks.size() == 1);
    CHECK(tree.isos[0].areas[0].tracks[0].frame_count == 1);
    CHECK(tree.isos[0].areas[0].tracks[0].audio_bytes == sacdmmvfs::DsfAudioBytes(1, 2));
    CHECK(tree.isos[0].areas[0].tracks[0].start_lsn == 1000);
    CHECK(tree.isos[0].areas[0].tracks[0].end_lsn == 1013);
    REQUIRE(tree.isos[0].areas[0].tracks[0].default_id3.size() > 10);
    CHECK(tree.isos[0].areas[0].tracks[0].default_id3[0] == 'I');

    const sacdmmvfs::IsoSyncDiff unchanged = store.SyncIsoRoots(config.iso_roots, config);
    CHECK(unchanged.added.empty());
    CHECK(unchanged.updated.empty());
    CHECK(unchanged.removed.empty());

    HANDLE handle = CreateFileW(
        iso_path.c_str(),
        FILE_WRITE_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    REQUIRE(handle != INVALID_HANDLE_VALUE);
    FILETIME stamp{};
    REQUIRE(GetFileTime(handle, nullptr, nullptr, &stamp) != FALSE);
    ULARGE_INTEGER tick{};
    tick.LowPart = stamp.dwLowDateTime;
    tick.HighPart = stamp.dwHighDateTime;
    tick.QuadPart += 10000000ull;
    stamp.dwLowDateTime = tick.LowPart;
    stamp.dwHighDateTime = tick.HighPart;
    REQUIRE(SetFileTime(handle, nullptr, nullptr, &stamp) != FALSE);
    CloseHandle(handle);

    const sacdmmvfs::IsoSyncDiff updated = store.SyncIsoRoots(config.iso_roots, config);
    CHECK(Contains(updated.updated, track_path));
    CHECK(updated.added.empty());
    CHECK(updated.removed.empty());

    std::vector<std::uint8_t> zeros(image.size(), 0);
    WriteFileBytes(iso_path, zeros);
    const sacdmmvfs::IsoSyncDiff failed = store.SyncIsoRoots(config.iso_roots, config);
    CHECK(failed.added.empty());
    CHECK(failed.updated.empty());
    CHECK(failed.removed.empty());
    CHECK(store.LoadVirtualTree().isos.size() == 1);

    REQUIRE(DeleteFileW(iso_path.c_str()) != FALSE);
    const sacdmmvfs::IsoSyncDiff removed = store.SyncIsoRoots(config.iso_roots, config);
    CHECK(Contains(removed.removed, track_path));
    CHECK(store.LoadVirtualTree().isos.empty());

    config.area_mode = sacdmmvfs::AreaMode::StereoOnly;
    WriteFileBytes(iso_path, image);
    sacdmmvfs::CatalogStore stereo(temp.path + L"\\stereo.db");
    const sacdmmvfs::IsoSyncDiff single = stereo.SyncIsoRoots(config.iso_roots, config);
    CHECK(Contains(single.added, L"\\Sync Album\\01 - Opening.dsf"));
    const sacdmmvfs::VirtualTree flat = stereo.LoadVirtualTree();
    REQUIRE(flat.isos.size() == 1);
    CHECK(flat.isos[0].areas[0].folder_name.empty());
}

TEST_CASE("LoadVirtualTree hydrates 500 multi-area ISOs in under 200 ms", "[catalog]") {
    TempDir temp{MakeTempDir(L"sacd-mmvfs-bench-")};
    const std::wstring db = temp.path + L"\\catalog.db";
    constexpr int kIsos = 500;
    constexpr int kTracksPerArea = 7;
    std::vector<std::uint8_t> id3(128, 0x2A);
    {
        sacdmmvfs::CatalogStore store(db);
        for (int iso_index = 0; iso_index < kIsos; ++iso_index) {
            sacdmmvfs::CatalogIso iso;
            wchar_t path[64] = {};
            swprintf_s(path, L"C:\\bench\\album%04d.iso", iso_index);
            iso.source_path = path;
            char prefix[17] = {};
            sprintf_s(prefix, "%016x", iso_index);
            iso.iso_sha256_prefix = prefix;
            iso.file_size = 1024;
            iso.mtime_ft = 10;
            wchar_t folder[32] = {};
            swprintf_s(folder, L"Album %04d", iso_index);
            iso.album_folder_name = folder;
            for (int area_index = 0; area_index < 2; ++area_index) {
                sacdmmvfs::CatalogArea area;
                area.area_type = area_index == 0 ? sacdmmvfs::AreaType::Stereo : sacdmmvfs::AreaType::Multichannel;
                area.channel_count = area_index == 0 ? 2 : 6;
                area.frame_format = sacdmmvfs::FrameFormat::Dst;
                area.folder_name = area_index == 0 ? L"Stereo" : L"Multichannel";
                for (int track_index = 1; track_index <= kTracksPerArea; ++track_index) {
                    sacdmmvfs::CatalogTrack track;
                    track.track_num = static_cast<std::uint8_t>(track_index);
                    wchar_t filename[32] = {};
                    swprintf_s(filename, L"%02d - Track.dsf", track_index);
                    track.filename = filename;
                    track.frame_count = 1;
                    track.audio_bytes = sacdmmvfs::DsfAudioBytes(track.frame_count, area.channel_count);
                    track.default_id3 = id3;
                    area.tracks.push_back(std::move(track));
                }
                iso.areas.push_back(std::move(area));
            }
            store.ReplaceIso(std::move(iso));
        }
    }

    const auto started = std::chrono::steady_clock::now();
    sacdmmvfs::CatalogStore reopened(db);
    const sacdmmvfs::VirtualTree tree = reopened.LoadVirtualTree();
    const auto elapsed = std::chrono::steady_clock::now() - started;
    const auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
    std::size_t tracks = 0;
    for (const sacdmmvfs::CatalogIso& iso : tree.isos) {
        for (const sacdmmvfs::CatalogArea& area : iso.areas) {
            tracks += area.tracks.size();
        }
    }
    REQUIRE(tree.isos.size() == static_cast<std::size_t>(kIsos));
    REQUIRE(tracks == static_cast<std::size_t>(kIsos * 2 * kTracksPerArea));
    REQUIRE(tracks >= 6000);
    INFO("LoadVirtualTree took " << milliseconds << " ms");
    REQUIRE(milliseconds < 200);

    REQUIRE(tree.isos[0].areas[0].tracks[0].id != 0);
    reopened.UpdateTrackSidecar(tree.isos[0].areas[0].tracks[0].id, true, 0, 77);
    const sacdmmvfs::VirtualTree again = reopened.LoadVirtualTree();
    CHECK(again.isos[0].areas[0].tracks[0].has_sidecar);
    CHECK(again.isos[0].areas[0].tracks[0].sidecar_size == 0);
    CHECK(again.isos[0].areas[0].tracks[0].sidecar_mtime_ft == 77);
}

TEST_CASE("DSF audio byte count matches the virtual stream", "[catalog]") {
    const auto interleaved = std::vector<std::uint8_t>(4704u * 2u, 0x11);
    const auto stream = sacdmmvfs::MakeVirtualDsf(2, 1, interleaved, {}, 0);
    CHECK(sacdmmvfs::DsfAudioBytes(1, 2) == stream->AudioBytes());
}
