#include "service/nas_connection.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <ntsecapi.h>
#include <winnetwk.h>

#include <cstring>
#include <utility>

namespace sacdmmvfs {
namespace {

void AppendPod(std::vector<std::uint8_t>& out, const void* bytes, std::size_t size) {
    const auto* pointer = static_cast<const std::uint8_t*>(bytes);
    out.insert(out.end(), pointer, pointer + size);
}

bool ReadPod(const std::uint8_t*& cursor, const std::uint8_t* end, void* bytes, std::size_t size) {
    if (static_cast<std::size_t>(end - cursor) < size) {
        return false;
    }
    std::memcpy(bytes, cursor, size);
    cursor += size;
    return true;
}

std::uint32_t AddShare(const wchar_t* remote, const wchar_t* user, const wchar_t* password, void*) {
    NETRESOURCEW resource{};
    resource.dwType = RESOURCETYPE_DISK;
    resource.lpRemoteName = const_cast<wchar_t*>(remote);
    return WNetAddConnection2W(&resource, password, user, CONNECT_TEMPORARY);
}

std::uint32_t CancelShare(const wchar_t* remote, void*) {
    return WNetCancelConnection2W(remote, 0, TRUE);
}

void Wipe(std::wstring& text) {
    if (!text.empty()) {
        SecureZeroMemory(text.data(), text.size() * sizeof(wchar_t));
        text.clear();
    }
}

std::optional<std::pair<std::wstring, std::wstring>> ReadSecret() {
    LSA_OBJECT_ATTRIBUTES attributes{};
    attributes.Length = sizeof(attributes);
    LSA_HANDLE policy = nullptr;
    if (LsaOpenPolicy(nullptr, &attributes, POLICY_GET_PRIVATE_INFORMATION, &policy) != 0) {
        return std::nullopt;
    }
    LSA_UNICODE_STRING name{};
    name.Buffer = const_cast<wchar_t*>(kNasSecretName);
    name.Length = static_cast<USHORT>((sizeof(kNasSecretName) - sizeof(wchar_t)));
    name.MaximumLength = name.Length;
    PLSA_UNICODE_STRING data = nullptr;
    const NTSTATUS status = LsaRetrievePrivateData(policy, &name, &data);
    LsaClose(policy);
    if (status != 0 || data == nullptr || data->Buffer == nullptr || data->Length == 0) {
        if (data != nullptr) {
            LsaFreeMemory(data);
        }
        return std::nullopt;
    }
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(data->Buffer);
    auto decoded = DecodeNasSecret(bytes, data->Length);
    SecureZeroMemory(data->Buffer, data->Length);
    LsaFreeMemory(data);
    return decoded;
}

}  // namespace

std::vector<std::uint8_t> EncodeNasSecret(std::wstring_view user, std::wstring_view password) {
    if (user.empty() || password.empty()) {
        return {};
    }
    std::vector<std::uint8_t> out;
    const auto user_chars = static_cast<std::uint32_t>(user.size());
    const auto pass_chars = static_cast<std::uint32_t>(password.size());
    AppendPod(out, &user_chars, sizeof(user_chars));
    AppendPod(out, user.data(), user.size() * sizeof(wchar_t));
    AppendPod(out, &pass_chars, sizeof(pass_chars));
    AppendPod(out, password.data(), password.size() * sizeof(wchar_t));
    return out;
}

std::optional<std::pair<std::wstring, std::wstring>> DecodeNasSecret(const std::uint8_t* bytes, std::size_t size) {
    if (bytes == nullptr || size == 0) {
        return std::nullopt;
    }
    const std::uint8_t* cursor = bytes;
    const std::uint8_t* end = bytes + size;
    std::uint32_t user_chars = 0;
    std::uint32_t pass_chars = 0;
    if (!ReadPod(cursor, end, &user_chars, sizeof(user_chars)) || user_chars == 0 || user_chars > 256) {
        return std::nullopt;
    }
    if (static_cast<std::size_t>(end - cursor) < static_cast<std::size_t>(user_chars) * sizeof(wchar_t)) {
        return std::nullopt;
    }
    std::wstring user(user_chars, L'\0');
    if (!ReadPod(cursor, end, user.data(), user.size() * sizeof(wchar_t))) {
        return std::nullopt;
    }
    if (!ReadPod(cursor, end, &pass_chars, sizeof(pass_chars)) || pass_chars == 0 || pass_chars > 256) {
        Wipe(user);
        return std::nullopt;
    }
    if (static_cast<std::size_t>(end - cursor) != static_cast<std::size_t>(pass_chars) * sizeof(wchar_t)) {
        Wipe(user);
        return std::nullopt;
    }
    std::wstring password(pass_chars, L'\0');
    if (!ReadPod(cursor, end, password.data(), password.size() * sizeof(wchar_t))) {
        Wipe(user);
        Wipe(password);
        return std::nullopt;
    }
    return std::make_pair(std::move(user), std::move(password));
}

std::wstring ConnectNasRoots(
    const std::vector<std::wstring>& roots,
    const std::wstring& user,
    const std::wstring& password,
    const NasConnectApi& api,
    std::vector<std::wstring>& connected) {
    if (api.add == nullptr || api.cancel == nullptr) {
        return L"Could not open a network folder.";
    }
    for (const std::wstring& root : roots) {
        if (root.size() < 2 || root[0] != L'\\' || root[1] != L'\\') {
            continue;
        }
        const std::uint32_t status = api.add(root.c_str(), user.c_str(), password.c_str(), api.context);
        if (status != NO_ERROR && status != ERROR_SESSION_CREDENTIAL_CONFLICT) {
            for (const std::wstring& made : connected) {
                api.cancel(made.c_str(), api.context);
            }
            connected.clear();
            return L"Could not open " + root + L".";
        }
        connected.push_back(root);
    }
    return {};
}

std::wstring NasSession::ConnectFromSecret(const std::vector<std::wstring>& roots) {
    auto secret = ReadSecret();
    if (!secret) {
        return {};
    }
    NasConnectApi api{&AddShare, &CancelShare, nullptr};
    const std::wstring error = ConnectNasRoots(roots, secret->first, secret->second, api, connected_);
    Wipe(secret->first);
    Wipe(secret->second);
    return error;
}

void NasSession::Disconnect() noexcept {
    for (const std::wstring& root : connected_) {
        WNetCancelConnection2W(root.c_str(), 0, TRUE);
    }
    connected_.clear();
}

}  // namespace sacdmmvfs
