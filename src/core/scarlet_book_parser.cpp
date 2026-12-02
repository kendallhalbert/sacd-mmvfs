#include "core/scarlet_book_parser.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cstring>
#include <utility>

namespace sacdmmvfs {
namespace {

std::uint16_t Be16(const std::uint8_t* data) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[0]) << 8) | data[1]);
}

std::uint32_t Be32(const std::uint8_t* data) {
    return (static_cast<std::uint32_t>(data[0]) << 24) | (static_cast<std::uint32_t>(data[1]) << 16) |
           (static_cast<std::uint32_t>(data[2]) << 8) | data[3];
}

bool HasSignature(const std::uint8_t* data, std::size_t size, const char* signature) {
    return size >= 8 && std::memcmp(data, signature, 8) == 0;
}

std::uint32_t CodePageFor(std::uint8_t character_set) {
    switch (character_set & 0x07) {
    case 1:
        return 20127;
    case 3:
        return 932;
    case 4:
        return 949;
    case 5:
        return 936;
    case 6:
        return 950;
    case 0:
    case 2:
    case 7:
    default:
        return 28591;
    }
}

std::string DecodeBytes(const std::uint8_t* data, std::size_t length, std::uint8_t character_set) {
    if (length == 0) {
        return {};
    }
    const UINT code_page = CodePageFor(character_set);
    DWORD flags = MB_ERR_INVALID_CHARS;
    if (code_page == 932 || code_page == 936 || code_page == 949 || code_page == 950) {
        flags = 0;
    }
    int wide_count = MultiByteToWideChar(
        code_page, flags, reinterpret_cast<const char*>(data), static_cast<int>(length), nullptr, 0);
    if (wide_count <= 0 && flags != 0) {
        wide_count = MultiByteToWideChar(
            code_page, 0, reinterpret_cast<const char*>(data), static_cast<int>(length), nullptr, 0);
    }
    if (wide_count <= 0) {
        return {};
    }
    std::wstring wide(static_cast<std::size_t>(wide_count), L'\0');
    if (MultiByteToWideChar(code_page, 0, reinterpret_cast<const char*>(data), static_cast<int>(length), wide.data(), wide_count) != wide_count) {
        return {};
    }
    const int utf8_count = WideCharToMultiByte(CP_UTF8, 0, wide.data(), wide_count, nullptr, 0, nullptr, nullptr);
    if (utf8_count <= 0) {
        return {};
    }
    std::string utf8(static_cast<std::size_t>(utf8_count), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), wide_count, utf8.data(), utf8_count, nullptr, nullptr);
    return utf8;
}

std::string ReadTerminated(const std::uint8_t* base, std::size_t size, std::size_t position, std::uint8_t character_set) {
    if (position == 0 || position >= size) {
        return {};
    }
    std::size_t end = position;
    while (end < size && base[end] != 0) {
        ++end;
    }
    return DecodeBytes(base + position, end - position, character_set);
}

std::string ReadPaddedAscii(const std::uint8_t* data, std::size_t size) {
    std::size_t length = 0;
    while (length < size && data[length] != 0) {
        ++length;
    }
    while (length > 0 && data[length - 1] == ' ') {
        --length;
    }
    return std::string(reinterpret_cast<const char*>(data), length);
}

Genre ReadGenre(const std::uint8_t* data) {
    Genre genre;
    genre.category = data[0];
    genre.genre = data[3];
    return genre;
}

Locale ReadLocale(const std::uint8_t* data) {
    Locale locale;
    if (data[0] != 0 || data[1] != 0) {
        locale.language_code.assign(reinterpret_cast<const char*>(data), 2);
    }
    locale.character_set = data[2];
    return locale;
}

