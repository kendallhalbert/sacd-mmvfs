#include "install_logic.hpp"
#include "service/nas_connection.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <aclapi.h>
#include <msi.h>
#include <msiquery.h>
#include <ntsecapi.h>
#include <sddl.h>

#include <nlohmann/json.hpp>

#include <bcrypt.h>

#include <string>
#include <vector>

namespace {

std::wstring GetProperty(MSIHANDLE install, const wchar_t* name) {
    DWORD size = 0;
    wchar_t empty[] = L"";
    const UINT first = MsiGetPropertyW(install, name, empty, &size);
    if (first == ERROR_SUCCESS) {
        return {};
    }
    if (first != ERROR_MORE_DATA) {
        return {};
    }
    std::wstring value(static_cast<std::size_t>(size) + 1, L'\0');
    DWORD capacity = size + 1;
    if (MsiGetPropertyW(install, name, value.data(), &capacity) != ERROR_SUCCESS) {
        return {};
    }
    value.resize(capacity);
    return value;
}

void SetProperty(MSIHANDLE install, const wchar_t* name, const std::wstring& value) {
    MsiSetPropertyW(install, name, value.c_str());
}

UINT Fail(MSIHANDLE install, const std::wstring& message) {
    const MSIHANDLE record = MsiCreateRecord(1);
    if (record != 0) {
        MsiRecordSetStringW(record, 0, L"[1]");
        MsiRecordSetStringW(record, 1, message.c_str());
        MsiProcessMessage(install, INSTALLMESSAGE(INSTALLMESSAGE_ERROR | MB_OK | MB_ICONERROR), record);
        MsiCloseHandle(record);
    }
    return ERROR_INSTALL_FAILURE;
}

std::string WideToUtf8(const std::wstring& text) {
    if (text.empty()) {
        return {};
    }
    const int count = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (count <= 0) {
        return {};
    }
    std::string utf8(static_cast<std::size_t>(count), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), utf8.data(), count, nullptr, nullptr);
    return utf8;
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

std::uint32_t DriveTypeOf(const wchar_t* root) {
    return GetDriveTypeW(root);
}

std::wstring MappedUnc(const wchar_t* drive) {
    DWORD size = 0;
    if (WNetGetConnectionW(drive, nullptr, &size) != ERROR_MORE_DATA || size == 0) {
        return {};
    }
    std::wstring remote(size, L'\0');
    if (WNetGetConnectionW(drive, remote.data(), &size) != NO_ERROR) {
        return {};
    }
    if (!remote.empty() && remote.back() == L'\0') {
        remote.pop_back();
    }
    return remote;
}

bool WindowsProbe(const std::wstring& user, const std::wstring& password, const std::vector<std::wstring>& unc_roots) {
    std::wstring domain;
    std::wstring account = user;
    const auto slash = user.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        domain = user.substr(0, slash);
        account = user.substr(slash + 1);
    }
    HANDLE token = nullptr;
    if (LogonUserW(
            account.c_str(),
            domain.empty() ? nullptr : domain.c_str(),
            password.c_str(),
            LOGON32_LOGON_NETWORK,
            LOGON32_PROVIDER_DEFAULT,
            &token) == FALSE) {
        return false;
    }
    if (unc_roots.empty()) {
        CloseHandle(token);
        return true;
    }
    if (ImpersonateLoggedOnUser(token) == FALSE) {
        CloseHandle(token);
        return false;
    }
    bool opened = true;
    for (const std::wstring& root : unc_roots) {
        WIN32_FIND_DATAW found{};
        const HANDLE search = FindFirstFileW((root + L"\\*").c_str(), &found);
        if (search == INVALID_HANDLE_VALUE) {
            opened = false;
            break;
        }
        FindClose(search);
    }
    RevertToSelf();
    CloseHandle(token);
    return opened;
}

