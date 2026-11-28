#include "core/config.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <nlohmann/json.hpp>

#include <limits>
#include <utility>

namespace sacdmmvfs {
namespace {

using Json = nlohmann::json;

std::string FormatConfigError(std::string_view field, std::string_view message) {
    if (field.empty()) {
        return std::string(message);
    }
    std::string text;
    text.reserve(field.size() + message.size() + 2);
    text.append(field);
    text.append(": ");
    text.append(message);
    return text;
}

std::wstring TrimWide(std::wstring_view text) {
    constexpr std::wstring_view kWhitespace = L" \t";
    const auto begin = text.find_first_not_of(kWhitespace);
    if (begin == std::wstring_view::npos) {
        return {};
    }
    const auto end = text.find_last_not_of(kWhitespace);
    return std::wstring(text.substr(begin, end - begin + 1));
}

std::string TrimAscii(std::string_view text) {
    std::size_t begin = 0;
    while (begin < text.size() && (text[begin] == ' ' || text[begin] == '\t')) {
        ++begin;
    }
    std::size_t end = text.size();
    while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t')) {
        --end;
    }
    return std::string(text.substr(begin, end - begin));
}

std::wstring NormalizeSlashes(std::wstring_view text) {
    std::wstring normalized;
    normalized.reserve(text.size());
    for (const wchar_t ch : text) {
        normalized.push_back(ch == L'/' ? L'\\' : ch);
    }
    return normalized;
}

bool StartsWithIgnoreCase(std::wstring_view text, std::wstring_view prefix) {
    if (text.size() < prefix.size()) {
        return false;
    }
    for (std::size_t index = 0; index < prefix.size(); ++index) {
        wchar_t left = text[index];
        wchar_t right = prefix[index];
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

bool IsDrivePrefix(std::wstring_view path) {
    if (path.size() < 2 || path[1] != L':') {
        return false;
    }
    const wchar_t letter = path[0];
    return (letter >= L'A' && letter <= L'Z') || (letter >= L'a' && letter <= L'z');
}

void UppercaseDriveLetter(std::wstring& path) {
    if (IsDrivePrefix(path) && path[0] >= L'a' && path[0] <= L'z') {
        path[0] = static_cast<wchar_t>(path[0] - L'a' + L'A');
    }
}

void StripTrailingSeparators(std::wstring& path) {
    while (path.size() > 3 && path.back() == L'\\') {
        path.pop_back();
    }
}

bool HasIllegalPathChars(std::wstring_view path, bool unc) {
    for (std::size_t index = 0; index < path.size(); ++index) {
        const wchar_t ch = path[index];
        if (ch < 32 || ch == L'<' || ch == L'>' || ch == L'"' || ch == L'|' || ch == L'?' || ch == L'*') {
            return true;
        }
        if (ch == L':' && (unc || index != 1)) {
            return true;
        }
    }
    return false;
}

std::wstring StripExtendedPrefix(std::wstring path) {
    if (StartsWithIgnoreCase(path, L"\\\\?\\UNC\\") || StartsWithIgnoreCase(path, L"\\\\.\\UNC\\")) {
        return L"\\\\" + path.substr(8);
    }
    if (StartsWithIgnoreCase(path, L"\\\\?\\") || StartsWithIgnoreCase(path, L"\\\\.\\")) {
        return path.substr(4);
    }
    return path;
}

bool IsUncPath(std::wstring_view path) {
    if (path.size() < 5 || path[0] != L'\\' || path[1] != L'\\' || path[2] == L'\\') {
        return false;
    }
    const auto server_end = path.find(L'\\', 2);
    if (server_end == std::wstring_view::npos || server_end == 2 || server_end + 1 >= path.size()) {
        return false;
    }
    return path[server_end + 1] != L'\\';
}

std::uint32_t Win32DriveType(const wchar_t* drive_root) {
    return static_cast<std::uint32_t>(::GetDriveTypeW(drive_root));
}

bool IsLocalDriveType(std::uint32_t type) {
    return type == DRIVE_FIXED || type == DRIVE_REMOVABLE || type == DRIVE_CDROM || type == DRIVE_RAMDISK;
}

bool EqualsIgnoreCaseAscii(std::wstring_view text, std::wstring_view literal) {
    if (text.size() != literal.size()) {
        return false;
    }
    for (std::size_t index = 0; index < text.size(); ++index) {
        wchar_t left = text[index];
        wchar_t right = literal[index];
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

bool VolumeIsNtfs(std::wstring path) {
    for (int hop = 0; hop < 64 && !path.empty(); ++hop) {
        std::wstring probe = path;
        if (probe.size() == 2 && probe[1] == L':') {
            probe.push_back(L'\\');
        }
        wchar_t filesystem[32] = {};
        if (::GetVolumeInformationW(probe.c_str(), nullptr, 0, nullptr, nullptr, nullptr, filesystem, 32) != FALSE) {
            return EqualsIgnoreCaseAscii(filesystem, L"NTFS");
        }
        if (path.size() <= 3 && path.size() >= 2 && path[1] == L':') {
            return false;
        }
        const auto slash = path.find_last_of(L'\\');
        if (slash == std::wstring::npos) {
            return false;
        }
        if (slash <= 2) {
            path = path.substr(0, 3);
            continue;
        }
        path.erase(slash);
    }
    return false;
}

std::wstring PreparePath(std::wstring_view raw) {
    auto path = StripExtendedPrefix(NormalizeSlashes(TrimWide(raw)));
    UppercaseDriveLetter(path);
    StripTrailingSeparators(path);
    return path;
}

ClassifiedPath ClassifyPrepared(std::wstring path, DriveTypeQuery drive_type) {
    if (path.empty() || HasIllegalPathChars(path, path.size() >= 2 && path[0] == L'\\' && path[1] == L'\\')) {
        return {IsoRootKind::Invalid, {}};
    }
    if (IsUncPath(path)) {
        return {IsoRootKind::Unc, std::move(path)};
    }
    if (!IsDrivePrefix(path) || path.size() < 3 || path[2] != L'\\') {
        return {IsoRootKind::Invalid, {}};
    }

    const wchar_t root[4] = {path[0], L':', L'\\', L'\0'};
    const std::uint32_t type = drive_type(root);
    if (type == DRIVE_REMOTE) {
        return {IsoRootKind::InvalidMappedDrive, std::move(path)};
    }
    if (!IsLocalDriveType(type)) {
        return {IsoRootKind::Invalid, {}};
    }
    return {IsoRootKind::Local, std::move(path)};
}

const Json* Find(const Json& object, const char* key) {
    const auto it = object.find(key);
    if (it == object.end()) {
        return nullptr;
    }
    return &(*it);
}

bool ReadInt64(const Json& value, std::int64_t& out) {
    if (value.is_number_unsigned()) {
        const auto number = value.get<std::uint64_t>();
        if (number > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
            return false;
        }
        out = static_cast<std::int64_t>(number);
        return true;
    }
    if (value.is_number_integer()) {
        out = value.get<std::int64_t>();
        return true;
    }
    return false;
}

bool ReadU32(const Json& value, std::uint32_t& out) {
    std::int64_t number = 0;
    if (!ReadInt64(value, number) || number < 0 ||
        static_cast<std::uint64_t>(number) > std::numeric_limits<std::uint32_t>::max()) {
        return false;
    }
    out = static_cast<std::uint32_t>(number);
    return true;
}

bool ReadU64(const Json& value, std::uint64_t& out) {
    if (value.is_number_unsigned()) {
        out = value.get<std::uint64_t>();
        return true;
    }
    std::int64_t number = 0;
    if (!ReadInt64(value, number) || number < 0) {
        return false;
    }
    out = static_cast<std::uint64_t>(number);
    return true;
}

std::wstring Utf8ToWide(std::string_view text, const char* field) {
    if (text.empty()) {
        return {};
    }
    if (text.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        throw ConfigError(ConfigError::Code::InvalidField, field, "value is too long");
    }
    const int input_size = static_cast<int>(text.size());
    const int needed = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), input_size, nullptr, 0);
    if (needed <= 0) {
        throw ConfigError(ConfigError::Code::InvalidField, field, "value is not valid UTF-8");
    }
    std::wstring wide(static_cast<std::size_t>(needed), L'\0');
    const int written = ::MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), input_size, wide.data(), needed);
    if (written != needed) {
        throw ConfigError(ConfigError::Code::InvalidField, field, "value is not valid UTF-8");
    }
    return wide;
}

std::string WideToUtf8(std::wstring_view text, const char* field) {
    if (text.empty()) {
        return {};
    }
    if (text.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        throw ConfigError(ConfigError::Code::InvalidField, field, "value is too long");
    }
    const int input_size = static_cast<int>(text.size());
    const int needed = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), input_size, nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        throw ConfigError(ConfigError::Code::InvalidField, field, "value is not valid Unicode");
    }
    std::string utf8(static_cast<std::size_t>(needed), '\0');
    const int written = ::WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), input_size, utf8.data(), needed, nullptr, nullptr);
    if (written != needed) {
        throw ConfigError(ConfigError::Code::InvalidField, field, "value is not valid Unicode");
    }
    return utf8;
}

