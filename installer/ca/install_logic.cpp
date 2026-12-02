#include "install_logic.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <nlohmann/json.hpp>

#include <cwctype>

namespace sacdmmvfs {
namespace {

std::wstring Trim(std::wstring_view text) {
    std::size_t begin = 0;
    while (begin < text.size() && (text[begin] == L' ' || text[begin] == L'\t')) {
        ++begin;
    }
    std::size_t end = text.size();
    while (end > begin && (text[end - 1] == L' ' || text[end - 1] == L'\t')) {
        --end;
    }
    return std::wstring(text.substr(begin, end - begin));
}

std::vector<std::wstring> SplitSemicolons(std::wstring_view text) {
    std::vector<std::wstring> parts;
    std::wstring current;
    const auto push = [&]() {
        std::wstring item = Trim(current);
        current.clear();
        if (!item.empty()) {
            parts.push_back(std::move(item));
        }
    };
    for (const wchar_t ch : text) {
        if (ch == L';') {
            push();
        } else {
            current.push_back(ch);
        }
    }
    push();
    return parts;
}

std::wstring DriveRoot(const std::wstring& path) {
    return std::wstring(1, path[0]) + L":";
}

bool IsUnc(const std::wstring& path) {
    return path.size() >= 2 && path[0] == L'\\' && path[1] == L'\\';
}

bool EqualsKind(std::wstring_view kind, std::wstring_view expected) {
    if (kind.size() != expected.size()) {
        return false;
    }
    for (std::size_t index = 0; index < kind.size(); ++index) {
        wchar_t left = kind[index];
        wchar_t right = expected[index];
        if (left >= L'A' && left <= L'Z') {
            left = static_cast<wchar_t>(left - L'A' + L'a');
        }
        if (right >= L'A' && right <= L'Z') {
            right = static_cast<wchar_t>(right - L'A' + L'a');
        }
        if (left != right) {
            return false;
        }
    }
    return true;
}

std::wstring ParentDirectory(const std::wstring& path) {
    const auto slash = path.find_last_of(L'\\');
    if (slash == std::wstring::npos || slash < 3) {
        return path.size() >= 3 ? path.substr(0, 3) : path;
    }
    return path.substr(0, slash);
}

int HexValue(wchar_t ch) {
    if (ch >= L'0' && ch <= L'9') {
        return ch - L'0';
    }
    if (ch >= L'a' && ch <= L'f') {
        return ch - L'a' + 10;
    }
    if (ch >= L'A' && ch <= L'F') {
        return ch - L'A' + 10;
    }
    return -1;
}

std::wstring Utf8ToWide(std::string_view text) {
    if (text.empty()) {
        return {};
    }
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (count <= 0) {
        return {};
    }
    std::wstring wide(static_cast<std::size_t>(count), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), wide.data(), count);
    return wide;
}

void RejectPassword(const nlohmann::json& value, const std::wstring& password) {
    if (password.empty()) {
        return;
    }
    if (value.is_string()) {
        if (Utf8ToWide(value.get_ref<const std::string&>()) == password) {
            throw ConfigError(ConfigError::Code::InvalidField, "config", "configuration must not contain a password");
        }
        return;
    }
    if (value.is_object()) {
        for (const auto& item : value.items()) {
            RejectPassword(item.value(), password);
        }
        return;
    }
    if (value.is_array()) {
        for (const auto& item : value) {
            RejectPassword(item, password);
        }
    }
}

}  // namespace

IsoRootReport ValidateIsoRootList(std::wstring_view semicolon_list, DriveTypeQuery drive_type, const MappedUncQuery& mapped_unc) {
    IsoRootReport report;
    const std::vector<std::wstring> parts = SplitSemicolons(semicolon_list);
    if (parts.empty()) {
        report.error = L"Enter at least one folder of SACD ISO files.";
        return report;
    }
    for (const std::wstring& part : parts) {
        const ClassifiedPath classified = ClassifyIsoRoot(part, drive_type);
        if (classified.kind == IsoRootKind::InvalidMappedDrive) {
            const std::wstring drive = DriveRoot(classified.normalized.empty() ? part : classified.normalized);
            std::wstring suggestion;
            if (mapped_unc) {
                suggestion = mapped_unc(drive.c_str());
            }
            report.error = drive + L" is a mapped network drive. Session 0 cannot see it. Use the UNC path";
            if (!suggestion.empty()) {
                report.error += L" " + suggestion;
            }
            report.error += L" instead.";
            report.roots.clear();
            report.has_unc = false;
            return report;
        }
        if (classified.kind != IsoRootKind::Local && classified.kind != IsoRootKind::Unc) {
            report.error = part + L" is not a local folder or a UNC path.";
            report.roots.clear();
            report.has_unc = false;
            return report;
        }
        if (classified.kind == IsoRootKind::Unc) {
            report.has_unc = true;
        }
        report.roots.push_back(classified.normalized);
    }
    return report;
}

std::wstring ValidateCredentialChoice(
    std::wstring_view kind,
    std::wstring_view user,
    std::wstring_view password,
    const std::vector<std::wstring>& roots) {
    bool any_unc = false;
    bool any_local = false;
    for (const std::wstring& root : roots) {
        if (IsUnc(root)) {
            any_unc = true;
        } else {
            any_local = true;
        }
    }
    const bool windows = EqualsKind(kind, L"Windows");
    const bool nas = EqualsKind(kind, L"Nas");
    if (!any_unc && !windows && !nas) {
        return {};
    }
    if (any_unc && !windows && !nas) {
        return L"A network folder needs a Windows account or a NAS username and password.";
    }
    if (Trim(user).empty() || password.empty()) {
        return windows ? L"Enter the Windows account name and password." : L"Enter the NAS username and password.";
    }
    if (nas && any_local) {
        return L"A NAS login can only be used with UNC folders.";
    }
    return {};
}