bool IsNtfs(const wchar_t* volume_root) {
    wchar_t filesystem[32] = {};
    if (GetVolumeInformationW(volume_root, nullptr, 0, nullptr, nullptr, nullptr, filesystem, 32) == FALSE) {
        return false;
    }
    return _wcsicmp(filesystem, L"NTFS") == 0;
}

sacdmmvfs::DirectoryState InspectDirectory(const wchar_t* path) {
    const DWORD attributes = GetFileAttributesW(path);
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        const std::wstring parent(path);
        const auto slash = parent.find_last_of(L'\\');
        if (slash == std::wstring::npos) {
            return sacdmmvfs::DirectoryState::ParentMissing;
        }
        const DWORD parent_attributes = GetFileAttributesW(parent.substr(0, slash).c_str());
        if (parent_attributes == INVALID_FILE_ATTRIBUTES || (parent_attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            return sacdmmvfs::DirectoryState::ParentMissing;
        }
        return sacdmmvfs::DirectoryState::Missing;
    }
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        return sacdmmvfs::DirectoryState::NotDirectory;
    }
    WIN32_FIND_DATAW found{};
    const HANDLE search = FindFirstFileW((std::wstring(path) + L"\\*").c_str(), &found);
    if (search == INVALID_HANDLE_VALUE) {
        return sacdmmvfs::DirectoryState::Empty;
    }
    bool empty = true;
    do {
        if (wcscmp(found.cFileName, L".") != 0 && wcscmp(found.cFileName, L"..") != 0) {
            empty = false;
            break;
        }
    } while (FindNextFileW(search, &found) != FALSE);
    FindClose(search);
    return empty ? sacdmmvfs::DirectoryState::Empty : sacdmmvfs::DirectoryState::NotEmpty;
}

std::uint32_t RandomSerial() {
    std::uint32_t value = 0;
    if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&value), sizeof(value), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        return 0;
    }
    return value;
}

std::uint64_t NowFileTime() {
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    return (static_cast<std::uint64_t>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
}

sacdmmvfs::VolumeIdentity ReadStoredIdentity() {
    sacdmmvfs::VolumeIdentity identity;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\sacd-mmvfs", 0, KEY_READ | KEY_WOW64_64KEY, &key) != ERROR_SUCCESS) {
        return identity;
    }
    DWORD serial = 0;
    DWORD serial_size = sizeof(serial);
    if (RegGetValueW(key, nullptr, L"VolumeSerial", RRF_RT_REG_DWORD, nullptr, &serial, &serial_size) == ERROR_SUCCESS) {
        identity.serial = serial;
    }
    unsigned long long created = 0;
    DWORD created_size = sizeof(created);
    if (RegGetValueW(key, nullptr, L"VolumeCreated", RRF_RT_REG_QWORD, nullptr, &created, &created_size) == ERROR_SUCCESS) {
        identity.created = created;
    }
    RegCloseKey(key);
    return identity;
}

void EnsureDirectory(const std::wstring& directory) {
    if (directory.size() <= 3 || GetFileAttributesW(directory.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return;
    }
    const auto slash = directory.find_last_of(L'\\');
    if (slash != std::wstring::npos && slash > 2) {
        EnsureDirectory(directory.substr(0, slash));
    }
    CreateDirectoryW(directory.c_str(), nullptr);
}

UINT GrantAce(const std::wstring& path, const wchar_t* trustee, DWORD permissions) {
    EXPLICIT_ACCESSW entry{};
    entry.grfAccessPermissions = permissions;
    entry.grfAccessMode = GRANT_ACCESS;
    entry.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
    entry.Trustee.TrusteeForm = TRUSTEE_IS_NAME;
    entry.Trustee.TrusteeType = TRUSTEE_IS_UNKNOWN;
    entry.Trustee.ptstrName = const_cast<wchar_t*>(trustee);
    PACL old_acl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &old_acl, nullptr, &descriptor) != ERROR_SUCCESS) {
        return ERROR_INSTALL_FAILURE;
    }
    PACL updated = nullptr;
    const DWORD result = SetEntriesInAclW(1, &entry, old_acl, &updated);
    LocalFree(descriptor);
    if (result != ERROR_SUCCESS) {
        return ERROR_INSTALL_FAILURE;
    }
    const DWORD applied = SetNamedSecurityInfoW(
        const_cast<wchar_t*>(path.c_str()), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, updated, nullptr);
    LocalFree(updated);
    return applied == ERROR_SUCCESS ? ERROR_SUCCESS : ERROR_INSTALL_FAILURE;
}

