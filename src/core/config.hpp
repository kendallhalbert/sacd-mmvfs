#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace sacdmmvfs {

inline constexpr int kConfigSchemaVersion = 1;

enum class AreaMode {
    StereoOnly,
    MultichannelOnly,
    Both,
};

enum class IsoRootKind {
    Local,
    Unc,
    InvalidMappedDrive,
    Invalid,
};

struct ClassifiedPath {
    IsoRootKind kind = IsoRootKind::Invalid;
    std::wstring normalized;
};

// Distinguishes local volumes, UNC paths, and mapped network drive letters.
// `drive_type` matches GetDriveTypeW and is called with a root such as "C:\".
// Mapped network drives (DRIVE_REMOTE) are rejected because Session 0 cannot see them.
using DriveTypeQuery = std::uint32_t (*)(const wchar_t* drive_root);

ClassifiedPath ClassifyIsoRoot(std::wstring_view path);
ClassifiedPath ClassifyIsoRoot(std::wstring_view path, DriveTypeQuery drive_type);

enum class MountPointKind {
    DriveLetter,
    NtfsDirectory,
    Invalid,
};

struct ClassifiedMountPoint {
    MountPointKind kind = MountPointKind::Invalid;
    std::wstring normalized;
};

ClassifiedMountPoint ClassifyMountPoint(std::wstring_view path);
ClassifiedMountPoint ClassifyMountPoint(std::wstring_view path, DriveTypeQuery drive_type);

struct ServiceConfig {
    int schema_version = kConfigSchemaVersion;
    std::vector<std::wstring> iso_roots;
    std::wstring mount_point;
    std::wstring data_dir;
    std::uint32_t volume_serial = 0;
    std::uint64_t volume_creation_time = 0;
    AreaMode area_mode = AreaMode::Both;
    std::string mch_album_suffix = "[5.1]";
    std::uint8_t final_block_pad_byte = 0x00;
    bool honor_mm_timestamp_reset = true;
    std::uint32_t smb_poll_interval_sec = 15;

    friend bool operator==(const ServiceConfig&, const ServiceConfig&) = default;
};

class ConfigError : public std::runtime_error {
public:
    enum class Code {
        JsonParse,
        SchemaVersionMismatch,
        EmptyIsoRoots,
        InvalidIsoRoot,
        InvalidMappedDrive,
        InvalidMountPoint,
        InvalidDataDir,
        ZeroVolumeSerial,
        ZeroVolumeCreationTime,
        EmptyMchAlbumSuffix,
        InvalidPadByte,
        InvalidField,
        UnknownField,
    };

    ConfigError(Code code, std::string field, std::string message);

    Code code() const noexcept { return code_; }
    const std::string& field() const noexcept { return field_; }

private:
    Code code_;
    std::string field_;
};

// Expanded default "%ProgramData%\sacd-mmvfs".
std::wstring DefaultDataDirectory();

// Field defaults only. volume_serial and volume_creation_time stay zero until set,
// so the returned value is not yet a valid configuration.
ServiceConfig DefaultServiceConfig();

// Normalizes paths in place and throws ConfigError when a rule fails.
void ValidateConfig(ServiceConfig& config);

std::string SerializeConfig(const ServiceConfig& config);
ServiceConfig DeserializeConfig(std::string_view json_text);

}  // namespace sacdmmvfs
