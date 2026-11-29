#include "core/iso_file.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstring>
#include <mutex>

namespace sacdmmvfs {
namespace {

std::mutex& FileReadMutex(void* handle) {
    static std::mutex mutex;
    (void)handle;
    return mutex;
}

}  // namespace

ScarletBookError::ScarletBookError(const std::string& message) : std::runtime_error(message) {}

MemoryIso::MemoryIso(std::vector<std::uint8_t> bytes) : bytes_(std::move(bytes)) {}

void MemoryIso::ReadAt(std::uint64_t offset, std::span<std::uint8_t> destination) const {
    if (destination.empty()) {
        return;
    }
    if (offset > bytes_.size() || destination.size() > bytes_.size() - static_cast<std::size_t>(offset)) {
        throw ScarletBookError("ISO read exceeds the image size");
    }
    memcpy(destination.data(), bytes_.data() + static_cast<std::size_t>(offset), destination.size());
}

std::uint64_t MemoryIso::Size() const {
    return bytes_.size();
}

FileIso::FileIso(std::wstring path) : path_(std::move(path)) {
    HANDLE handle = CreateFileW(
        path_.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        throw ScarletBookError("failed to open ISO read-only");
    }
    LARGE_INTEGER size{};
    if (GetFileSizeEx(handle, &size) == FALSE || size.QuadPart < 0) {
        CloseHandle(handle);
        throw ScarletBookError("failed to read ISO size");
    }
    handle_ = handle;
    (void)size;
}

FileIso::~FileIso() {
    if (handle_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(handle_));
        handle_ = nullptr;
    }
}

void FileIso::ReadAt(std::uint64_t offset, std::span<std::uint8_t> destination) const {
    if (destination.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(FileReadMutex(handle_));
    std::size_t copied = 0;
    while (copied < destination.size()) {
        const std::uint64_t position = offset + static_cast<std::uint64_t>(copied);
        const std::size_t remaining = destination.size() - copied;
        const DWORD chunk = static_cast<DWORD>(remaining > 1u << 20 ? (1u << 20) : remaining);
        OVERLAPPED overlapped{};
        overlapped.Offset = static_cast<DWORD>(position & 0xFFFFFFFFu);
        overlapped.OffsetHigh = static_cast<DWORD>(position >> 32);
        DWORD got = 0;
        if (ReadFile(static_cast<HANDLE>(handle_), destination.data() + copied, chunk, &got, &overlapped) == FALSE || got != chunk) {
            throw ScarletBookError("ISO read failed");
        }
        copied += got;
    }
}

std::uint64_t FileIso::Size() const {
    LARGE_INTEGER size{};
    if (GetFileSizeEx(static_cast<HANDLE>(handle_), &size) == FALSE || size.QuadPart < 0) {
        throw ScarletBookError("failed to read ISO size");
    }
    return static_cast<std::uint64_t>(size.QuadPart);
}

}  // namespace sacdmmvfs
