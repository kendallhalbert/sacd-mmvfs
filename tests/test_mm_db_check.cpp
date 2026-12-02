#include "mm_qualify/qualify.hpp"

#include <catch2/catch_test_macros.hpp>

#include <sqlite3.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace {

void Exec(sqlite3* database, const char* sql) {
    char* error = nullptr;
    const int rc = sqlite3_exec(database, sql, nullptr, nullptr, &error);
    if (rc != SQLITE_OK) {
        const std::string message = error == nullptr ? "sqlite exec failed" : error;
        sqlite3_free(error);
        FAIL(message);
    }
}

sqlite3* OpenMemory() {
    sqlite3* database = nullptr;
    REQUIRE(sqlite3_open(":memory:", &database) == SQLITE_OK);
    return database;
}

void CreateCatalog(sqlite3* database, bool normalize_columns) {
    Exec(database, "CREATE TABLE Medias (IDMedia INTEGER PRIMARY KEY, SerialNumber INTEGER)");
    if (normalize_columns) {
        Exec(database,
             "CREATE TABLE Songs (ID INTEGER PRIMARY KEY, IDMedia INTEGER, SongTitle TEXT, Artist TEXT, Album TEXT, "
             "Rating INTEGER, SongPath TEXT, NormalizeTrack REAL, NormalizeAlbum REAL, Custom1 TEXT, DeadLink INTEGER DEFAULT 0)");
    } else {
        Exec(database,
             "CREATE TABLE Songs (ID INTEGER PRIMARY KEY, IDMedia INTEGER, SongTitle TEXT, Artist TEXT, Album TEXT, "
             "Rating INTEGER, SongPath TEXT, TrackGain REAL, AlbumGain REAL, Custom1 TEXT, DeadLink INTEGER DEFAULT 0)");
    }
    Exec(database, "CREATE TABLE Covers (ID INTEGER PRIMARY KEY, IDSong INTEGER, CoverImage BLOB)");
}

void InsertMedia(sqlite3* database, int id, std::int32_t serial) {
    sqlite3_stmt* statement = nullptr;
    REQUIRE(sqlite3_prepare_v2(database, "INSERT INTO Medias (IDMedia, SerialNumber) VALUES (?, ?)", -1, &statement, nullptr) == SQLITE_OK);
    sqlite3_bind_int(statement, 1, id);
    sqlite3_bind_int(statement, 2, serial);
    REQUIRE(sqlite3_step(statement) == SQLITE_DONE);
    sqlite3_finalize(statement);
}

