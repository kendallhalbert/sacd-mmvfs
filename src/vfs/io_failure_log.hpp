#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace sacdmmvfs {

std::string FormatReadFailure(std::wstring_view path, std::uint64_t offset, std::uint32_t length, std::string_view error);
std::string FormatTagCommitFailure(std::wstring_view path, std::string_view error);

// One read-failure line per open file. Later retries return an empty string.
class ReadFailureOnce {
public:
    std::string Record(std::wstring_view path, std::uint64_t offset, std::uint32_t length, std::string_view error);

private:
    bool logged_ = false;
};

}  // namespace sacdmmvfs
