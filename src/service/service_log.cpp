#include "service/service_log.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <vector>

namespace sacdmmvfs {
namespace {

constexpr std::uint64_t kRotateBytes = 1024ull * 1024ull;

void EnsureParent(const std::wstring& file_path) {
    const std::size_t slash = file_path.find_last_of(L"\\/");
    if (slash == std::wstring::npos || slash == 0) {
        return;
    }
    std::wstring directory = file_path.substr(0, slash);
    const DWORD attributes = GetFileAttributesW(directory.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES) {
        return;
    }
    const std::size_t parent = directory.find_last_of(L"\\/");
    if (parent != std::wstring::npos && parent > 0) {
        EnsureParent(directory);
    }
    CreateDirectoryW(directory.c_str(), nullptr);
}

std::string Stamp() {
    SYSTEMTIME time{};
    GetSystemTime(&time);
    char buffer[40] = {};
    std::snprintf(
        buffer,
        sizeof(buffer),
        "%04u-%02u-%02uT%02u:%02u:%02uZ",
        time.wYear,
        time.wMonth,
        time.wDay,
        time.wHour,
        time.wMinute,
        time.wSecond);
    return buffer;
}

}  // namespace

ServiceLog::~ServiceLog() {
    if (file_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(file_));
        file_ = nullptr;
    }
}

bool ServiceLog::Open(const std::wstring& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (file_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(file_));
        file_ = nullptr;
    }
    EnsureParent(path);
    const HANDLE handle = CreateFileW(
        path.c_str(),
        FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        path_.clear();
        return false;
    }
    path_ = path;
    file_ = handle;
    return true;
}

void ServiceLog::Info(std::string_view message) {
    Write("INFO", message);
}

void ServiceLog::Error(std::string_view message) {
    Write("ERROR", message);
}

void ServiceLog::RotateIfNeeded() {
    if (file_ == nullptr || path_.empty()) {
        return;
    }
    LARGE_INTEGER size{};
    if (GetFileSizeEx(static_cast<HANDLE>(file_), &size) == FALSE || static_cast<std::uint64_t>(size.QuadPart) < kRotateBytes) {
        return;
    }
    CloseHandle(static_cast<HANDLE>(file_));
    file_ = nullptr;
    const std::wstring backup = path_ + L".1";
    MoveFileExW(path_.c_str(), backup.c_str(), MOVEFILE_REPLACE_EXISTING);
    const HANDLE handle = CreateFileW(
        path_.c_str(),
        FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (handle != INVALID_HANDLE_VALUE) {
        file_ = handle;
    }
}

void ServiceLog::Write(std::string_view level, std::string_view message) {
    std::lock_guard<std::mutex> lock(mutex_);
    RotateIfNeeded();
    if (file_ == nullptr) {
        return;
    }
    const std::string line = Stamp() + " " + std::string(level) + " " + std::string(message) + "\r\n";
    DWORD written = 0;
    WriteFile(static_cast<HANDLE>(file_), line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
}

}  // namespace sacdmmvfs
