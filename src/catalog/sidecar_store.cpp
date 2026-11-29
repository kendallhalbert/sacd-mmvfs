#include "catalog/sidecar_store.hpp"

#include "core/iso_file.hpp"
#include "core/virtual_dsf_stream.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <stdexcept>
#include <string>

namespace sacdmmvfs {
namespace {

class SidecarError : public std::runtime_error {
public:
    explicit SidecarError(const std::string& message) : std::runtime_error(message) {}
};

bool ValidPrefix(std::string_view prefix) {
    if (prefix.size() != 16) {
        return false;
    }
    for (char ch : prefix) {
        const bool hex = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
        if (!hex) {
            return false;
        }
    }
    return true;
}

const wchar_t* AreaKey(AreaType area) {
    return area == AreaType::Stereo ? L"2ch" : L"mch";
}

std::wstring TrackDigits(std::uint8_t track_num) {
    const unsigned number = track_num == 0 ? 1u : track_num;
    std::wstring digits;
    if (number >= 100) {
        digits.push_back(static_cast<wchar_t>(L'0' + (number / 100) % 10));
    }
    digits.push_back(static_cast<wchar_t>(L'0' + (number / 10) % 10));
    digits.push_back(static_cast<wchar_t>(L'0' + number % 10));
    return digits;
}

void EnsureDirectory(const std::wstring& directory) {
    if (directory.empty()) {
        return;
    }
    const DWORD attributes = GetFileAttributesW(directory.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return;
    }
    const auto slash = directory.find_last_of(L"\\/");
    if (slash != std::wstring::npos && slash > 2) {
        EnsureDirectory(directory.substr(0, slash));
    }
    if (CreateDirectoryW(directory.c_str(), nullptr) == FALSE && GetLastError() != ERROR_ALREADY_EXISTS) {
        throw SidecarError("failed to create sidecar directory");
    }
}

std::uint64_t FileTimeOf(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info) == FALSE) {
        throw SidecarError("failed to read sidecar timestamp");
    }
    return (static_cast<std::uint64_t>(info.ftLastWriteTime.dwHighDateTime) << 32) |
           static_cast<std::uint64_t>(info.ftLastWriteTime.dwLowDateTime);
}

void WriteAtomic(const std::wstring& target, std::span<const std::uint8_t> bytes) {
    const auto slash = target.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        EnsureDirectory(target.substr(0, slash));
    }
    const std::wstring temporary = target + L".tmp." + std::to_wstring(GetCurrentThreadId());
    HANDLE handle = CreateFileW(
        temporary.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        throw SidecarError("failed to create sidecar temporary file");
    }
    std::size_t written_total = 0;
    bool failed = false;
    while (written_total < bytes.size()) {
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - written_total, 1u << 20));
        DWORD written = 0;
        if (WriteFile(handle, bytes.data() + written_total, chunk, &written, nullptr) == FALSE || written != chunk) {
            failed = true;
            break;
        }
        written_total += written;
    }
    if (!failed && FlushFileBuffers(handle) == FALSE) {
        failed = true;
    }
    CloseHandle(handle);
    if (failed) {
        DeleteFileW(temporary.c_str());
        throw SidecarError("failed to write sidecar temporary file");
    }
    if (MoveFileExW(temporary.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == FALSE) {
        DeleteFileW(temporary.c_str());
        throw SidecarError("failed to commit sidecar file");
    }
}

std::wstring ExtensionOf(std::wstring_view filename) {
    const auto dot = filename.rfind(L'.');
    if (dot == std::wstring_view::npos) {
        return {};
    }
    std::wstring extension(filename.substr(dot));
    for (wchar_t& ch : extension) {
        if (ch >= L'A' && ch <= L'Z') {
            ch = static_cast<wchar_t>(ch - L'A' + L'a');
        }
    }
    return extension;
}

}  // namespace

SidecarStore::SidecarStore(std::wstring data_dir) : data_dir_(std::move(data_dir)) {
    if (data_dir_.empty()) {
        throw SidecarError("sidecar data directory is empty");
    }
    while (!data_dir_.empty() && (data_dir_.back() == L'\\' || data_dir_.back() == L'/')) {
        data_dir_.pop_back();
    }
}