Isrc ReadIsrc(const std::uint8_t* data) {
    bool present = false;
    for (int index = 0; index < 12; ++index) {
        if (data[index] != 0 && data[index] != ' ') {
            present = true;
            break;
        }
    }
    Isrc isrc;
    if (!present) {
        return isrc;
    }
    isrc.country.assign(reinterpret_cast<const char*>(data), 2);
    isrc.owner.assign(reinterpret_cast<const char*>(data + 2), 3);
    isrc.year.assign(reinterpret_cast<const char*>(data + 5), 2);
    isrc.designation.assign(reinterpret_cast<const char*>(data + 7), 5);
    return isrc;
}

std::vector<std::uint8_t> ReadLogicalSector(const IsoRandomAccess& iso, std::uint32_t sector_size, std::uint32_t sector_offset, std::uint32_t lsn) {
    const std::uint64_t offset = static_cast<std::uint64_t>(lsn) * sector_size + sector_offset;
    if (offset + kSacdLsnSize > iso.Size()) {
        throw ScarletBookError("logical sector is outside the ISO");
    }
    std::vector<std::uint8_t> sector(kSacdLsnSize);
    iso.ReadAt(offset, sector);
    return sector;
}

bool SignatureAt(const IsoRandomAccess& iso, std::uint64_t offset, const char* signature) {
    if (offset + 8 > iso.Size()) {
        return false;
    }
    std::uint8_t bytes[8] = {};
    iso.ReadAt(offset, bytes);
    return std::memcmp(bytes, signature, 8) == 0;
}

void ParseMasterText(Disc& disc, const IsoRandomAccess& iso, std::uint32_t sector_size, std::uint32_t sector_offset) {
    if (disc.locales.empty()) {
        return;
    }
    const std::uint8_t text_count = static_cast<std::uint8_t>(std::min<std::size_t>(disc.locales.size(), 8));
    int chosen = 0;
    for (int index = 0; index < text_count; ++index) {
        if (disc.locales[static_cast<std::size_t>(index)].language_code == "en") {
            chosen = index;
            break;
        }
    }
    const auto sector = ReadLogicalSector(iso, sector_size, sector_offset, kMasterTocLsn + 1u + static_cast<std::uint32_t>(chosen));
    if (!HasSignature(sector.data(), sector.size(), "SACDText")) {
        return;
    }
    const std::uint8_t charset = disc.locales[static_cast<std::size_t>(chosen)].character_set;
    const std::uint16_t positions[16] = {
        Be16(sector.data() + 0x010), Be16(sector.data() + 0x012), Be16(sector.data() + 0x014), Be16(sector.data() + 0x016),
        Be16(sector.data() + 0x018), Be16(sector.data() + 0x01A), Be16(sector.data() + 0x01C), Be16(sector.data() + 0x01E),
        Be16(sector.data() + 0x020), Be16(sector.data() + 0x022), Be16(sector.data() + 0x024), Be16(sector.data() + 0x026),
        Be16(sector.data() + 0x028), Be16(sector.data() + 0x02A), Be16(sector.data() + 0x02C), Be16(sector.data() + 0x02E),
    };
    std::string* fields[16] = {
        &disc.text.album_title, &disc.text.album_artist, &disc.text.album_publisher, &disc.text.album_copyright,
        &disc.text.album_title_phonetic, &disc.text.album_artist_phonetic, &disc.text.album_publisher_phonetic, &disc.text.album_copyright_phonetic,
        &disc.text.disc_title, &disc.text.disc_artist, &disc.text.disc_publisher, &disc.text.disc_copyright,
        &disc.text.disc_title_phonetic, &disc.text.disc_artist_phonetic, &disc.text.disc_publisher_phonetic, &disc.text.disc_copyright_phonetic,
    };
    for (int index = 0; index < 16; ++index) {
        *fields[index] = ReadTerminated(sector.data(), sector.size(), positions[index], charset);
    }
}