std::wstring ExpandEnv(const std::wstring& text) {
    const DWORD needed = ::ExpandEnvironmentStringsW(text.c_str(), nullptr, 0);
    if (needed == 0) {
        throw ConfigError(ConfigError::Code::InvalidDataDir, "data_dir", "could not expand environment variables");
    }
    std::wstring expanded(static_cast<std::size_t>(needed), L'\0');
    const DWORD written = ::ExpandEnvironmentStringsW(text.c_str(), expanded.data(), needed);
    if (written == 0 || written > needed) {
        throw ConfigError(ConfigError::Code::InvalidDataDir, "data_dir", "could not expand environment variables");
    }
    expanded.resize(static_cast<std::size_t>(written - 1));
    return expanded;
}

const char* AreaModeName(AreaMode mode) {
    switch (mode) {
    case AreaMode::StereoOnly:
        return "StereoOnly";
    case AreaMode::MultichannelOnly:
        return "MultichannelOnly";
    case AreaMode::Both:
        return "Both";
    }
    return nullptr;
}

bool ParseAreaMode(const Json& value, AreaMode& mode) {
    if (!value.is_string()) {
        return false;
    }
    const auto& text = value.get_ref<const std::string&>();
    if (text == "StereoOnly") {
        mode = AreaMode::StereoOnly;
        return true;
    }
    if (text == "MultichannelOnly") {
        mode = AreaMode::MultichannelOnly;
        return true;
    }
    if (text == "Both") {
        mode = AreaMode::Both;
        return true;
    }
    return false;
}

