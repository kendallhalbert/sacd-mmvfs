#include "vfs/io_failure_log.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <limits>
#include <string>

namespace sacdmmvfs {
namespace {

std::string WideToUtf8(std::wstring_view text) {
    if (text.empty()) {
        return {};
    }
    if (text.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return "path unavailable";
    }
    const int input = static_cast<int>(text.size());
    const int needed = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), input, nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return "path unavailable";
    }
    std::string utf8(static_cast<std::size_t>(needed), '\0');
    const int written = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), input, utf8.data(), needed, nullptr, nullptr);
    if (written != needed) {
        return "path unavailable";
    }
    return utf8;
}

}  // namespace

std::string FormatReadFailure(std::wstring_view path, std::uint64_t offset, std::uint32_t length, std::string_view error) {
    return "read failed " + WideToUtf8(path) + " offset=" + std::to_string(offset) + " length=" + std::to_string(length) + ": " +
           std::string(error);
}

std::string FormatTagCommitFailure(std::wstring_view path, std::string_view error) {
    return "tag commit failed " + WideToUtf8(path) + ": " + std::string(error);
}

std::string ReadFailureOnce::Record(std::wstring_view path, std::uint64_t offset, std::uint32_t length, std::string_view error) {
    if (logged_) {
        return {};
    }
    logged_ = true;
    return FormatReadFailure(path, offset, length, error);
}

}  // namespace sacdmmvfs
