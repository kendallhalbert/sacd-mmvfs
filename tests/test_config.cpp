#include "core/config.hpp"
#include "core/contracts.hpp"

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <windows.h>

#include <string>

namespace {

sacdmmvfs::ServiceConfig ValidConfig() {
    sacdmmvfs::ServiceConfig config;
    config.schema_version = sacdmmvfs::kConfigSchemaVersion;
    config.iso_roots = {L"C:\\SACD", L"\\\\nas\\music\\sacd", L"C:\\SACD\\\u97F3\u697D"};
    config.mount_point = L"S:";
    config.data_dir = sacdmmvfs::DefaultDataDirectory();
    config.volume_serial = 0xA1B2C3D4u;
    config.volume_creation_time = 133000000000000000ull;
    config.area_mode = sacdmmvfs::AreaMode::Both;
    config.mch_album_suffix = "[5.1]";
    config.final_block_pad_byte = 0x00;
    config.honor_mm_timestamp_reset = true;
    config.smb_poll_interval_sec = 15;
    return config;
}

sacdmmvfs::ConfigError::Code RejectCode(const std::string& json_text) {
    try {
        sacdmmvfs::DeserializeConfig(json_text);
    } catch (const sacdmmvfs::ConfigError& error) {
        return error.code();
    }
    FAIL("expected ConfigError");
}

std::uint32_t TestDriveType(const wchar_t* root) {
    if (root == nullptr || root[0] == L'\0') {
        return DRIVE_UNKNOWN;
    }
    if (root[0] == L'Z') {
        return DRIVE_REMOTE;
    }
    if (root[0] == L'Q') {
        return DRIVE_NO_ROOT_DIR;
    }
    return DRIVE_FIXED;
}

}  // namespace

TEST_CASE("valid config round-trips through JSON", "[config]") {
    const sacdmmvfs::ServiceConfig original = ValidConfig();
    const std::string json_text = sacdmmvfs::SerializeConfig(original);
    const sacdmmvfs::ServiceConfig parsed = sacdmmvfs::DeserializeConfig(json_text);
    CHECK(parsed == original);

    const auto json = nlohmann::json::parse(json_text);
    CHECK(json.at("schema_version") == 1);
    CHECK(json.at("area_mode") == "Both");
    CHECK(json.at("final_block_pad_byte") == 0);
    CHECK(json.at("volume_serial") == 0xA1B2C3D4u);
    CHECK(json.at("volume_creation_time") == 133000000000000000ull);
}

TEST_CASE("zero volume_serial is rejected", "[config]") {
    auto json = nlohmann::json::parse(sacdmmvfs::SerializeConfig(ValidConfig()));
    json["volume_serial"] = 0;
    CHECK(RejectCode(json.dump()) == sacdmmvfs::ConfigError::Code::ZeroVolumeSerial);

    sacdmmvfs::ServiceConfig config = ValidConfig();
    config.volume_serial = 0;
    CHECK_THROWS_AS(sacdmmvfs::SerializeConfig(config), sacdmmvfs::ConfigError);
}

TEST_CASE("empty mch_album_suffix is rejected when area_mode is Both", "[config]") {
    auto json = nlohmann::json::parse(sacdmmvfs::SerializeConfig(ValidConfig()));
    json["area_mode"] = "Both";
    json["mch_album_suffix"] = "";
    CHECK(RejectCode(json.dump()) == sacdmmvfs::ConfigError::Code::EmptyMchAlbumSuffix);

    json["mch_album_suffix"] = "   ";
    CHECK(RejectCode(json.dump()) == sacdmmvfs::ConfigError::Code::EmptyMchAlbumSuffix);

    json["area_mode"] = "StereoOnly";
    json["mch_album_suffix"] = "";
    const sacdmmvfs::ServiceConfig stereo = sacdmmvfs::DeserializeConfig(json.dump());
    CHECK(stereo.area_mode == sacdmmvfs::AreaMode::StereoOnly);
    CHECK(stereo.mch_album_suffix.empty());
}

TEST_CASE("invalid final_block_pad_byte is rejected", "[config]") {
    auto json = nlohmann::json::parse(sacdmmvfs::SerializeConfig(ValidConfig()));
    for (const int pad : {1, 0x68, 0x6A, 0xFF}) {
        json["final_block_pad_byte"] = pad;
        CHECK(RejectCode(json.dump()) == sacdmmvfs::ConfigError::Code::InvalidPadByte);
    }

    json["final_block_pad_byte"] = 0x69;
    const sacdmmvfs::ServiceConfig padded = sacdmmvfs::DeserializeConfig(json.dump());
    CHECK(padded.final_block_pad_byte == 0x69);
}