constexpr std::string_view kKnownKeys[] = {
    "schema_version",
    "iso_roots",
    "mount_point",
    "data_dir",
    "volume_serial",
    "volume_creation_time",
    "area_mode",
    "mch_album_suffix",
    "final_block_pad_byte",
    "honor_mm_timestamp_reset",
    "smb_poll_interval_sec",
};

void RejectUnknownKeys(const Json& object) {
    for (auto it = object.begin(); it != object.end(); ++it) {
        bool known = false;
        for (const std::string_view key : kKnownKeys) {
            if (it.key() == key) {
                known = true;
                break;
            }
        }
        if (!known) {
            throw ConfigError(ConfigError::Code::UnknownField, it.key(), "unknown field");
        }
    }
}

int ReadSchemaVersion(const Json& value) {
    std::int64_t number = 0;
    if (!ReadInt64(value, number) || number < std::numeric_limits<int>::min() || number > std::numeric_limits<int>::max() ||
        static_cast<int>(number) != kConfigSchemaVersion) {
        throw ConfigError(
            ConfigError::Code::SchemaVersionMismatch,
            "schema_version",
            "schema_version must be 1");
    }
    return static_cast<int>(number);
}

}  // namespace

ConfigError::ConfigError(Code code, std::string field, std::string message)
    : std::runtime_error(FormatConfigError(field, message)),
      code_(code),
      field_(std::move(field)) {}

