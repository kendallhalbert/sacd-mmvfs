#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace sacdmmvfs {

class ScarletBookError : public std::runtime_error {
public:
    explicit ScarletBookError(const std::string& message);
};

// Random-access SACD image. Implementations must not write.
class IsoRandomAccess {
public:
    virtual ~IsoRandomAccess() = default;
    virtual void ReadAt(std::uint64_t offset, std::span<std::uint8_t> destination) const = 0;
    virtual std::uint64_t Size() const = 0;
};

class MemoryIso final : public IsoRandomAccess {
public:
    explicit MemoryIso(std::vector<std::uint8_t> bytes);
    void ReadAt(std::uint64_t offset, std::span<std::uint8_t> destination) const override;
    std::uint64_t Size() const override;

private:
    std::vector<std::uint8_t> bytes_;
};

// Opens path with GENERIC_READ and FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE.
class FileIso final : public IsoRandomAccess {
public:
    explicit FileIso(std::wstring path);
    ~FileIso() override;
    FileIso(const FileIso&) = delete;
    FileIso& operator=(const FileIso&) = delete;

    void ReadAt(std::uint64_t offset, std::span<std::uint8_t> destination) const override;
    std::uint64_t Size() const override;
    const std::wstring& Path() const { return path_; }

private:
    std::wstring path_;
    void* handle_ = nullptr;
};

}  // namespace sacdmmvfs
