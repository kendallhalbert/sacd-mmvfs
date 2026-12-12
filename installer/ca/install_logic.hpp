#pragma once

#include "core/config.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace sacdmmvfs {

struct IsoRootReport {
    std::vector<std::wstring> roots;
    bool has_unc = false;
    std::wstring error;
};

// `mapped_unc` receives a drive such as "Z:" and returns the UNC path, or empty when it is unknown.
using MappedUncQuery = std::function<std::wstring(const wchar_t* drive)>;

IsoRootReport ValidateIsoRootList(std::wstring_view semicolon_list, DriveTypeQuery drive_type, const MappedUncQuery& mapped_unc);

// `kind` is "Windows", "Nas", or empty when the share needs no extra sign-in.
std::wstring ValidateCredentialChoice(
    std::wstring_view kind,
    std::wstring_view user,
    std::wstring_view password,
    const std::vector<std::wstring>& roots);

// Empty when the Windows token was accepted and every UNC root could be listed.
using WindowsAccessProbe = std::function<std::wstring(const std::wstring& user, const std::wstring& password, const std::vector<std::wstring>& unc_roots)>;

std::wstring ValidateWindowsAccess(
    const std::wstring& user,
    const std::wstring& password,
    const std::vector<std::wstring>& roots,
    const WindowsAccessProbe& probe);

enum class DirectoryState {
    Missing,
    Empty,
    NotEmpty,
    NotDirectory,
    ParentMissing,
};

struct MountProbe {
    std::uint32_t logical_drives = 0;
    std::function<bool(const wchar_t* volume_root)> is_ntfs;
    std::function<DirectoryState(const wchar_t* path)> directory;
};

struct MountReport {
    std::wstring normalized;
    std::wstring error;
};

MountReport ValidateMountSelection(std::wstring_view path, DriveTypeQuery drive_type, const MountProbe& probe);

struct VolumeIdentity {
    std::uint32_t serial = 0;
    std::uint64_t created = 0;
};

// Keeps a stored identity. Otherwise accepts an 8-digit hex serial, or draws a non-zero random serial.
VolumeIdentity ResolveVolumeIdentity(
    const VolumeIdentity* existing,
    std::wstring_view supplied_hex,
    const std::function<std::uint32_t()>& random_u32,
    std::uint64_t now_filetime);

// Stereo-only config.json. Throws when the password appears anywhere in the document.
std::string BuildStereoConfig(ServiceConfig config, std::wstring_view password);

}  // namespace sacdmmvfs
