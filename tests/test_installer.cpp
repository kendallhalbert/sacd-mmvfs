#include "install_logic.hpp"
#include "service/nas_connection.hpp"

#include <catch2/catch_test_macros.hpp>

#include <windows.h>

#include <string>
#include <vector>

namespace {

std::uint32_t FixedDrive(const wchar_t*) {
    return DRIVE_FIXED;
}

std::uint32_t RemoteDrive(const wchar_t*) {
    return DRIVE_REMOTE;
}

}  // namespace

TEST_CASE("ISO roots reject a mapped drive and name its UNC path", "[installer]") {
    const sacdmmvfs::IsoRootReport report = sacdmmvfs::ValidateIsoRootList(L" Z:\\Music ; \\\\nas\\sacd ", &RemoteDrive, [](const wchar_t* drive) {
        CHECK(std::wstring(drive) == L"Z:");
        return std::wstring(L"\\\\nas\\music");
    });
    CHECK(report.roots.empty());
    CHECK(report.error.find(L"Session 0") != std::wstring::npos);
    CHECK(report.error.find(L"\\\\nas\\music") != std::wstring::npos);
}

TEST_CASE("ISO roots accept a local folder and a UNC folder", "[installer]") {
    const sacdmmvfs::IsoRootReport report = sacdmmvfs::ValidateIsoRootList(L"C:\\SACD;\\\\nas\\sacd", &FixedDrive, {});
    REQUIRE(report.error.empty());
    REQUIRE(report.roots.size() == 2);
    CHECK(report.has_unc);
    CHECK(report.roots[1] == L"\\\\nas\\sacd");
}

TEST_CASE("NAS credentials require a username, a password, and UNC folders", "[installer]") {
    CHECK(sacdmmvfs::ValidateCredentialChoice(L"", L"", L"", {L"C:\\SACD"}).empty());
    CHECK(sacdmmvfs::ValidateCredentialChoice(L"", L"", L"", {L"\\\\nas\\sacd"}).empty());
    CHECK(sacdmmvfs::ValidateCredentialChoice(L"Keep", L"", L"", {L"\\\\nas\\sacd"}).empty());
    CHECK(sacdmmvfs::ValidateCredentialChoice(L"Nas", L"nasuser", L"", {L"\\\\nas\\sacd"}).find(L"NAS") != std::wstring::npos);
    CHECK(sacdmmvfs::ValidateCredentialChoice(L"Nas", L"nasuser", L"secret", {L"C:\\SACD"}).find(L"UNC") != std::wstring::npos);
    CHECK(sacdmmvfs::ValidateCredentialChoice(L"Nas", L"nasuser", L"secret", {L"\\\\nas\\sacd"}).empty());
    CHECK(sacdmmvfs::ValidateWindowsAccess(L"DOMAIN\\user", L"secret", {L"\\\\nas\\sacd"}, [](const std::wstring&, const std::wstring&, const std::vector<std::wstring>&) {
              return std::wstring(L"The Windows account could not read a network folder.");
          }).find(L"could not read") != std::wstring::npos);
    CHECK(sacdmmvfs::ValidateWindowsAccess(L"DOMAIN\\user", L"secret", {L"\\\\nas\\sacd"}, [](const std::wstring&, const std::wstring&, const std::vector<std::wstring>&) {
              return std::wstring();
          }).empty());
}

TEST_CASE("a mount letter in use is rejected and an empty NTFS folder is accepted", "[installer]") {
    sacdmmvfs::MountProbe used;
    used.logical_drives = 1u << (L'S' - L'A');
    const sacdmmvfs::MountReport busy = sacdmmvfs::ValidateMountSelection(L"S:", &FixedDrive, used);
    CHECK(busy.error.find(L"already in use") != std::wstring::npos);

    sacdmmvfs::MountProbe free_probe;
    free_probe.logical_drives = 0;
    const sacdmmvfs::MountReport free_letter = sacdmmvfs::ValidateMountSelection(L"s:", &FixedDrive, free_probe);
    CHECK(free_letter.error.empty());
    CHECK(free_letter.normalized == L"S:");

    sacdmmvfs::MountProbe folder;
    folder.is_ntfs = [](const wchar_t*) { return false; };
    const sacdmmvfs::MountReport fat = sacdmmvfs::ValidateMountSelection(L"C:\\SacdMount", &FixedDrive, folder);
    CHECK(fat.error.find(L"NTFS") != std::wstring::npos);

    sacdmmvfs::MountProbe empty;
    empty.is_ntfs = [](const wchar_t*) { return true; };
    empty.directory = [](const wchar_t*) { return sacdmmvfs::DirectoryState::Empty; };
    const sacdmmvfs::MountReport accepted = sacdmmvfs::ValidateMountSelection(L"C:\\SacdMount", &FixedDrive, empty);
    CHECK(accepted.error.empty());
    CHECK(accepted.normalized == L"C:\\SacdMount");
}