UINT StoreNasSecret(const std::wstring& user, const std::wstring& password) {
    const std::vector<std::uint8_t> blob = sacdmmvfs::EncodeNasSecret(user, password);
    if (blob.empty()) {
        return ERROR_INSTALL_FAILURE;
    }
    LSA_OBJECT_ATTRIBUTES attributes{};
    attributes.Length = sizeof(attributes);
    LSA_HANDLE policy = nullptr;
    if (LsaOpenPolicy(nullptr, &attributes, POLICY_CREATE_SECRET, &policy) != 0) {
        return ERROR_INSTALL_FAILURE;
    }
    LSA_UNICODE_STRING name{};
    name.Buffer = const_cast<wchar_t*>(sacdmmvfs::kNasSecretName);
    name.Length = static_cast<USHORT>(sizeof(sacdmmvfs::kNasSecretName) - sizeof(wchar_t));
    name.MaximumLength = name.Length;
    LSA_UNICODE_STRING data{};
    data.Buffer = reinterpret_cast<PWSTR>(const_cast<std::uint8_t*>(blob.data()));
    data.Length = static_cast<USHORT>(blob.size());
    data.MaximumLength = data.Length;
    const NTSTATUS status = LsaStorePrivateData(policy, &name, &data);
    LsaClose(policy);
    return status == 0 ? ERROR_SUCCESS : ERROR_INSTALL_FAILURE;
}

UINT GrantServiceLogon(const std::wstring& user) {
    BYTE sid_buffer[SECURITY_MAX_SID_SIZE] = {};
    DWORD sid_size = sizeof(sid_buffer);
    SID_NAME_USE use = SidTypeUnknown;
    wchar_t domain[256] = {};
    DWORD domain_size = 256;
    if (LookupAccountNameW(nullptr, user.c_str(), sid_buffer, &sid_size, domain, &domain_size, &use) == FALSE) {
        return ERROR_INSTALL_FAILURE;
    }
    LSA_OBJECT_ATTRIBUTES attributes{};
    attributes.Length = sizeof(attributes);
    LSA_HANDLE policy = nullptr;
    if (LsaOpenPolicy(nullptr, &attributes, POLICY_LOOKUP_NAMES | POLICY_CREATE_ACCOUNT, &policy) != 0) {
        return ERROR_INSTALL_FAILURE;
    }
    LSA_UNICODE_STRING right{};
    wchar_t privilege[] = L"SeServiceLogonRight";
    right.Buffer = privilege;
    right.Length = static_cast<USHORT>(sizeof(privilege) - sizeof(wchar_t));
    right.MaximumLength = right.Length;
    const NTSTATUS status = LsaAddAccountRights(policy, reinterpret_cast<PSID>(sid_buffer), &right, 1);
    LsaClose(policy);
    return status == 0 ? ERROR_SUCCESS : ERROR_INSTALL_FAILURE;
}

nlohmann::json CommitPayload(MSIHANDLE install) {
    const std::wstring raw = GetProperty(install, L"CustomActionData");
    return nlohmann::json::parse(WideToUtf8(raw));
}

std::wstring JsonText(const nlohmann::json& object, const char* key) {
    if (!object.contains(key) || !object[key].is_string()) {
        return {};
    }
    return Utf8ToWide(object[key].get_ref<const std::string&>());
}

}  // namespace