std::wstring DefaultDataDirectory() {
    return ExpandEnv(L"%ProgramData%\\sacd-mmvfs");
}

ServiceConfig DefaultServiceConfig() {
    ServiceConfig config;
    config.schema_version = kConfigSchemaVersion;
    config.data_dir = DefaultDataDirectory();
    config.area_mode = AreaMode::Both;
    config.mch_album_suffix = "[5.1]";
    config.final_block_pad_byte = 0x00;
    config.honor_mm_timestamp_reset = true;
    config.smb_poll_interval_sec = 15;
    return config;
}

ClassifiedPath ClassifyIsoRoot(std::wstring_view path) {
    return ClassifyIsoRoot(path, &Win32DriveType);
}

ClassifiedPath ClassifyIsoRoot(std::wstring_view path, DriveTypeQuery drive_type) {
    if (drive_type == nullptr) {
        drive_type = &Win32DriveType;
    }
    return ClassifyPrepared(PreparePath(path), drive_type);
}

ClassifiedMountPoint ClassifyMountPoint(std::wstring_view path) {
    return ClassifyMountPoint(path, &Win32DriveType);
}

ClassifiedMountPoint ClassifyMountPoint(std::wstring_view path, DriveTypeQuery drive_type) {
    if (drive_type == nullptr) {
        drive_type = &Win32DriveType;
    }
    auto prepared = PreparePath(path);
    if (prepared.empty() || HasIllegalPathChars(prepared, prepared.size() >= 2 && prepared[0] == L'\\' && prepared[1] == L'\\')) {
        return {MountPointKind::Invalid, {}};
    }

    const bool drive_letter = IsDrivePrefix(prepared) &&
        (prepared.size() == 2 || (prepared.size() == 3 && prepared[2] == L'\\'));
    if (drive_letter) {
        // "S:" and "S:\" both request a drive-letter mount.
        const wchar_t root[4] = {prepared[0], L':', L'\\', L'\0'};
        if (drive_type(root) == DRIVE_REMOTE) {
            return {MountPointKind::Invalid, {}};
        }
        return {MountPointKind::DriveLetter, std::wstring(1, prepared[0]) + L":"};
    }

    if (!IsDrivePrefix(prepared) || prepared.size() < 4 || prepared[2] != L'\\') {
        return {MountPointKind::Invalid, {}};
    }
    const wchar_t root[4] = {prepared[0], L':', L'\\', L'\0'};
    const std::uint32_t type = drive_type(root);
    if (type == DRIVE_REMOTE || !IsLocalDriveType(type)) {
        return {MountPointKind::Invalid, {}};
    }
    if (!VolumeIsNtfs(prepared)) {
        return {MountPointKind::Invalid, {}};
    }
    return {MountPointKind::NtfsDirectory, std::move(prepared)};
}