TEST_CASE("volume identity is preserved, accepted as hex, and never zero", "[installer]") {
    const sacdmmvfs::VolumeIdentity existing{0xA1B2C3D4u, 42};
    const sacdmmvfs::VolumeIdentity kept = sacdmmvfs::ResolveVolumeIdentity(&existing, L"00ABCDEF", []() { return 1u; }, 99);
    CHECK(kept.serial == 0xA1B2C3D4u);
    CHECK(kept.created == 42);

    const sacdmmvfs::VolumeIdentity supplied = sacdmmvfs::ResolveVolumeIdentity(nullptr, L"0xA1B2C3D4", []() { return 1u; }, 77);
    CHECK(supplied.serial == 0xA1B2C3D4u);
    CHECK(supplied.created == 77);

    int draws = 0;
    const sacdmmvfs::VolumeIdentity generated = sacdmmvfs::ResolveVolumeIdentity(nullptr, L"", [&draws]() {
        ++draws;
        return draws == 1 ? 0u : 9u;
    }, 15);
    CHECK(generated.serial == 9u);
    CHECK_THROWS(sacdmmvfs::ResolveVolumeIdentity(nullptr, L"0", []() { return 1u; }, 15));
}

TEST_CASE("the installed config is stereo only and does not contain the password", "[installer]") {
    sacdmmvfs::ServiceConfig config = sacdmmvfs::DefaultServiceConfig();
    config.iso_roots = {L"C:\\SACD"};
    config.mount_point = L"S:";
    config.volume_serial = 0xA1B2C3D4u;
    config.volume_creation_time = 132537600000000000ull;
    config.area_mode = sacdmmvfs::AreaMode::Both;
    const std::string json = sacdmmvfs::BuildStereoConfig(config, L"nas-secret");
    CHECK(json.find("\"StereoOnly\"") != std::string::npos);
    CHECK(json.find("nas-secret") == std::string::npos);
    CHECK(json.find("SVC_PASS") == std::string::npos);
    CHECK(json.find("NAS_PASS") == std::string::npos);
    CHECK_THROWS(sacdmmvfs::BuildStereoConfig(config, L"C:\\SACD"));
}

TEST_CASE("a NAS secret round-trips and a failed share connect does not keep the password", "[installer]") {
    const std::vector<std::uint8_t> blob = sacdmmvfs::EncodeNasSecret(L"nasuser", L"p@ss");
    const auto decoded = sacdmmvfs::DecodeNasSecret(blob.data(), blob.size());
    REQUIRE(decoded.has_value());
    CHECK(decoded->first == L"nasuser");
    CHECK(decoded->second == L"p@ss");
    CHECK_FALSE(sacdmmvfs::DecodeNasSecret(blob.data(), blob.size() - 1).has_value());

    std::vector<std::wstring> seen_passwords;
    std::vector<std::wstring> connected;
    sacdmmvfs::NasConnectApi api;
    api.add = [](const wchar_t* remote, const wchar_t*, const wchar_t* password, void* context) -> std::uint32_t {
        static_cast<std::vector<std::wstring>*>(context)->push_back(password);
        return std::wstring(remote) == L"\\\\nas\\one" ? NO_ERROR : ERROR_LOGON_FAILURE;
    };
    api.cancel = [](const wchar_t*, void*) -> std::uint32_t { return NO_ERROR; };
    api.context = &seen_passwords;
    const std::wstring error = sacdmmvfs::ConnectNasRoots({L"C:\\SACD", L"\\\\nas\\one", L"\\\\nas\\two"}, L"nasuser", L"p@ss", api, connected);
    CHECK(error.find(L"\\\\nas\\two") != std::wstring::npos);
    CHECK(error.find(L"p@ss") == std::wstring::npos);
    CHECK(connected.empty());
    REQUIRE(seen_passwords.size() == 2);
}