void AssignTrackText(TrackText& text, std::uint8_t type, std::string value) {
    switch (type) {
    case 0x01:
        text.title = std::move(value);
        break;
    case 0x02:
        text.performer = std::move(value);
        break;
    case 0x03:
        text.songwriter = std::move(value);
        break;
    case 0x04:
        text.composer = std::move(value);
        break;
    case 0x05:
        text.arranger = std::move(value);
        break;
    case 0x06:
        text.message = std::move(value);
        break;
    case 0x07:
        text.extra_message = std::move(value);
        break;
    case 0x81:
        text.title_phonetic = std::move(value);
        break;
    case 0x82:
        text.performer_phonetic = std::move(value);
        break;
    case 0x83:
        text.songwriter_phonetic = std::move(value);
        break;
    case 0x84:
        text.composer_phonetic = std::move(value);
        break;
    case 0x85:
        text.arranger_phonetic = std::move(value);
        break;
    case 0x86:
        text.message_phonetic = std::move(value);
        break;
    case 0x87:
        text.extra_message_phonetic = std::move(value);
        break;
    default:
        break;
    }
}

bool IsEnglish(const std::string& code) {
    return code.size() == 2 && (code[0] == 'e' || code[0] == 'E') && (code[1] == 'n' || code[1] == 'N');
}

void ApplyTextItems(
    Track& track,
    const std::uint8_t* block,
    std::size_t block_size,
    std::uint16_t position,
    std::uint8_t character_set) {
    if (position == 0 || static_cast<std::size_t>(position) + 4 > block_size) {
        return;
    }
    const std::uint8_t amount = block[position];
    std::size_t cursor = static_cast<std::size_t>(position) + 4;
    for (std::uint8_t item = 0; item < amount && cursor + 2 <= block_size; ++item) {
        const std::uint8_t type = block[cursor];
        cursor += 2;
        if (cursor >= block_size) {
            break;
        }
        const std::size_t start = cursor;
        while (cursor < block_size && block[cursor] != 0) {
            ++cursor;
        }
        AssignTrackText(track.text, type, DecodeBytes(block + start, cursor - start, character_set));
        while (cursor < block_size && block[cursor] == 0) {
            ++cursor;
        }
    }
}

// One SACDTTxt sector per language: the selected sector is a single row of track pointers.
void ParseTrackTextRow(Area& area, const std::uint8_t* block, std::size_t block_size, std::uint8_t character_set) {
    if (block_size < 8 || !HasSignature(block, block_size, "SACDTTxt")) {
        return;
    }
    const std::size_t track_count = area.tracks.size();
    if (8 + track_count * 2 > block_size) {
        return;
    }
    for (std::size_t track = 0; track < track_count; ++track) {
        ApplyTextItems(area.tracks[track], block, block_size, Be16(block + 8 + track * 2), character_set);
    }
}

// One SACDTTxt block holds every text channel. Pointers are channel-major, then track.
// The first real item starts at byte 4096. A zero pointer means that channel has no text for the track.
void ParseTrackTextMatrix(Area& area, const std::uint8_t* block, std::size_t block_size, std::uint8_t fallback_charset) {
    if (block_size < 8 || !HasSignature(block, block_size, "SACDTTxt")) {
        return;
    }
    const std::size_t track_count = area.tracks.size();
    if (track_count == 0) {
        return;
    }
    const std::size_t channels = area.languages.empty() ? 1 : area.languages.size();
    const auto pointer_at = [&](std::size_t channel, std::size_t track) -> std::uint16_t {
        const std::size_t offset = 8 + (channel * track_count + track) * 2;
        if (offset >= 4096 || offset + 2 > block_size) {
            return 0;
        }
        return Be16(block + offset);
    };
    const auto charset_for = [&](std::size_t channel) -> std::uint8_t {
        if (channel < area.languages.size()) {
            return area.languages[channel].character_set;
        }
        return fallback_charset;
    };
    std::size_t preferred = 0;
    for (std::size_t channel = 0; channel < channels && channel < area.languages.size(); ++channel) {
        if (IsEnglish(area.languages[channel].language_code)) {
            preferred = channel;
            break;
        }
    }
    for (std::size_t track = 0; track < track_count; ++track) {
        std::size_t chosen = preferred;
        std::uint16_t position = pointer_at(chosen, track);
        if (position == 0) {
            for (std::size_t channel = 0; channel < channels; ++channel) {
                const std::uint16_t candidate = pointer_at(channel, track);
                if (candidate != 0) {
                    chosen = channel;
                    position = candidate;
                    break;
                }
            }
        }
        ApplyTextItems(area.tracks[track], block, block_size, position, charset_for(chosen));
    }
}