TEST_CASE("schema version mismatch is rejected", "[config]") {
    auto json = nlohmann::json::parse(sacdmmvfs::SerializeConfig(ValidConfig()));
    json["schema_version"] = 2;
    CHECK(RejectCode(json.dump()) == sacdmmvfs::ConfigError::Code::SchemaVersionMismatch);

    json["schema_version"] = 0;
    CHECK(RejectCode(json.dump()) == sacdmmvfs::ConfigError::Code::SchemaVersionMismatch);

    json.erase("schema_version");
    CHECK(RejectCode(json.dump()) == sacdmmvfs::ConfigError::Code::SchemaVersionMismatch);

    sacdmmvfs::ServiceConfig config = ValidConfig();
    config.schema_version = 9;
    CHECK_THROWS_AS(sacdmmvfs::SerializeConfig(config), sacdmmvfs::ConfigError);
}

TEST_CASE("omitted optional fields use documented defaults", "[config]") {
    auto json = nlohmann::json::parse(sacdmmvfs::SerializeConfig(ValidConfig()));
    json.erase("data_dir");
    json.erase("mch_album_suffix");
    json.erase("final_block_pad_byte");
    json.erase("honor_mm_timestamp_reset");
    json.erase("smb_poll_interval_sec");

    const sacdmmvfs::ServiceConfig parsed = sacdmmvfs::DeserializeConfig(json.dump());
    CHECK(parsed.data_dir == sacdmmvfs::DefaultDataDirectory());
    CHECK(parsed.mch_album_suffix == "[5.1]");
    CHECK(parsed.final_block_pad_byte == 0x00);
    CHECK(parsed.honor_mm_timestamp_reset);
    CHECK(parsed.smb_poll_interval_sec == 15);
}

TEST_CASE("iso roots distinguish local, UNC, and mapped drives", "[config]") {
    using sacdmmvfs::ClassifyIsoRoot;
    using sacdmmvfs::IsoRootKind;

    const auto local = ClassifyIsoRoot(L"c:/SACD/", TestDriveType);
    CHECK(local.kind == IsoRootKind::Local);
    CHECK(local.normalized == L"C:\\SACD");

    const auto unc = ClassifyIsoRoot(L"//nas/music/sacd", TestDriveType);
    CHECK(unc.kind == IsoRootKind::Unc);
    CHECK(unc.normalized == L"\\\\nas\\music\\sacd");

    const auto extended_unc = ClassifyIsoRoot(L"\\\\?\\UNC\\nas\\music", TestDriveType);
    CHECK(extended_unc.kind == IsoRootKind::Unc);
    CHECK(extended_unc.normalized == L"\\\\nas\\music");

    const auto mapped = ClassifyIsoRoot(L"Z:\\isos", TestDriveType);
    CHECK(mapped.kind == IsoRootKind::InvalidMappedDrive);

    const auto missing = ClassifyIsoRoot(L"Q:\\isos", TestDriveType);
    CHECK(missing.kind == IsoRootKind::Invalid);

    CHECK(ClassifyIsoRoot(L"relative\\isos", TestDriveType).kind == IsoRootKind::Invalid);
    CHECK(ClassifyIsoRoot(L"C:relative", TestDriveType).kind == IsoRootKind::Invalid);
    CHECK(ClassifyIsoRoot(L"", TestDriveType).kind == IsoRootKind::Invalid);

    auto json = nlohmann::json::parse(sacdmmvfs::SerializeConfig(ValidConfig()));
    json["iso_roots"] = nlohmann::json::array();
    CHECK(RejectCode(json.dump()) == sacdmmvfs::ConfigError::Code::EmptyIsoRoots);

    json["iso_roots"] = nlohmann::json::array({"not-absolute"});
    CHECK(RejectCode(json.dump()) == sacdmmvfs::ConfigError::Code::InvalidIsoRoot);
}

TEST_CASE("mount point accepts a drive letter or an NTFS directory", "[config]") {
    using sacdmmvfs::ClassifyMountPoint;
    using sacdmmvfs::MountPointKind;

    const auto letter = ClassifyMountPoint(L"s:\\", TestDriveType);
    CHECK(letter.kind == MountPointKind::DriveLetter);
    CHECK(letter.normalized == L"S:");

    CHECK(ClassifyMountPoint(L"Z:", TestDriveType).kind == MountPointKind::Invalid);
    CHECK(ClassifyMountPoint(LR"(\\server\share)", TestDriveType).kind == MountPointKind::Invalid);
    CHECK(ClassifyMountPoint(L"Music\\SACD", TestDriveType).kind == MountPointKind::Invalid);

    const auto directory = ClassifyMountPoint(L"C:/Music/SACD");
    CHECK(directory.kind == MountPointKind::NtfsDirectory);
    CHECK(directory.normalized == L"C:\\Music\\SACD");
}

TEST_CASE("ffmpeg DST decoder and sqlite are available", "[deps]") {
    CHECK(sacdmmvfs::DstDecoderAvailable());
    CHECK(sacdmmvfs::SqliteLibraryVersion() > 0);
}
