#include "core/iso_file.hpp"
#include "core/scarlet_book_parser.hpp"

#include <catch2/catch_test_macros.hpp>

#include <windows.h>

#include <cstring>
#include <string>
#include <vector>

namespace {

void Place(std::vector<std::uint8_t>& image, std::uint64_t offset, const void* data, std::size_t size) {
    if (image.size() < offset + size) {
        image.resize(static_cast<std::size_t>(offset + size));
    }
    std::memcpy(image.data() + static_cast<std::size_t>(offset), data, size);
}

void Put8(std::vector<std::uint8_t>& image, std::uint64_t offset, std::uint8_t value) {
    Place(image, offset, &value, 1);
}

void PutBe16(std::vector<std::uint8_t>& image, std::uint64_t offset, std::uint16_t value) {
    const std::uint8_t bytes[2] = {static_cast<std::uint8_t>(value >> 8), static_cast<std::uint8_t>(value)};
    Place(image, offset, bytes, 2);
}

void PutBe32(std::vector<std::uint8_t>& image, std::uint64_t offset, std::uint32_t value) {
    const std::uint8_t bytes[4] = {
        static_cast<std::uint8_t>(value >> 24),
        static_cast<std::uint8_t>(value >> 16),
        static_cast<std::uint8_t>(value >> 8),
        static_cast<std::uint8_t>(value),
    };
    Place(image, offset, bytes, 4);
}

std::uint64_t Sector(std::uint32_t lsn, std::uint32_t sector_size = 2048, std::uint32_t sector_offset = 0) {
    return static_cast<std::uint64_t>(lsn) * sector_size + sector_offset;
}

std::vector<std::uint8_t> RichImage() {
    std::vector<std::uint8_t> image((520u + 7u) * 2048u);
    const std::uint64_t master = Sector(510);
    Place(image, master, "SACDMTOC", 8);
    Put8(image, master + 0x008, 1);
    Put8(image, master + 0x009, 20);
    PutBe16(image, master + 0x010, 2);
    PutBe16(image, master + 0x012, 1);
    Place(image, master + 0x018, "ABC123          ", 16);
    Put8(image, master + 0x028, 0x12);
    Put8(image, master + 0x02B, 0x34);
    PutBe32(image, master + 0x040, 520);
    PutBe32(image, master + 0x044, 0);
    Put8(image, master + 0x050, 0x80);
    PutBe16(image, master + 0x054, 7);
    Place(image, master + 0x058, "DISC99          ", 16);
    PutBe16(image, master + 0x078, 2020);
    Put8(image, master + 0x07A, 5);
    Put8(image, master + 0x07B, 6);
    Put8(image, master + 0x080, 1);
    Place(image, master + 0x088, "en", 2);
    Put8(image, master + 0x08A, 2);

    const std::uint64_t text = Sector(511);
    Place(image, text, "SACDText", 8);
    PutBe16(image, text + 0x010, 0x030);
    const std::uint8_t title[] = {'C', 'a', 'f', 0xE9, 0x00};
    Place(image, text + 0x030, title, sizeof(title));

    const std::uint64_t area = Sector(520);
    Place(image, area, "TWOCHTOC", 8);
    Put8(image, area + 0x008, 1);
    Put8(image, area + 0x009, 20);
    PutBe16(image, area + 0x00A, 7);
    PutBe32(image, area + 0x010, 0x00100000);
    Put8(image, area + 0x014, 0x04);
    Put8(image, area + 0x015, 2);
    Put8(image, area + 0x020, 2);
    Put8(image, area + 0x021, static_cast<std::uint8_t>((1u << 3) | 0x02));
    Put8(image, area + 0x040, 10);
    Put8(image, area + 0x041, 2);
    Put8(image, area + 0x042, 3);
    Put8(image, area + 0x045, 1);
    PutBe32(image, area + 0x048, 1000);
    PutBe32(image, area + 0x04C, 1014);
    Place(image, area + 0x058, "fr", 2);
    Put8(image, area + 0x05A, 2);
    Place(image, area + 0x05C, "en", 2);
    Put8(image, area + 0x05E, 2);
    PutBe16(image, area + 0x090, 0x100);
    PutBe16(image, area + 0x092, 0x110);
    Place(image, area + 0x100, "Area", 5);
    Place(image, area + 0x110, "Copy", 5);

    const std::uint64_t trl1 = Sector(521);
    Place(image, trl1, "SACDTRL1", 8);
    PutBe32(image, trl1 + 0x008, 1000);
    PutBe32(image, trl1 + 0x404, 14);

    const std::uint64_t trl2 = Sector(522);
    Place(image, trl2, "SACDTRL2", 8);
    Put8(image, trl2 + 0x008, 1);
    Put8(image, trl2 + 0x009, 2);
    Put8(image, trl2 + 0x00A, 3);
    Put8(image, trl2 + 0x404, 0);
    Put8(image, trl2 + 0x405, 2);
    Put8(image, trl2 + 0x406, 3);

    const std::uint64_t igl = Sector(523);
    Place(image, igl, "SACD_IGL", 8);
    Place(image, igl + 0x008, "USABC2400001", 12);
    Put8(image, igl + 0xC00, 9);
    Put8(image, igl + 0xC03, 8);

    const std::uint64_t french = Sector(525);
    Place(image, french, "SACDTTxt", 8);
    PutBe16(image, french + 0x008, 16);
    Put8(image, french + 16, 1);
    Put8(image, french + 20, 0x01);
    Put8(image, french + 21, 0x20);
    Place(image, french + 22, "Bonjour", 8);

    const std::uint64_t english = Sector(526);
    Place(image, english, "SACDTTxt", 8);
    PutBe16(image, english + 0x008, 16);
    Put8(image, english + 16, 1);
    Put8(image, english + 20, 0x01);
    Put8(image, english + 21, 0x20);
    Place(image, english + 22, "Hello", 6);
    return image;
}

void PutTextItem(std::vector<std::uint8_t>& image, std::uint64_t offset, const char* text) {
    Put8(image, offset, 1);
    Put8(image, offset + 4, 0x01);
    Put8(image, offset + 5, 0x20);
    Place(image, offset + 6, text, std::strlen(text) + 1);
}

// One SACDTTxt block, two locales. Channel 1 has no text for track 1.
// English track 1 text starts at byte 4096. Track 2 text stays on channel 1.
std::vector<std::uint8_t> MatrixTextImage() {
    std::vector<std::uint8_t> image;
    const std::uint64_t master = Sector(510);
    Place(image, master, "SACDMTOC", 8);
    Put8(image, master + 0x008, 1);
    Put8(image, master + 0x009, 20);
    PutBe32(image, master + 0x040, 520);
    PutBe16(image, master + 0x054, 5);

    const std::uint64_t area = Sector(520);
    Place(image, area, "MULCHTOC", 8);
    Put8(image, area + 0x008, 1);
    Put8(image, area + 0x009, 20);
    PutBe16(image, area + 0x00A, 5);
    Put8(image, area + 0x014, 0x04);
    Put8(image, area + 0x020, 6);
    Put8(image, area + 0x045, 2);
    Place(image, area + 0x058, "ja", 2);
    Put8(image, area + 0x05A, 2);
    Place(image, area + 0x05C, "en", 2);
    Put8(image, area + 0x05E, 2);

    const std::uint64_t text = Sector(522);
    Place(image, text, "SACDTTxt", 8);
    PutBe16(image, text + 8, 0);
    PutBe16(image, text + 10, 32);
    PutBe16(image, text + 12, 4096);
    PutBe16(image, text + 14, 0);
    PutTextItem(image, text + 32, "Second");
    PutTextItem(image, text + 4096, "Opening");
    if (image.size() < 525u * 2048u) {
        image.resize(525u * 2048u);
    }
    return image;
}

}  // namespace