void ParseAreaTables(Area& area, const std::vector<std::uint8_t>& toc, std::uint8_t text_charset) {
    const std::size_t sector_count = toc.size() / kSacdLsnSize;
    bool text_seen = false;
    for (std::size_t sector = 1; sector < sector_count;) {
        const std::uint8_t* pointer = toc.data() + sector * kSacdLsnSize;
        if (HasSignature(pointer, kSacdLsnSize, "SACDTRL1")) {
            for (std::size_t track = 0; track < area.tracks.size(); ++track) {
                area.tracks[track].start_lsn = Be32(pointer + 0x008 + track * 4);
                area.tracks[track].length_lsn = Be32(pointer + 0x404 + track * 4);
            }
            ++sector;
        } else if (HasSignature(pointer, kSacdLsnSize, "SACDTRL2")) {
            for (std::size_t track = 0; track < area.tracks.size(); ++track) {
                const std::uint8_t* start = pointer + 0x008 + track * 4;
                const std::uint8_t* duration = pointer + 0x404 + track * 4;
                area.tracks[track].start = SacdTime{start[0], start[1], start[2]};
                area.tracks[track].duration = SacdTime{duration[0], duration[1], duration[2]};
                area.tracks[track].start_frame = FrameIndex(start[0], start[1], start[2]);
                area.tracks[track].frame_count = FrameIndex(duration[0], duration[1], duration[2]);
            }
            ++sector;
        } else if (HasSignature(pointer, kSacdLsnSize, "SACD_IGL") && sector + 1 < sector_count) {
            std::vector<std::uint8_t> table(kSacdLsnSize * 2);
            std::memcpy(table.data(), pointer, kSacdLsnSize);
            std::memcpy(table.data() + kSacdLsnSize, toc.data() + (sector + 1) * kSacdLsnSize, kSacdLsnSize);
            for (std::size_t track = 0; track < area.tracks.size(); ++track) {
                area.tracks[track].isrc = ReadIsrc(table.data() + 0x008 + track * 12);
                area.tracks[track].genre = ReadGenre(table.data() + 0xC00 + track * 4);
            }
            sector += 2;
        } else if (HasSignature(pointer, kSacdLsnSize, "SACDTTxt")) {
            text_seen = true;
            ++sector;
        } else {
            ++sector;
        }
    }
    if (!text_seen) {
        return;
    }
    std::vector<std::size_t> text_sectors;
    for (std::size_t sector = 1; sector < sector_count; ++sector) {
        if (HasSignature(toc.data() + sector * kSacdLsnSize, kSacdLsnSize, "SACDTTxt")) {
            text_sectors.push_back(sector);
        }
    }
    if (text_sectors.empty()) {
        return;
    }
    if (text_sectors.size() > 1) {
        int ordinal = 0;
        std::size_t chosen_sector = text_sectors.front();
        std::uint8_t chosen_charset = text_charset;
        for (std::size_t sector : text_sectors) {
            if (ordinal < static_cast<int>(area.languages.size())) {
                const Locale& language = area.languages[static_cast<std::size_t>(ordinal)];
                if (ordinal == 0) {
                    chosen_sector = sector;
                    chosen_charset = language.character_set;
                }
                if (IsEnglish(language.language_code)) {
                    chosen_sector = sector;
                    chosen_charset = language.character_set;
                    break;
                }
            }
            ++ordinal;
        }
        ParseTrackTextRow(
            area, toc.data() + chosen_sector * kSacdLsnSize, toc.size() - chosen_sector * kSacdLsnSize, chosen_charset);
        return;
    }
    const std::size_t chosen_sector = text_sectors.front();
    ParseTrackTextMatrix(
        area, toc.data() + chosen_sector * kSacdLsnSize, toc.size() - chosen_sector * kSacdLsnSize, text_charset);
}