void ValidateConfig(ServiceConfig& config) {
    if (config.schema_version != kConfigSchemaVersion) {
        throw ConfigError(ConfigError::Code::SchemaVersionMismatch, "schema_version", "schema_version must be 1");
    }
    if (AreaModeName(config.area_mode) == nullptr) {
        throw ConfigError(ConfigError::Code::InvalidField, "area_mode", "area_mode is not a known value");
    }

    if (config.iso_roots.empty()) {
        throw ConfigError(ConfigError::Code::EmptyIsoRoots, "iso_roots", "iso_roots must contain at least one path");
    }
    std::vector<std::wstring> roots;
    roots.reserve(config.iso_roots.size());
    for (const std::wstring& root : config.iso_roots) {
        const ClassifiedPath classified = ClassifyIsoRoot(root);
        if (classified.kind == IsoRootKind::InvalidMappedDrive) {
            throw ConfigError(
                ConfigError::Code::InvalidMappedDrive,
                "iso_roots",
                "mapped network drive letters are not visible to Session 0; use a UNC path");
        }
        if (classified.kind != IsoRootKind::Local && classified.kind != IsoRootKind::Unc) {
            throw ConfigError(ConfigError::Code::InvalidIsoRoot, "iso_roots", "path must be a local directory or a UNC path");
        }
        roots.push_back(classified.normalized);
    }
    config.iso_roots = std::move(roots);

    const ClassifiedMountPoint mount = ClassifyMountPoint(config.mount_point);
    if (mount.kind == MountPointKind::Invalid) {
        throw ConfigError(
            ConfigError::Code::InvalidMountPoint,
            "mount_point",
            "mount_point must be a drive letter such as S: or an absolute NTFS directory");
    }
    config.mount_point = mount.normalized;

    if (config.data_dir.empty()) {
        config.data_dir = DefaultDataDirectory();
    } else {
        config.data_dir = ExpandEnv(config.data_dir);
    }
    const ClassifiedPath data_dir = ClassifyIsoRoot(config.data_dir);
    if (data_dir.kind == IsoRootKind::InvalidMappedDrive) {
        throw ConfigError(
            ConfigError::Code::InvalidDataDir,
            "data_dir",
            "data_dir must not be a mapped network drive");
    }
    if (data_dir.kind != IsoRootKind::Local && data_dir.kind != IsoRootKind::Unc) {
        throw ConfigError(ConfigError::Code::InvalidDataDir, "data_dir", "data_dir must be an absolute local path or a UNC path");
    }
    config.data_dir = data_dir.normalized;

    if (config.volume_serial == 0) {
        throw ConfigError(ConfigError::Code::ZeroVolumeSerial, "volume_serial", "volume_serial must be non-zero");
    }
    if (config.volume_creation_time == 0) {
        throw ConfigError(
            ConfigError::Code::ZeroVolumeCreationTime,
            "volume_creation_time",
            "volume_creation_time must be a non-zero Windows FILETIME");
    }

    config.mch_album_suffix = TrimAscii(config.mch_album_suffix);
    if (config.area_mode == AreaMode::Both && config.mch_album_suffix.empty()) {
        throw ConfigError(
            ConfigError::Code::EmptyMchAlbumSuffix,
            "mch_album_suffix",
            "mch_album_suffix must be non-empty when area_mode is Both");
    }

    if (config.final_block_pad_byte != 0x00 && config.final_block_pad_byte != 0x69) {
        throw ConfigError(
            ConfigError::Code::InvalidPadByte,
            "final_block_pad_byte",
            "final_block_pad_byte must be 0x00 or 0x69");
    }
}

std::string SerializeConfig(const ServiceConfig& config) {
    ServiceConfig normalized = config;
    ValidateConfig(normalized);

    Json json = Json::object();
    json["schema_version"] = normalized.schema_version;
    json["iso_roots"] = Json::array();
    for (const std::wstring& root : normalized.iso_roots) {
        json["iso_roots"].push_back(WideToUtf8(root, "iso_roots"));
    }
    json["mount_point"] = WideToUtf8(normalized.mount_point, "mount_point");
    json["data_dir"] = WideToUtf8(normalized.data_dir, "data_dir");
    json["volume_serial"] = normalized.volume_serial;
    json["volume_creation_time"] = normalized.volume_creation_time;
    json["area_mode"] = AreaModeName(normalized.area_mode);
    json["mch_album_suffix"] = normalized.mch_album_suffix;
    json["final_block_pad_byte"] = static_cast<unsigned>(normalized.final_block_pad_byte);
    json["honor_mm_timestamp_reset"] = normalized.honor_mm_timestamp_reset;
    json["smb_poll_interval_sec"] = normalized.smb_poll_interval_sec;
    return json.dump(2);
}