extern "C" __declspec(dllexport) UINT __stdcall ValidateIsoRoots(MSIHANDLE install) {
    try {
        const sacdmmvfs::IsoRootReport report = sacdmmvfs::ValidateIsoRootList(GetProperty(install, L"ISO_ROOTS"), &DriveTypeOf, &MappedUnc);
        if (!report.error.empty()) {
            return Fail(install, report.error);
        }
        std::wstring joined;
        for (const std::wstring& root : report.roots) {
            if (!joined.empty()) {
                joined.push_back(L';');
            }
            joined += root;
        }
        SetProperty(install, L"ISO_ROOTS", joined);
        SetProperty(install, L"HAS_UNC_SOURCES", report.has_unc ? L"1" : L"");
        return ERROR_SUCCESS;
    } catch (const std::exception&) {
        return Fail(install, L"The ISO folders could not be checked.");
    }
}

extern "C" __declspec(dllexport) UINT __stdcall ValidateServiceCredentials(MSIHANDLE install) {
    try {
        const sacdmmvfs::IsoRootReport roots = sacdmmvfs::ValidateIsoRootList(GetProperty(install, L"ISO_ROOTS"), &DriveTypeOf, &MappedUnc);
        if (!roots.error.empty()) {
            return Fail(install, roots.error);
        }
        const std::wstring kind = GetProperty(install, L"CREDENTIAL_KIND");
        const bool windows = _wcsicmp(kind.c_str(), L"Windows") == 0;
        const std::wstring user = GetProperty(install, windows ? L"SVC_USER" : L"NAS_USER");
        const std::wstring password = GetProperty(install, windows ? L"SVC_PASS" : L"NAS_PASS");
        const std::wstring choice = sacdmmvfs::ValidateCredentialChoice(kind, user, password, roots.roots);
        if (!choice.empty()) {
            return Fail(install, choice);
        }
        if (windows) {
            const std::wstring access = sacdmmvfs::ValidateWindowsAccess(user, password, roots.roots, &WindowsProbe);
            if (!access.empty()) {
                return Fail(install, access);
            }
        }
        return ERROR_SUCCESS;
    } catch (const std::exception&) {
        return Fail(install, L"The sign-in could not be checked.");
    }
}

extern "C" __declspec(dllexport) UINT __stdcall ValidateMountPoint(MSIHANDLE install) {
    try {
        sacdmmvfs::MountProbe probe;
        probe.logical_drives = GetLogicalDrives();
        probe.is_ntfs = &IsNtfs;
        probe.directory = &InspectDirectory;
        const sacdmmvfs::MountReport report = sacdmmvfs::ValidateMountSelection(GetProperty(install, L"MOUNT_POINT"), &DriveTypeOf, probe);
        if (!report.error.empty()) {
            return Fail(install, report.error);
        }
        SetProperty(install, L"MOUNT_POINT", report.normalized);
        return ERROR_SUCCESS;
    } catch (const std::exception&) {
        return Fail(install, L"The mount point could not be checked.");
    }
}

extern "C" __declspec(dllexport) UINT __stdcall EnsureVolumeIdentity(MSIHANDLE install) {
    try {
        const sacdmmvfs::VolumeIdentity stored = ReadStoredIdentity();
        const sacdmmvfs::VolumeIdentity* existing = stored.serial != 0 && stored.created != 0 ? &stored : nullptr;
        const sacdmmvfs::VolumeIdentity identity = sacdmmvfs::ResolveVolumeIdentity(existing, GetProperty(install, L"VOLUME_SERIAL"), &RandomSerial, NowFileTime());
        SetProperty(install, L"VOLUME_SERIAL", std::to_wstring(identity.serial));
        SetProperty(install, L"VOLUME_CREATED", std::to_wstring(identity.created));
        return ERROR_SUCCESS;
    } catch (const sacdmmvfs::ConfigError& error) {
        return Fail(install, Utf8ToWide(error.what()));
    } catch (const std::exception&) {
        return Fail(install, L"The volume identity could not be prepared.");
    }
}