std::wstring SidecarStore::Id3Path(const TrackSidecarRef& track) const {
    if (!ValidPrefix(track.iso_sha256_prefix) || track.track_num == 0) {
        throw SidecarError("sidecar track reference is invalid");
    }
    return data_dir_ + L"\\sidecars\\" + std::wstring(track.iso_sha256_prefix.begin(), track.iso_sha256_prefix.end()) +
           L"\\" + AreaKey(track.area) + L"_track" + TrackDigits(track.track_num) + L".id3";
}

std::wstring SidecarStore::ArtworkDirectory(std::string_view iso_sha256_prefix, AreaType area) const {
    if (!ValidPrefix(iso_sha256_prefix)) {
        throw SidecarError("artwork prefix is invalid");
    }
    return data_dir_ + L"\\sidecars\\" + std::wstring(iso_sha256_prefix.begin(), iso_sha256_prefix.end()) + L"\\artwork\\" +
           AreaKey(area);
}

bool SidecarStore::IsWhitelistedArtwork(std::wstring_view filename) {
    if (filename.empty() || filename.find_first_of(L"\\/:") != std::wstring_view::npos) {
        return false;
    }
    const std::wstring extension = ExtensionOf(filename);
    return extension == L".jpg" || extension == L".jpeg" || extension == L".png" || extension == L".webp";
}

SidecarPresence SidecarStore::Presence(const TrackSidecarRef& track) const {
    const std::wstring path = Id3Path(track);
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info) == FALSE) {
        return SidecarPresence::Absent;
    }
    const std::uint64_t size = (static_cast<std::uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
    return size == 0 ? SidecarPresence::Empty : SidecarPresence::Present;
}

std::vector<std::uint8_t> SidecarStore::ReadId3(const TrackSidecarRef& track) const {
    const SidecarPresence presence = Presence(track);
    if (presence == SidecarPresence::Absent) {
        throw SidecarError("sidecar file is absent");
    }
    if (presence == SidecarPresence::Empty) {
        return {};
    }
    FileIso file(Id3Path(track));
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(file.Size()));
    if (!bytes.empty()) {
        file.ReadAt(0, bytes);
    }
    return bytes;
}

void SidecarStore::WriteId3Atomic(const TrackSidecarRef& track, std::span<const std::uint8_t> id3) {
    WriteAtomic(Id3Path(track), id3);
}

void SidecarStore::SetSidecarTimestamp(const TrackSidecarRef& track, std::uint64_t filetime) {
    const std::wstring path = Id3Path(track);
    HANDLE handle = CreateFileW(
        path.c_str(),
        FILE_WRITE_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        throw SidecarError("sidecar file is absent");
    }
    FILETIME stamp{};
    stamp.dwLowDateTime = static_cast<DWORD>(filetime & 0xFFFFFFFFu);
    stamp.dwHighDateTime = static_cast<DWORD>(filetime >> 32);
    const BOOL ok = SetFileTime(handle, nullptr, nullptr, &stamp);
    CloseHandle(handle);
    if (ok == FALSE) {
        throw SidecarError("failed to set sidecar timestamp");
    }
}

ResolvedTrack SidecarStore::ResolveTrack(
    std::uint64_t audio_bytes,
    std::uint64_t iso_mtime_ft,
    const TrackSidecarRef& track,
    const std::vector<std::uint8_t>& default_id3) const {
    ResolvedTrack resolved;
    resolved.presence = Presence(track);
    std::uint64_t sidecar_mtime = 0;
    if (resolved.presence == SidecarPresence::Absent) {
        resolved.id3 = default_id3;
    } else {
        resolved.id3 = ReadId3(track);
        sidecar_mtime = FileTimeOf(Id3Path(track));
    }
    resolved.file_size = kDsfFileHeaderBytes + audio_bytes + resolved.id3.size();
    resolved.last_write_ft = iso_mtime_ft > sidecar_mtime ? iso_mtime_ft : sidecar_mtime;
    return resolved;
}

void SidecarStore::WriteArtworkAtomic(
    std::string_view iso_sha256_prefix,
    AreaType area,
    std::wstring_view filename,
    std::span<const std::uint8_t> bytes) {
    if (!IsWhitelistedArtwork(filename)) {
        throw SidecarError("artwork filename is not whitelisted");
    }
    const std::wstring path = ArtworkDirectory(iso_sha256_prefix, area) + L"\\" + std::wstring(filename);
    WriteAtomic(path, bytes);
}

}  // namespace sacdmmvfs