void InsertSong(
    sqlite3* database,
    int id,
    const char* path,
    const char* title,
    const char* artist,
    const char* album,
    int rating,
    double track_gain,
    double album_gain,
    int dead,
    bool gains_null,
    const char* custom) {
    sqlite3_stmt* statement = nullptr;
    const char* sql =
        "INSERT INTO Songs (ID, IDMedia, SongTitle, Artist, Album, Rating, SongPath, "
        "TrackGain, AlbumGain, Custom1, DeadLink) VALUES (?,?,?,?,?,?,?,?,?,?,?)";
    REQUIRE(sqlite3_prepare_v2(database, sql, -1, &statement, nullptr) == SQLITE_OK);
    sqlite3_bind_int(statement, 1, id);
    sqlite3_bind_int(statement, 2, 1);
    sqlite3_bind_text(statement, 3, title, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(statement, 4, artist, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(statement, 5, album, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(statement, 6, rating);
    sqlite3_bind_text(statement, 7, path, -1, SQLITE_TRANSIENT);
    if (gains_null) {
        sqlite3_bind_null(statement, 8);
        sqlite3_bind_null(statement, 9);
    } else {
        sqlite3_bind_double(statement, 8, track_gain);
        sqlite3_bind_double(statement, 9, album_gain);
    }
    if (custom == nullptr) {
        sqlite3_bind_null(statement, 10);
    } else {
        sqlite3_bind_text(statement, 10, custom, -1, SQLITE_TRANSIENT);
    }
    sqlite3_bind_int(statement, 11, dead);
    REQUIRE(sqlite3_step(statement) == SQLITE_DONE);
    sqlite3_finalize(statement);
}

bool Contains(const std::vector<std::string>& failures, const char* needle) {
    for (const std::string& failure : failures) {
        if (failure.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

void PutBe32(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint32_t value) {
    bytes[offset] = static_cast<std::uint8_t>(value >> 24);
    bytes[offset + 1] = static_cast<std::uint8_t>(value >> 16);
    bytes[offset + 2] = static_cast<std::uint8_t>(value >> 8);
    bytes[offset + 3] = static_cast<std::uint8_t>(value);
}

void PutSynchsafe(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint32_t value) {
    bytes[offset] = static_cast<std::uint8_t>((value >> 21) & 0x7F);
    bytes[offset + 1] = static_cast<std::uint8_t>((value >> 14) & 0x7F);
    bytes[offset + 2] = static_cast<std::uint8_t>((value >> 7) & 0x7F);
    bytes[offset + 3] = static_cast<std::uint8_t>(value & 0x7F);
}

std::vector<std::uint8_t> Frame(int major, const char* id, const std::vector<std::uint8_t>& payload) {
    std::vector<std::uint8_t> frame(10 + payload.size());
    std::memcpy(frame.data(), id, 4);
    if (major == 4) {
        PutSynchsafe(frame, 4, static_cast<std::uint32_t>(payload.size()));
    } else {
        PutBe32(frame, 4, static_cast<std::uint32_t>(payload.size()));
    }
    if (!payload.empty()) {
        std::memcpy(frame.data() + 10, payload.data(), payload.size());
    }
    return frame;
}

std::vector<std::uint8_t> Tag(int major, const std::vector<std::uint8_t>& frames) {
    std::vector<std::uint8_t> tag(10 + frames.size());
    tag[0] = 'I';
    tag[1] = 'D';
    tag[2] = '3';
    tag[3] = static_cast<std::uint8_t>(major);
    PutSynchsafe(tag, 6, static_cast<std::uint32_t>(frames.size()));
    if (!frames.empty()) {
        std::memcpy(tag.data() + 10, frames.data(), frames.size());
    }
    return tag;
}

std::vector<std::uint8_t> Append(std::vector<std::uint8_t> left, const std::vector<std::uint8_t>& right) {
    left.insert(left.end(), right.begin(), right.end());
    return left;
}

std::vector<std::uint8_t> LatinText(const char* text) {
    std::vector<std::uint8_t> bytes{0x00};
    bytes.insert(bytes.end(), text, text + std::strlen(text));
    return bytes;
}

}  // namespace

TEST_CASE("volume serials with the high bit become MediaMonkey's signed SerialNumber", "[mm]") {
    CHECK(sacdmmvfs::SignedVolumeSerial(0xBCBBF905u) == -1128531707);
    CHECK(sacdmmvfs::SignedVolumeSerial(0x02ECDD51u) == 49077585);
    CHECK(sacdmmvfs::SignedVolumeSerial(0xA1B2C3D4u) == static_cast<std::int32_t>(0xA1B2C3D4u));
}

TEST_CASE("MM5.DB inspection rejects a missing serial, dead links, and duplicate paths", "[mm]") {
    sqlite3* database = OpenMemory();
    CreateCatalog(database, false);
    InsertMedia(database, 1, sacdmmvfs::SignedVolumeSerial(0xBCBBF905u));
    InsertSong(database, 1, ":\\Sync Album\\Stereo\\01 - Opening.dsf", "Opening", "Player", "Sync Album", 100, -6.5, -5.25, 0, false, "Live");
    InsertSong(database, 2, ":\\Sync Album\\Multichannel\\01 - Opening.dsf", "Opening", "Player", "Sync Album [5.1]", 80, -6.5, -5.25, 1, false, nullptr);

    sacdmmvfs::DbExpectations expect;
    expect.volume_serial = 0xBCBBF905u;
    expect.check_distinct_albums = true;
    sacdmmvfs::DbReport dead = sacdmmvfs::InspectDatabase(database, expect);
    CHECK_FALSE(dead.ok);
    CHECK(dead.serial_found);
    CHECK(dead.dsf_count == 2);
    CHECK(Contains(dead.failures, "dead link"));

    Exec(database, "UPDATE Songs SET DeadLink = 0");
    Exec(database, "UPDATE Songs SET SongPath = ':\\Sync Album\\Stereo\\01 - Opening.dsf' WHERE ID = 2");
    sacdmmvfs::DbReport duplicate = sacdmmvfs::InspectDatabase(database, expect);
    CHECK_FALSE(duplicate.ok);
    CHECK(Contains(duplicate.failures, "duplicate path"));

    expect.volume_serial = 1;
    sacdmmvfs::DbReport missing = sacdmmvfs::InspectDatabase(database, expect);
    CHECK_FALSE(missing.ok);
    CHECK(Contains(missing.failures, "volume serial not found"));
    sqlite3_close(database);
}

TEST_CASE("stereo and multichannel albums must use different names", "[mm]") {
    sqlite3* database = OpenMemory();
    CreateCatalog(database, false);
    InsertMedia(database, 1, sacdmmvfs::SignedVolumeSerial(0xA1B2C3D4u));
    InsertSong(database, 1, "S:\\Sync Album\\Stereo\\01 - Opening.dsf", "Opening", "Player", "Sync Album", 20, 0, 0, 0, false, nullptr);
    InsertSong(database, 2, "S:\\Sync Album\\Multichannel\\01 - Opening.dsf", "Opening", "Player", "Sync Album", 20, 0, 0, 0, false, nullptr);
    sacdmmvfs::DbExpectations expect;
    expect.volume_serial = 0xA1B2C3D4u;
    expect.check_distinct_albums = true;
    sacdmmvfs::DbReport shared = sacdmmvfs::InspectDatabase(database, expect);
    CHECK_FALSE(shared.ok);
    CHECK(Contains(shared.failures, "share a name"));

    Exec(database, "UPDATE Songs SET Album = 'Sync Album [5.1]', Rating = 100, Custom1 = 'Hall' WHERE ID = 2");
    sqlite3_stmt* cover = nullptr;
    REQUIRE(sqlite3_prepare_v2(database, "INSERT INTO Covers (IDSong, CoverImage) VALUES (1, ?)", -1, &cover, nullptr) == SQLITE_OK);
    const std::uint8_t jpeg[] = {0xFF, 0xD8, 0xFF, 0xD9};
    sqlite3_bind_blob(cover, 1, jpeg, sizeof jpeg, SQLITE_TRANSIENT);
    REQUIRE(sqlite3_step(cover) == SQLITE_DONE);
    sqlite3_finalize(cover);

    sacdmmvfs::TagExpectation tag;
    tag.song_path = ":\\Sync Album\\Stereo\\01 - Opening.dsf";
    tag.title = "Opening";
    tag.artist = "Player";
    tag.album = "Sync Album";
    tag.rating = 20;
    tag.require_cover = true;
    sacdmmvfs::TagExpectation multi;
    multi.song_path = "S:\\Sync Album\\Multichannel\\01 - Opening.dsf";
    multi.custom.emplace_back("Custom1", "Hall");
    multi.rating = 100;
    expect.tags = {tag, multi};
    sacdmmvfs::DbReport distinct = sacdmmvfs::InspectDatabase(database, expect);
    CHECK(distinct.failures.empty());
    CHECK(distinct.ok);
    sqlite3_close(database);
}

TEST_CASE("replaygain columns accept TrackGain and NormalizeTrack", "[mm]") {
    const auto run = [](bool normalize) {
        sqlite3* database = OpenMemory();
        CreateCatalog(database, normalize);
        InsertMedia(database, 1, 7);
        if (normalize) {
            Exec(database,
                 "INSERT INTO Songs (ID, IDMedia, SongTitle, Artist, Album, Rating, SongPath, NormalizeTrack, NormalizeAlbum, DeadLink) "
                 "VALUES (1, 1, 'Opening', 'Player', 'Sync Album', -1, ':\\A\\01.dsf', -6.5, -5.25, 0)");
        } else {
            InsertSong(database, 1, ":\\A\\01.dsf", "Opening", "Player", "Sync Album", -1, -6.5, -5.25, 0, false, nullptr);
        }
        std::vector<std::uint8_t> track{0x00};
        const char* track_desc = "replaygain_track_gain";
        track.insert(track.end(), track_desc, track_desc + std::strlen(track_desc));
        track.push_back(0);
        const char* track_value = "-6.50 dB";
        track.insert(track.end(), track_value, track_value + std::strlen(track_value));
        std::vector<std::uint8_t> album{0x00};
        const char* album_desc = "REPLAYGAIN_ALBUM_GAIN";
        album.insert(album.end(), album_desc, album_desc + std::strlen(album_desc));
        album.push_back(0);
        const char* album_value = "-5.25 dB";
        album.insert(album.end(), album_value, album_value + std::strlen(album_value));
        const std::vector<std::uint8_t> tag = Tag(3, Append(Frame(3, "TXXX", track), Frame(3, "TXXX", album)));
        sacdmmvfs::DbExpectations expect;
        expect.volume_serial = 7;
        expect.require_replaygain = true;
        sacdmmvfs::GainSidecar gain;
        gain.song_path = ":\\A\\01.dsf";
        gain.tag = sacdmmvfs::ParseId3(tag.data(), tag.size());
        REQUIRE(gain.tag.ok);
        expect.gains.push_back(std::move(gain));
        const sacdmmvfs::DbReport report = sacdmmvfs::InspectDatabase(database, expect);
        CHECK(report.ok);
        sqlite3_close(database);
    };
    run(false);
    run(true);
}

TEST_CASE("POPM, TXXX, COMM, and APIC parse from ID3v2.3 and ID3v2.4", "[mm]") {
    CHECK(sacdmmvfs::PopmByteToMmRating(0) == 0);
    CHECK(sacdmmvfs::PopmByteToMmRating(13) == 10);
    CHECK(sacdmmvfs::PopmByteToMmRating(1) == 20);
    CHECK(sacdmmvfs::PopmByteToMmRating(54) == 30);
    CHECK(sacdmmvfs::PopmByteToMmRating(64) == 40);
    CHECK(sacdmmvfs::PopmByteToMmRating(118) == 50);
    CHECK(sacdmmvfs::PopmByteToMmRating(128) == 60);
    CHECK(sacdmmvfs::PopmByteToMmRating(186) == 70);
    CHECK(sacdmmvfs::PopmByteToMmRating(196) == 80);
    CHECK(sacdmmvfs::PopmByteToMmRating(242) == 90);
    CHECK(sacdmmvfs::PopmByteToMmRating(255) == 100);
    CHECK_FALSE(sacdmmvfs::PopmByteToMmRating(2).has_value());

    std::vector<std::uint8_t> popm{'n', 'o', '@', 'e', 'm', 'a', 'i', 'l', 0, 255, 0, 0, 0, 1};
    std::vector<std::uint8_t> comm{0x00, 'e', 'n', 'g'};
    const char* comm_desc = "SONGS-DB_CUSTOM1";
    comm.insert(comm.end(), comm_desc, comm_desc + std::strlen(comm_desc));
    comm.push_back(0);
    const char* comm_text = "Hall";
    comm.insert(comm.end(), comm_text, comm_text + std::strlen(comm_text));
    std::vector<std::uint8_t> title{0x01, 0xFF, 0xFE, 'H', 0, 'i', 0};
    std::vector<std::uint8_t> apic{0x00};
    const char* mime = "image/jpeg";
    apic.insert(apic.end(), mime, mime + std::strlen(mime));
    apic.push_back(0);
    apic.push_back(0x03);
    apic.push_back(0);
    apic.insert(apic.end(), 200, 0xAB);

    for (const int major : {3, 4}) {
        const std::vector<std::uint8_t> tag = Tag(
            major,
            Append(Append(Append(Frame(major, "TIT2", title), Frame(major, "POPM", popm)), Frame(major, "COMM", comm)), Frame(major, "APIC", apic)));
        const sacdmmvfs::ParseResult parsed = sacdmmvfs::ParseId3(tag.data(), tag.size());
        REQUIRE(parsed.ok);
        CHECK(parsed.major == major);
        CHECK(parsed.title == "Hi");
        REQUIRE(parsed.popm.size() == 1);
        CHECK(parsed.popm[0].email == "no@email");
        CHECK(parsed.popm[0].rating_byte == 255);
        CHECK(parsed.popm[0].mm_rating == 100);
        CHECK(parsed.popm[0].counter == 1);
        REQUIRE(parsed.comm.size() == 1);
        CHECK(parsed.comm[0].language == "eng");
        CHECK(parsed.comm[0].description == "SONGS-DB_CUSTOM1");
        CHECK(parsed.comm[0].text == "Hall");
        REQUIRE(parsed.apic.size() == 1);
        CHECK(parsed.apic[0].mime == "image/jpeg");
        CHECK(parsed.apic[0].picture_type == 0x03);
        CHECK(parsed.apic[0].image_bytes == 200);
    }
}

TEST_CASE("DSF metadata_offset accounts for the sidecar length", "[mm]") {
    std::vector<std::uint8_t> header(28, 0);
    std::memcpy(header.data(), "DSD ", 4);
    const std::uint64_t audio = 1000;
    const std::uint64_t sidecar = 50;
    const std::uint64_t total = 92 + audio + sidecar;
    for (int shift = 0; shift < 8; ++shift) {
        header[static_cast<std::size_t>(0x0C + shift)] = static_cast<std::uint8_t>(total >> (8 * shift));
        header[static_cast<std::size_t>(0x14 + shift)] = static_cast<std::uint8_t>((92 + audio) >> (8 * shift));
    }
    const sacdmmvfs::DsfSidecarCheck match = sacdmmvfs::CheckDsfHeader(header.data(), header.size(), static_cast<std::size_t>(sidecar));
    CHECK(match.ok);
    CHECK(match.total_file_size == total);
    CHECK(match.metadata_offset == 92 + audio);

    header[0x14] = 0;
    header[0x15] = 0;
    header[0x16] = 0;
    header[0x17] = 0;
    header[0x18] = 0;
    header[0x19] = 0;
    header[0x1A] = 0;
    header[0x1B] = 0;
    const sacdmmvfs::DsfSidecarCheck empty = sacdmmvfs::CheckDsfHeader(header.data(), header.size(), 0);
    CHECK(empty.ok);
    const sacdmmvfs::DsfSidecarCheck rejected = sacdmmvfs::CheckDsfHeader(header.data(), header.size(), static_cast<std::size_t>(sidecar));
    CHECK_FALSE(rejected.ok);
}