std::wstring ValidateWindowsAccess(
    const std::wstring& user,
    const std::wstring& password,
    const std::vector<std::wstring>& roots,
    const WindowsAccessProbe& probe) {
    std::vector<std::wstring> unc;
    for (const std::wstring& root : roots) {
        if (IsUnc(root)) {
            unc.push_back(root);
        }
    }
    if (!probe || !probe(user, password, unc)) {
        return unc.empty() ? L"The Windows account was rejected." : L"The Windows account could not read a network folder.";
    }
    return {};
}

MountReport ValidateMountSelection(std::wstring_view path, DriveTypeQuery drive_type, const MountProbe& probe) {
    MountReport report;
    const ClassifiedMountPoint classified = ClassifyMountPoint(path, drive_type);
    if (classified.kind == MountPointKind::Invalid && (path.size() < 2 || path[1] != L':')) {
        report.error = L"Enter a drive letter such as S: or an empty folder on an NTFS volume.";
        return report;
    }
    std::wstring text = Trim(path);
    if (text.size() >= 2 && text[1] == L':' && (text.size() == 2 || (text.size() == 3 && text[2] == L'\\'))) {
        if (text[0] >= L'a' && text[0] <= L'z') {
            text[0] = static_cast<wchar_t>(text[0] - L'a' + L'A');
        }
        const wchar_t letter = text[0];
        if (letter < L'A' || letter > L'Z') {
            report.error = L"Enter a drive letter such as S:.";
            return report;
        }
        const auto bit = static_cast<std::uint32_t>(1u << (letter - L'A'));
        if ((probe.logical_drives & bit) != 0) {
            report.error = std::wstring(1, letter) + L": is already in use.";
            return report;
        }
        report.normalized = std::wstring(1, letter) + L":";
        return report;
    }
    if (classified.kind == MountPointKind::Invalid) {
        report.error = L"Enter a drive letter such as S: or an empty folder on an NTFS volume.";
        return report;
    }
    report.normalized = classified.normalized;
    const std::wstring volume = report.normalized.substr(0, 3);
    if (probe.is_ntfs && !probe.is_ntfs(volume.c_str())) {
        report.error = L"The mount folder must be on an NTFS volume.";
        report.normalized.clear();
        return report;
    }
    if (probe.directory) {
        const DirectoryState state = probe.directory(report.normalized.c_str());
        if (state == DirectoryState::NotDirectory || state == DirectoryState::NotEmpty) {
            report.error = L"The mount folder must be empty.";
            report.normalized.clear();
            return report;
        }
        if (state == DirectoryState::Missing && probe.directory(ParentDirectory(report.normalized).c_str()) == DirectoryState::ParentMissing) {
            report.error = L"The mount folder cannot be created.";
            report.normalized.clear();
            return report;
        }
        if (state == DirectoryState::ParentMissing) {
            report.error = L"The mount folder cannot be created.";
            report.normalized.clear();
        }
    }
    return report;
}

VolumeIdentity ResolveVolumeIdentity(
    const VolumeIdentity* existing,
    std::wstring_view supplied_hex,
    const std::function<std::uint32_t()>& random_u32,
    std::uint64_t now_filetime) {
    if (existing != nullptr && existing->serial != 0 && existing->created != 0) {
        return *existing;
    }
    VolumeIdentity identity;
    identity.created = existing != nullptr && existing->created != 0 ? existing->created : now_filetime;
    std::wstring hex = Trim(supplied_hex);
    if (hex.size() >= 2 && hex[0] == L'0' && (hex[1] == L'x' || hex[1] == L'X')) {
        hex.erase(0, 2);
    }
    if (!hex.empty()) {
        if (hex.size() != 8) {
            throw ConfigError(ConfigError::Code::InvalidField, "volume_serial", "volume serial must be 8 hex digits");
        }
        std::uint32_t serial = 0;
        for (const wchar_t ch : hex) {
            const int value = HexValue(ch);
            if (value < 0) {
                throw ConfigError(ConfigError::Code::InvalidField, "volume_serial", "volume serial must be 8 hex digits");
            }
            serial = (serial << 4) | static_cast<std::uint32_t>(value);
        }
        if (serial == 0) {
            throw ConfigError(ConfigError::Code::ZeroVolumeSerial, "volume_serial", "volume serial must be non-zero");
        }
        identity.serial = serial;
        return identity;
    }
    if (!random_u32) {
        throw ConfigError(ConfigError::Code::ZeroVolumeSerial, "volume_serial", "volume serial must be non-zero");
    }
    for (int attempt = 0; attempt < 8; ++attempt) {
        const std::uint32_t serial = random_u32();
        if (serial != 0) {
            identity.serial = serial;
            return identity;
        }
    }
    throw ConfigError(ConfigError::Code::ZeroVolumeSerial, "volume_serial", "volume serial must be non-zero");
}

std::string BuildStereoConfig(ServiceConfig config, std::wstring_view password) {
    config.area_mode = AreaMode::StereoOnly;
    if (config.mch_album_suffix.empty()) {
        config.mch_album_suffix = "[5.1]";
    }
    const std::string json = SerializeConfig(config);
    RejectPassword(nlohmann::json::parse(json), std::wstring(password));
    return json;
}

}  // namespace sacdmmvfs
