#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sacdmmvfs {

inline constexpr wchar_t kNasSecretName[] = L"sacd-mmvfs-nas";

std::vector<std::uint8_t> EncodeNasSecret(std::wstring_view user, std::wstring_view password);
std::optional<std::pair<std::wstring, std::wstring>> DecodeNasSecret(const std::uint8_t* bytes, std::size_t size);

struct NasConnectApi {
    std::uint32_t (*add)(const wchar_t* remote, const wchar_t* user, const wchar_t* password, void* context) = nullptr;
    std::uint32_t (*cancel)(const wchar_t* remote, void* context) = nullptr;
    void* context = nullptr;
};

// Connects each UNC root. On failure, cancels anything this call connected and returns a message
// that does not contain the user or the password.
std::wstring ConnectNasRoots(
    const std::vector<std::wstring>& roots,
    const std::wstring& user,
    const std::wstring& password,
    const NasConnectApi& api,
    std::vector<std::wstring>& connected);

class NasSession {
public:
    // Reads the LSA secret. No secret is success. A failed share connect returns an error without the password.
    std::wstring ConnectFromSecret(const std::vector<std::wstring>& roots);
    void Disconnect() noexcept;

private:
    std::vector<std::wstring> connected_;
};

}  // namespace sacdmmvfs