Area ParseArea(const IsoRandomAccess& iso, std::uint32_t sector_size, std::uint32_t sector_offset, std::uint32_t start_lsn, std::uint16_t sector_count, AreaType type) {
    if (sector_count == 0 || sector_count > 512) {
        throw ScarletBookError("area TOC size is invalid");
    }
    std::vector<std::uint8_t> toc(static_cast<std::size_t>(sector_count) * kSacdLsnSize);
    for (std::uint16_t index = 0; index < sector_count; ++index) {
        const auto sector = ReadLogicalSector(iso, sector_size, sector_offset, start_lsn + index);
        std::memcpy(toc.data() + static_cast<std::size_t>(index) * kSacdLsnSize, sector.data(), kSacdLsnSize);
    }
    const char* expected = type == AreaType::Stereo ? "TWOCHTOC" : "MULCHTOC";
    if (!HasSignature(toc.data(), toc.size(), expected)) {
        throw ScarletBookError(type == AreaType::Stereo ? "area TOC is not TWOCHTOC" : "area TOC is not MULCHTOC");
    }
    const std::uint16_t declared = Be16(toc.data() + 0x00A);
    if (declared >= 1 && declared <= 512 && declared != sector_count) {
        return ParseArea(iso, sector_size, sector_offset, start_lsn, declared, type);
    }

    Area area;
    area.type = type;
    area.version = Version{toc[0x008], toc[0x009]};
    area.max_byte_rate = Be32(toc.data() + 0x010);
    area.sample_frequency = toc[0x014];
    const std::uint8_t format = static_cast<std::uint8_t>(toc[0x015] & 0x0F);
    if (format == kFrameFormatDsd3In14) {
        area.frame_format = FrameFormat::Dsd3In14;
    } else if (format == kFrameFormatDsd3In16) {
        area.frame_format = FrameFormat::Dsd3In16;
    } else {
        area.frame_format = FrameFormat::Dst;
    }
    area.channel_count = toc[0x020];
    area.loudspeaker_config = static_cast<std::uint8_t>((toc[0x021] >> 3) & 0x1F);
    area.extra_settings = static_cast<std::uint8_t>(toc[0x021] & 0x07);
    area.total_playtime = SacdTime{toc[0x040], toc[0x041], toc[0x042]};
    area.track_start_lsn = Be32(toc.data() + 0x048);
    area.track_end_lsn = Be32(toc.data() + 0x04C);
    const std::uint8_t track_count = toc[0x045];
    area.tracks.resize(track_count);
    for (std::uint8_t track = 0; track < track_count; ++track) {
        area.tracks[track].number = static_cast<std::uint8_t>(track + 1);
    }
    for (int index = 0; index < 10; ++index) {
        Locale locale = ReadLocale(toc.data() + 0x058 + index * 4);
        if (!locale.language_code.empty() || locale.character_set != 0) {
            area.languages.push_back(std::move(locale));
        }
    }
    const std::uint8_t charset = area.languages.empty() ? 0 : area.languages[0].character_set;
    area.description = ReadTerminated(toc.data(), kSacdLsnSize, Be16(toc.data() + 0x090), charset);
    area.copyright = ReadTerminated(toc.data(), kSacdLsnSize, Be16(toc.data() + 0x092), charset);
    ParseAreaTables(area, toc, charset);
    return area;
}

bool AreaSignatureOk(const IsoRandomAccess& iso, std::uint32_t sector_size, std::uint32_t sector_offset, std::uint32_t lsn, const char* signature) {
    if (lsn == 0) {
        return false;
    }
    try {
        const auto sector = ReadLogicalSector(iso, sector_size, sector_offset, lsn);
        return HasSignature(sector.data(), sector.size(), signature);
    } catch (const ScarletBookError&) {
        return false;
    }
}

}  // namespace