ServiceConfig DeserializeConfig(std::string_view json_text) {
    Json object;
    try {
        object = Json::parse(json_text);
    } catch (const Json::exception& error) {
        throw ConfigError(ConfigError::Code::JsonParse, {}, error.what());
    }
    if (!object.is_object()) {
        throw ConfigError(ConfigError::Code::JsonParse, {}, "configuration must be a JSON object");
    }
    RejectUnknownKeys(object);

    ServiceConfig config = DefaultServiceConfig();
    const Json* schema = Find(object, "schema_version");
    if (schema == nullptr) {
        throw ConfigError(ConfigError::Code::SchemaVersionMismatch, "schema_version", "schema_version must be 1");
    }
    config.schema_version = ReadSchemaVersion(*schema);

    const Json* roots = Find(object, "iso_roots");
    if (roots == nullptr || !roots->is_array()) {
        throw ConfigError(ConfigError::Code::InvalidField, "iso_roots", "iso_roots must be an array of paths");
    }
    config.iso_roots.clear();
    config.iso_roots.reserve(roots->size());
    for (const Json& entry : *roots) {
        if (!entry.is_string()) {
            throw ConfigError(ConfigError::Code::InvalidField, "iso_roots", "iso_roots entries must be strings");
        }
        config.iso_roots.push_back(Utf8ToWide(entry.get_ref<const std::string&>(), "iso_roots"));
    }

    const Json* mount = Find(object, "mount_point");
    if (mount == nullptr || !mount->is_string()) {
        throw ConfigError(ConfigError::Code::InvalidField, "mount_point", "mount_point must be a string");
    }
    config.mount_point = Utf8ToWide(mount->get_ref<const std::string&>(), "mount_point");

    if (const Json* data_dir = Find(object, "data_dir")) {
        if (!data_dir->is_string()) {
            throw ConfigError(ConfigError::Code::InvalidField, "data_dir", "data_dir must be a string");
        }
        config.data_dir = Utf8ToWide(data_dir->get_ref<const std::string&>(), "data_dir");
    }

    const Json* serial = Find(object, "volume_serial");
    if (serial == nullptr || !ReadU32(*serial, config.volume_serial)) {
        throw ConfigError(ConfigError::Code::InvalidField, "volume_serial", "volume_serial must be an integer in the uint32 range");
    }

    const Json* created = Find(object, "volume_creation_time");
    if (created == nullptr || !ReadU64(*created, config.volume_creation_time)) {
        throw ConfigError(
            ConfigError::Code::InvalidField,
            "volume_creation_time",
            "volume_creation_time must be an integer FILETIME");
    }

    const Json* area = Find(object, "area_mode");
    if (area == nullptr || !ParseAreaMode(*area, config.area_mode)) {
        throw ConfigError(
            ConfigError::Code::InvalidField,
            "area_mode",
            "area_mode must be StereoOnly, MultichannelOnly, or Both");
    }

    if (const Json* suffix = Find(object, "mch_album_suffix")) {
        if (!suffix->is_string()) {
            throw ConfigError(ConfigError::Code::InvalidField, "mch_album_suffix", "mch_album_suffix must be a string");
        }
        config.mch_album_suffix = suffix->get_ref<const std::string&>();
    }

    if (const Json* pad = Find(object, "final_block_pad_byte")) {
        std::int64_t number = 0;
        if (!ReadInt64(*pad, number)) {
            throw ConfigError(ConfigError::Code::InvalidField, "final_block_pad_byte", "final_block_pad_byte must be an integer");
        }
        if (number != 0x00 && number != 0x69) {
            throw ConfigError(
                ConfigError::Code::InvalidPadByte,
                "final_block_pad_byte",
                "final_block_pad_byte must be 0x00 or 0x69");
        }
        config.final_block_pad_byte = static_cast<std::uint8_t>(number);
    }

    if (const Json* honor = Find(object, "honor_mm_timestamp_reset")) {
        if (!honor->is_boolean()) {
            throw ConfigError(
                ConfigError::Code::InvalidField,
                "honor_mm_timestamp_reset",
                "honor_mm_timestamp_reset must be a boolean");
        }
        config.honor_mm_timestamp_reset = honor->get<bool>();
    }

    if (const Json* poll = Find(object, "smb_poll_interval_sec")) {
        if (!ReadU32(*poll, config.smb_poll_interval_sec)) {
            throw ConfigError(
                ConfigError::Code::InvalidField,
                "smb_poll_interval_sec",
                "smb_poll_interval_sec must be an integer in the uint32 range");
        }
    }

    ValidateConfig(config);
    return config;
}

}  // namespace sacdmmvfs