extern "C" __declspec(dllexport) UINT __stdcall PrepareCommit(MSIHANDLE install) {
    try {
        nlohmann::json payload = nlohmann::json::object();
        payload["iso_roots"] = WideToUtf8(GetProperty(install, L"ISO_ROOTS"));
        payload["credential_kind"] = WideToUtf8(GetProperty(install, L"CREDENTIAL_KIND"));
        payload["svc_user"] = WideToUtf8(GetProperty(install, L"SVC_USER"));
        payload["svc_pass"] = WideToUtf8(GetProperty(install, L"SVC_PASS"));
        payload["nas_user"] = WideToUtf8(GetProperty(install, L"NAS_USER"));
        payload["nas_pass"] = WideToUtf8(GetProperty(install, L"NAS_PASS"));
        payload["mount_point"] = WideToUtf8(GetProperty(install, L"MOUNT_POINT"));
        payload["data_dir"] = WideToUtf8(GetProperty(install, L"DATA_DIR"));
        payload["volume_serial"] = WideToUtf8(GetProperty(install, L"VOLUME_SERIAL"));
        payload["volume_created"] = WideToUtf8(GetProperty(install, L"VOLUME_CREATED"));
        payload["has_unc"] = GetProperty(install, L"HAS_UNC_SOURCES") == L"1";
        const std::wstring json = Utf8ToWide(payload.dump());
        SetProperty(install, L"WriteConfigAndAcls", json);
        SetProperty(install, L"ConfigureServiceAccount", json);
        SetProperty(install, L"VerifyMountReadiness", json);
        return ERROR_SUCCESS;
    } catch (const std::exception&) {
        return Fail(install, L"The setup data could not be prepared.");
    }
}