Disc ParseScarletBook(const IsoRandomAccess& iso, std::wstring source_path) {
    std::uint32_t sector_size = 0;
    std::uint32_t sector_offset = 0;
    if (SignatureAt(iso, static_cast<std::uint64_t>(kMasterTocLsn) * kSacdLsnSize, "SACDMTOC")) {
        sector_size = kSacdLsnSize;
        sector_offset = 0;
    } else if (SignatureAt(iso, static_cast<std::uint64_t>(kMasterTocLsn) * kSacdPsnSize + 12, "SACDMTOC")) {
        sector_size = kSacdPsnSize;
        sector_offset = 12;
    } else {
        throw ScarletBookError("image is not a Scarlet Book ISO");
    }

    const auto master = ReadLogicalSector(iso, sector_size, sector_offset, kMasterTocLsn);
    Disc disc;
    disc.source_path = std::move(source_path);
    disc.sector_size = sector_size;
    disc.sector_offset = sector_offset;
    disc.version = Version{master[0x008], master[0x009]};
    disc.album_set_size = Be16(master.data() + 0x010);
    disc.album_sequence_number = Be16(master.data() + 0x012);
    disc.album_catalog_number = ReadPaddedAscii(master.data() + 0x018, 16);
    for (int index = 0; index < 4; ++index) {
        disc.album_genres[static_cast<std::size_t>(index)] = ReadGenre(master.data() + 0x028 + index * 4);
    }
    const std::uint32_t area1_start = Be32(master.data() + 0x040);
    const std::uint32_t area1_backup = Be32(master.data() + 0x044);
    const std::uint32_t area2_start = Be32(master.data() + 0x048);
    const std::uint32_t area2_backup = Be32(master.data() + 0x04C);
    disc.hybrid = ((master[0x050] >> 7) & 0x01) != 0;
    const std::uint16_t area1_size = Be16(master.data() + 0x054);
    const std::uint16_t area2_size = Be16(master.data() + 0x056);
    disc.disc_catalog_number = ReadPaddedAscii(master.data() + 0x058, 16);
    for (int index = 0; index < 4; ++index) {
        disc.disc_genres[static_cast<std::size_t>(index)] = ReadGenre(master.data() + 0x068 + index * 4);
    }
    disc.disc_date_year = Be16(master.data() + 0x078);
    disc.disc_date_month = master[0x07A];
    disc.disc_date_day = master[0x07B];
    const std::uint8_t text_count = master[0x080] > 8 ? 8 : master[0x080];
    for (std::uint8_t index = 0; index < 8; ++index) {
        Locale locale = ReadLocale(master.data() + 0x088 + index * 4);
        if (index < text_count) {
            disc.locales.push_back(std::move(locale));
        }
    }
    ParseMasterText(disc, iso, sector_size, sector_offset);

    auto consider = [&](std::uint32_t primary, std::uint32_t backup, std::uint16_t sectors) {
        if (primary == 0 && backup == 0) {
            return;
        }
        const std::uint16_t count = sectors == 0 ? 1 : sectors;
        auto match = [&](std::uint32_t lsn) -> std::optional<Area> {
            if (AreaSignatureOk(iso, sector_size, sector_offset, lsn, "TWOCHTOC")) {
                return ParseArea(iso, sector_size, sector_offset, lsn, count, AreaType::Stereo);
            }
            if (AreaSignatureOk(iso, sector_size, sector_offset, lsn, "MULCHTOC")) {
                return ParseArea(iso, sector_size, sector_offset, lsn, count, AreaType::Multichannel);
            }
            return std::nullopt;
        };
        std::optional<Area> area = match(primary);
        if (!area) {
            area = match(backup);
        }
        if (!area) {
            throw ScarletBookError("area TOC signature mismatch");
        }
        if (area->type == AreaType::Stereo) {
            disc.stereo = std::move(area);
        } else {
            disc.multichannel = std::move(area);
        }
    };
    consider(area1_start, area1_backup, area1_size);
    consider(area2_start, area2_backup, area2_size);
    return disc;
}

}  // namespace sacdmmvfs