TEST_CASE("scarlet book parser reads master text, area tables, and english track text", "[scarlet]") {
    const auto image = RichImage();
    sacdmmvfs::MemoryIso iso(image);
    const sacdmmvfs::Disc disc = sacdmmvfs::ParseScarletBook(iso, L"C:\\disc.iso");
    CHECK(disc.sector_size == 2048);
    CHECK(disc.sector_offset == 0);
    CHECK(disc.version.major == 1);
    CHECK(disc.version.minor == 20);
    CHECK(disc.album_set_size == 2);
    CHECK(disc.album_sequence_number == 1);
    CHECK(disc.album_catalog_number == "ABC123");
    CHECK(disc.disc_catalog_number == "DISC99");
    CHECK(disc.hybrid);
    CHECK(disc.album_genres[0].category == 0x12);
    CHECK(disc.album_genres[0].genre == 0x34);
    CHECK(disc.disc_date_year == 2020);
    CHECK(disc.disc_date_month == 5);
    CHECK(disc.disc_date_day == 6);
    CHECK(disc.text.album_title == "Caf\xC3\xA9");
    REQUIRE(disc.stereo.has_value());
    CHECK_FALSE(disc.multichannel.has_value());
    const sacdmmvfs::Area& area = *disc.stereo;
    CHECK(area.channel_count == 2);
    CHECK(area.frame_format == sacdmmvfs::FrameFormat::Dsd3In14);
    CHECK(area.sample_frequency == 0x04);
    CHECK(area.loudspeaker_config == 1);
    CHECK(area.extra_settings == 2);
    CHECK(area.description == "Area");
    CHECK(area.copyright == "Copy");
    CHECK(area.track_start_lsn == 1000);
    CHECK(area.track_end_lsn == 1014);
    REQUIRE(area.tracks.size() == 1);
    CHECK(area.tracks[0].number == 1);
    CHECK(area.tracks[0].start_lsn == 1000);
    CHECK(area.tracks[0].length_lsn == 14);
    CHECK(area.tracks[0].start_frame == (62u * 75u) + 3u);
    CHECK(area.tracks[0].frame_count == 153u);
    CHECK(area.tracks[0].isrc.country == "US");
    CHECK(area.tracks[0].isrc.owner == "ABC");
    CHECK(area.tracks[0].isrc.year == "24");
    CHECK(area.tracks[0].isrc.designation == "00001");
    CHECK(area.tracks[0].genre.category == 9);
    CHECK(area.tracks[0].genre.genre == 8);
    CHECK(area.tracks[0].text.title == "Hello");

    wchar_t temp_dir[MAX_PATH] = {};
    REQUIRE(GetTempPathW(MAX_PATH, temp_dir) != 0);
    const std::wstring path = std::wstring(temp_dir) + L"sacd-mmvfs-sprint1.iso";
    struct RemoveFile {
        std::wstring path;
        ~RemoveFile() { DeleteFileW(path.c_str()); }
    } remove{path};
    HANDLE handle = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
    REQUIRE(handle != INVALID_HANDLE_VALUE);
    DWORD written = 0;
    REQUIRE(WriteFile(handle, image.data(), static_cast<DWORD>(image.size()), &written, nullptr) != FALSE);
    REQUIRE(written == image.size());
    CloseHandle(handle);
    sacdmmvfs::FileIso file(path);
    const sacdmmvfs::Disc from_file = sacdmmvfs::ParseScarletBook(file, path);
    CHECK(from_file.sector_size == disc.sector_size);
    CHECK(from_file.text.album_title == disc.text.album_title);
    REQUIRE(from_file.stereo.has_value());
    CHECK(from_file.stereo->tracks[0].text.title == "Hello");
    CHECK(from_file.stereo->tracks[0].start_lsn == 1000);
}