extern "C" __declspec(dllexport) UINT __stdcall WriteConfigAndAcls(MSIHANDLE install) {
    try {
        const nlohmann::json payload = CommitPayload(install);
        const std::wstring password = Utf8ToWide(payload.value("credential_kind", "") == "Windows" ? payload.value("svc_pass", "") : payload.value("nas_pass", ""));
        sacdmmvfs::ServiceConfig config = sacdmmvfs::DefaultServiceConfig();
        config.iso_roots.clear();
        const std::wstring roots = Utf8ToWide(payload.value("iso_roots", ""));
        std::wstring current;
        for (const wchar_t ch : roots) {
            if (ch == L';') {
                if (!current.empty()) {
                    config.iso_roots.push_back(current);
                    current.clear();
                }
            } else {
                current.push_back(ch);
            }
        }
        if (!current.empty()) {
            config.iso_roots.push_back(current);
        }
        config.mount_point = Utf8ToWide(payload.value("mount_point", ""));
        config.data_dir = Utf8ToWide(payload.value("data_dir", ""));
        config.volume_serial = static_cast<std::uint32_t>(std::stoul(payload.value("volume_serial", "0")));
        config.volume_creation_time = std::stoull(payload.value("volume_created", "0"));
        const std::string json = sacdmmvfs::BuildStereoConfig(config, password);
        EnsureDirectory(config.data_dir);
        const std::wstring path = config.data_dir + L"\\config.json";
        const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            return Fail(install, L"The configuration file could not be written.");
        }
        DWORD written = 0;
        const BOOL ok = WriteFile(file, json.data(), static_cast<DWORD>(json.size()), &written, nullptr);
        CloseHandle(file);
        if (ok == FALSE || written != json.size()) {
            return Fail(install, L"The configuration file could not be written.");
        }
        if (GrantAce(config.data_dir, L"BUILTIN\\Users", FILE_GENERIC_READ | FILE_GENERIC_WRITE | FILE_GENERIC_EXECUTE | DELETE) != ERROR_SUCCESS) {
            return Fail(install, L"The data folder permissions could not be set.");
        }
        const std::string kind = payload.value("credential_kind", "");
        if (kind == "Windows") {
            const std::wstring user = Utf8ToWide(payload.value("svc_user", ""));
            if (GrantServiceLogon(user) != ERROR_SUCCESS) {
                return Fail(install, L"The Windows account could not be allowed to run the service.");
            }
            for (const std::wstring& root : config.iso_roots) {
                if (root.size() < 2 || root[0] == L'\\') {
                    continue;
                }
                if (GrantAce(root, user.c_str(), FILE_GENERIC_READ | FILE_GENERIC_EXECUTE) != ERROR_SUCCESS) {
                    return Fail(install, L"The Windows account could not be granted read access to an ISO folder.");
                }
            }
        } else if (kind == "Nas") {
            if (StoreNasSecret(Utf8ToWide(payload.value("nas_user", "")), Utf8ToWide(payload.value("nas_pass", ""))) != ERROR_SUCCESS) {
                return Fail(install, L"The NAS sign-in could not be stored.");
            }
        }
        HKEY key = nullptr;
        if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\sacd-mmvfs", 0, nullptr, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &key, nullptr) != ERROR_SUCCESS) {
            return Fail(install, L"The volume identity could not be saved.");
        }
        const DWORD serial = config.volume_serial;
        const unsigned long long created = config.volume_creation_time;
        const std::wstring data_dir = config.data_dir;
        RegSetValueExW(key, L"VolumeSerial", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&serial), sizeof(serial));
        RegSetValueExW(key, L"VolumeCreated", 0, REG_QWORD, reinterpret_cast<const BYTE*>(&created), sizeof(created));
        RegSetValueExW(key, L"DataDir", 0, REG_SZ, reinterpret_cast<const BYTE*>(data_dir.c_str()), static_cast<DWORD>((data_dir.size() + 1) * sizeof(wchar_t)));
        RegCloseKey(key);
        return ERROR_SUCCESS;
    } catch (const std::exception&) {
        return Fail(install, L"The configuration could not be saved.");
    }
}

extern "C" __declspec(dllexport) UINT __stdcall ConfigureServiceAccount(MSIHANDLE install) {
    try {
        const nlohmann::json payload = CommitPayload(install);
        const SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
        if (manager == nullptr) {
            return Fail(install, L"The service manager could not be opened.");
        }
        const SC_HANDLE service = OpenServiceW(manager, L"sacd-mmvfs", SERVICE_CHANGE_CONFIG | SERVICE_START);
        if (service == nullptr) {
            CloseServiceHandle(manager);
            return Fail(install, L"The sacd-mmvfs service could not be opened.");
        }
        UINT result = ERROR_SUCCESS;
        if (payload.value("credential_kind", "") == "Windows") {
            const std::wstring user = Utf8ToWide(payload.value("svc_user", ""));
            const std::wstring password = Utf8ToWide(payload.value("svc_pass", ""));
            std::wstring qualified = user.find(L'\\') == std::wstring::npos ? L".\\" + user : user;
            if (ChangeServiceConfigW(service, SERVICE_NO_CHANGE, SERVICE_NO_CHANGE, SERVICE_NO_CHANGE, nullptr, nullptr, nullptr, nullptr, qualified.c_str(), password.c_str(), nullptr) == FALSE) {
                result = ERROR_INSTALL_FAILURE;
            }
        }
        if (result == ERROR_SUCCESS && payload.value("has_unc", false)) {
            const wchar_t dependencies[] = L"WinFsp.Launcher\0LanmanWorkstation\0Dnscache\0";
            if (ChangeServiceConfigW(service, SERVICE_NO_CHANGE, SERVICE_NO_CHANGE, SERVICE_NO_CHANGE, nullptr, nullptr, nullptr, dependencies, nullptr, nullptr, nullptr) == FALSE) {
                result = ERROR_INSTALL_FAILURE;
            }
            SERVICE_DELAYED_AUTO_START_INFO delayed{TRUE};
            if (result == ERROR_SUCCESS && ChangeServiceConfig2W(service, SERVICE_CONFIG_DELAYED_AUTO_START_INFO, &delayed) == FALSE) {
                result = ERROR_INSTALL_FAILURE;
            }
        }
        if (result == ERROR_SUCCESS) {
            SC_ACTION actions[3] = {
                {SC_ACTION_RESTART, 5000},
                {SC_ACTION_RESTART, 5000},
                {SC_ACTION_NONE, 0},
            };
            SERVICE_FAILURE_ACTIONSW failure{};
            failure.dwResetPeriod = 24 * 60 * 60;
            failure.cActions = 3;
            failure.lpsaActions = actions;
            if (ChangeServiceConfig2W(service, SERVICE_CONFIG_FAILURE_ACTIONS, &failure) == FALSE) {
                result = ERROR_INSTALL_FAILURE;
            }
        }
        CloseServiceHandle(service);
        CloseServiceHandle(manager);
        return result == ERROR_SUCCESS ? ERROR_SUCCESS : Fail(install, L"The service account could not be configured.");
    } catch (const std::exception&) {
        return Fail(install, L"The service account could not be configured.");
    }
}

