#include "catalog/sidecar_store.hpp"
#include "core/iso_file.hpp"
#include "core/virtual_dsf_stream.hpp"

#include <catch2/catch_test_macros.hpp>

#include <windows.h>

#include <string>
#include <vector>

namespace {

std::wstring MakeTempDir() {
    wchar_t temp[MAX_PATH] = {};
    REQUIRE(GetTempPathW(MAX_PATH, temp) != 0);
    const std::wstring dir = std::wstring(temp) + L"sacd-mmvfs-sidecar-" + std::to_wstring(GetCurrentProcessId());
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

bool ContainsTmp(const std::wstring& directory) {
    WIN32_FIND_DATAW data{};
    const HANDLE find = FindFirstFileW((directory + L"\\*").c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) {
        return false;
    }
    bool found = false;
    do {
        if (std::wcscmp(data.cFileName, L".") == 0 || std::wcscmp(data.cFileName, L"..") == 0) {
            continue;
        }
        const std::wstring name = data.cFileName;
        const std::wstring child = directory + L"\\" + name;
        if (name.find(L".tmp.") != std::wstring::npos) {
            found = true;
        } else if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 && ContainsTmp(child)) {
            found = true;
        }
    } while (FindNextFileW(find, &data) != FALSE);
    FindClose(find);
    return found;
}

struct TempDir {
    std::wstring path;
    ~TempDir() { RemoveTree(path); }
};

}  // namespace

TEST_CASE("sidecar presence distinguishes absent, empty, and raw bytes", "[sidecar]") {
    TempDir temp{MakeTempDir()};
    sacdmmvfs::SidecarStore store(temp.path);
    sacdmmvfs::TrackSidecarRef track{"0123456789abcdef", sacdmmvfs::AreaType::Stereo, 1};
    const std::vector<std::uint8_t> fallback = {0x49, 0x44, 0x33, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x11};
    constexpr std::uint64_t audio_bytes = 16384;
    constexpr std::uint64_t iso_mtime = 200;

    const sacdmmvfs::ResolvedTrack absent = store.ResolveTrack(audio_bytes, iso_mtime, track, fallback);
    CHECK(absent.presence == sacdmmvfs::SidecarPresence::Absent);
    CHECK(absent.id3 == fallback);
    CHECK(absent.file_size == sacdmmvfs::kDsfFileHeaderBytes + audio_bytes + fallback.size());
    CHECK(absent.last_write_ft == iso_mtime);

    store.WriteId3Atomic(track, {});
    store.SetSidecarTimestamp(track, 50);
    const sacdmmvfs::ResolvedTrack empty = store.ResolveTrack(audio_bytes, iso_mtime, track, fallback);
    CHECK(empty.presence == sacdmmvfs::SidecarPresence::Empty);
    CHECK(empty.id3.empty());
    CHECK(empty.file_size == sacdmmvfs::kDsfFileHeaderBytes + audio_bytes);
    CHECK(empty.last_write_ft == iso_mtime);

    const std::vector<std::uint8_t> raw = {0x00, 0xFF, 0x10, 0x7F, 0x49, 0x44, 0x33, 0x99};
    store.WriteId3Atomic(track, raw);
    CHECK(store.ReadId3(track) == raw);
    store.SetSidecarTimestamp(track, 50);
    const sacdmmvfs::ResolvedTrack older = store.ResolveTrack(audio_bytes, iso_mtime, track, fallback);
    CHECK(older.presence == sacdmmvfs::SidecarPresence::Present);
    CHECK(older.id3 == raw);
    CHECK(older.file_size == sacdmmvfs::kDsfFileHeaderBytes + audio_bytes + raw.size());
    CHECK(older.last_write_ft == iso_mtime);

    store.SetSidecarTimestamp(track, 5000);
    const sacdmmvfs::ResolvedTrack newer = store.ResolveTrack(audio_bytes, iso_mtime, track, fallback);
    CHECK(newer.last_write_ft == 5000);
    CHECK_FALSE(ContainsTmp(temp.path));

    CHECK(sacdmmvfs::SidecarStore::IsWhitelistedArtwork(L"folder.jpg"));
    CHECK(sacdmmvfs::SidecarStore::IsWhitelistedArtwork(L"cover.PNG"));
    CHECK_FALSE(sacdmmvfs::SidecarStore::IsWhitelistedArtwork(L"notes.txt"));
    const std::vector<std::uint8_t> jpeg = {0xFF, 0xD8, 0xFF, 0xD9};
    store.WriteArtworkAtomic(track.iso_sha256_prefix, track.area, L"folder.jpg", jpeg);
    sacdmmvfs::FileIso artwork(store.ArtworkDirectory(track.iso_sha256_prefix, track.area) + L"\\folder.jpg");
    std::vector<std::uint8_t> read_back(static_cast<std::size_t>(artwork.Size()));
    artwork.ReadAt(0, read_back);
    CHECK(read_back == jpeg);
    CHECK_THROWS(store.WriteArtworkAtomic(track.iso_sha256_prefix, track.area, L"notes.txt", jpeg));
    CHECK_FALSE(ContainsTmp(temp.path));
}