TEST_CASE("multichannel track 1 uses the English text channel when channel 1 is empty", "[scarlet]") {
    const auto image = MatrixTextImage();
    sacdmmvfs::MemoryIso iso(image);
    const sacdmmvfs::Disc disc = sacdmmvfs::ParseScarletBook(iso, L"C:\\disc.iso");
    REQUIRE(disc.multichannel.has_value());
    REQUIRE(disc.multichannel->tracks.size() == 2);
    CHECK(disc.multichannel->tracks[0].text.title == "Opening");
    CHECK(disc.multichannel->tracks[1].text.title == "Second");
}

TEST_CASE("sector size 2064 is detected from the subchannel offset", "[scarlet]") {
    const std::uint64_t master = Sector(510, 2064, 12);
    std::vector<std::uint8_t> image(static_cast<std::size_t>(master + 2048));
    Place(image, master, "SACDMTOC", 8);
    sacdmmvfs::MemoryIso iso(image);
    const sacdmmvfs::Disc disc = sacdmmvfs::ParseScarletBook(iso);
    CHECK(disc.sector_size == 2064);
    CHECK(disc.sector_offset == 12);
    CHECK_FALSE(disc.stereo.has_value());
    CHECK_FALSE(disc.multichannel.has_value());
}

TEST_CASE("area TOC falls back to the backup start LSN", "[scarlet]") {
    std::vector<std::uint8_t> image((611u) * 2048u);
    const std::uint64_t master = Sector(510);
    Place(image, master, "SACDMTOC", 8);
    PutBe32(image, master + 0x040, 600);
    PutBe32(image, master + 0x044, 610);
    PutBe16(image, master + 0x054, 1);
    const std::uint64_t backup = Sector(610);
    Place(image, backup, "MULCHTOC", 8);
    PutBe16(image, backup + 0x00A, 1);
    Put8(image, backup + 0x014, 0x04);
    Put8(image, backup + 0x015, 0);
    Put8(image, backup + 0x020, 6);
    sacdmmvfs::MemoryIso iso(image);
    const sacdmmvfs::Disc disc = sacdmmvfs::ParseScarletBook(iso);
    CHECK_FALSE(disc.stereo.has_value());
    REQUIRE(disc.multichannel.has_value());
    CHECK(disc.multichannel->channel_count == 6);
    CHECK(disc.multichannel->frame_format == sacdmmvfs::FrameFormat::Dst);
    CHECK(disc.multichannel->tracks.empty());
}

TEST_CASE("an image without SACDMTOC is rejected", "[scarlet]") {
    std::vector<std::uint8_t> image(520u * 2048u);
    sacdmmvfs::MemoryIso iso(image);
    CHECK_THROWS_AS(sacdmmvfs::ParseScarletBook(iso), sacdmmvfs::ScarletBookError);
}