extern "C" __declspec(dllexport) UINT __stdcall VerifyMountReadiness(MSIHANDLE install) {
    try {
        const nlohmann::json payload = CommitPayload(install);
        std::wstring mount = Utf8ToWide(payload.value("mount_point", ""));
        if (mount.size() == 2 && mount[1] == L':') {
            mount.push_back(L'\\');
        }
        const auto expected = static_cast<DWORD>(std::stoul(payload.value("volume_serial", "0")));
        const DWORD started = GetTickCount();
        while (GetTickCount() - started < 5000) {
            DWORD serial = 0;
            if (GetVolumeInformationW(mount.c_str(), nullptr, 0, &serial, nullptr, nullptr, nullptr, 0) != FALSE && serial == expected) {
                return ERROR_SUCCESS;
            }
            Sleep(200);
        }
        return Fail(install, L"The virtual drive did not mount with the expected volume serial.");
    } catch (const std::exception&) {
        return Fail(install, L"The virtual drive did not mount.");
    }
}

void DeleteTree(const std::wstring& directory) {
    WIN32_FIND_DATAW found{};
    const HANDLE search = FindFirstFileW((directory + L"\\*").c_str(), &found);
    if (search != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(found.cFileName, L".") == 0 || wcscmp(found.cFileName, L"..") == 0) {
                continue;
            }
            const std::wstring child = directory + L"\\" + found.cFileName;
            if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                DeleteTree(child);
            } else {
                DeleteFileW(child.c_str());
            }
        } while (FindNextFileW(search, &found) != FALSE);
        FindClose(search);
    }
    RemoveDirectoryW(directory.c_str());
}

extern "C" __declspec(dllexport) UINT __stdcall DeleteDataOnUninstall(MSIHANDLE install) {
    if (GetProperty(install, L"CustomActionData") != L"1") {
        return ERROR_SUCCESS;
    }
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\sacd-mmvfs", 0, KEY_READ | KEY_WOW64_64KEY, &key) != ERROR_SUCCESS) {
        return ERROR_SUCCESS;
    }
    wchar_t path[MAX_PATH] = {};
    DWORD size = sizeof(path);
    const LSTATUS status = RegGetValueW(key, nullptr, L"DataDir", RRF_RT_REG_SZ, nullptr, path, &size);
    RegCloseKey(key);
    if (status != ERROR_SUCCESS || path[0] == L'\0') {
        return ERROR_SUCCESS;
    }
    DeleteTree(path);
    return ERROR_SUCCESS;
}
