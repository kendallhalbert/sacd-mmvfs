#include "mm_qualify/qualify.hpp"

#include <sqlite3.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstring>
#include <initializer_list>

namespace sacdmmvfs {
namespace {

std::string AsciiLower(std::string_view text) {
    std::string lowered(text);
    for (char& ch : lowered) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return lowered;
}

bool AsciiEqual(std::string_view left, std::string_view right) {
    return AsciiLower(left) == AsciiLower(right);
}

std::string NormalizeSongPath(std::string path) {
    for (char& ch : path) {
        if (ch == '/') {
            ch = '\\';
        }
    }
    path = AsciiLower(path);
    if (path.size() >= 2 && path[1] == ':') {
        path.erase(0, 2);
    } else if (!path.empty() && path[0] == ':') {
        path.erase(0, 1);
    }
    return path;
}

bool HasColumn(sqlite3* database, const char* table, const char* column) {
    const std::string sql = std::string("SELECT 1 FROM pragma_table_info('") + table + "') WHERE name = ? COLLATE NOCASE";
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(database, sql.c_str(), -1, &statement, nullptr) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_text(statement, 1, column, -1, SQLITE_TRANSIENT);
    const bool found = sqlite3_step(statement) == SQLITE_ROW;
    sqlite3_finalize(statement);
    return found;
}

std::string FirstColumn(sqlite3* database, const char* table, std::initializer_list<const char*> names) {
    for (const char* name : names) {
        if (HasColumn(database, table, name)) {
            return name;
        }
    }
    return {};
}

std::uint32_t Be32(const std::uint8_t* bytes) {
    return (static_cast<std::uint32_t>(bytes[0]) << 24) | (static_cast<std::uint32_t>(bytes[1]) << 16) |
           (static_cast<std::uint32_t>(bytes[2]) << 8) | bytes[3];
}

bool Synchsafe32(const std::uint8_t* bytes, std::uint32_t& out) {
    if ((bytes[0] | bytes[1] | bytes[2] | bytes[3]) & 0x80) {
        return false;
    }
    out = (static_cast<std::uint32_t>(bytes[0]) << 21) | (static_cast<std::uint32_t>(bytes[1]) << 14) |
          (static_cast<std::uint32_t>(bytes[2]) << 7) | bytes[3];
    return true;
}

std::uint64_t Le64(const std::uint8_t* bytes) {
    std::uint64_t value = 0;
    for (int shift = 0; shift < 8; ++shift) {
        value |= static_cast<std::uint64_t>(bytes[shift]) << (8 * shift);
    }
    return value;
}

std::string Latin1ToUtf8(const std::uint8_t* data, std::size_t size) {
    std::string text;
    text.reserve(size);
    for (std::size_t index = 0; index < size; ++index) {
        const auto byte = data[index];
        if (byte < 0x80) {
            text.push_back(static_cast<char>(byte));
        } else {
            text.push_back(static_cast<char>(0xC0 | (byte >> 6)));
            text.push_back(static_cast<char>(0x80 | (byte & 0x3F)));
        }
    }
    return text;
}

std::string Utf16ToUtf8(const std::uint8_t* data, std::size_t size, bool big_endian) {
    std::string text;
    for (std::size_t index = 0; index + 1 < size; index += 2) {
        const char32_t unit = big_endian
                                  ? (static_cast<char32_t>(data[index]) << 8) | data[index + 1]
                                  : data[index] | (static_cast<char32_t>(data[index + 1]) << 8);
        char32_t code = unit;
        if (unit >= 0xD800 && unit <= 0xDBFF && index + 3 < size) {
            const char32_t low = big_endian
                                     ? (static_cast<char32_t>(data[index + 2]) << 8) | data[index + 3]
                                     : data[index + 2] | (static_cast<char32_t>(data[index + 3]) << 8);
            if (low >= 0xDC00 && low <= 0xDFFF) {
                code = 0x10000 + (((unit - 0xD800) << 10) | (low - 0xDC00));
                index += 2;
            }
        }
        if (code < 0x80) {
            text.push_back(static_cast<char>(code));
        } else if (code < 0x800) {
            text.push_back(static_cast<char>(0xC0 | (code >> 6)));
            text.push_back(static_cast<char>(0x80 | (code & 0x3F)));
        } else if (code < 0x10000) {
            text.push_back(static_cast<char>(0xE0 | (code >> 12)));
            text.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
            text.push_back(static_cast<char>(0x80 | (code & 0x3F)));
        } else {
            text.push_back(static_cast<char>(0xF0 | (code >> 18)));
            text.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
            text.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
            text.push_back(static_cast<char>(0x80 | (code & 0x3F)));
        }
    }
    return text;
}

struct DecodedText {
    std::string text;
    std::size_t consumed = 0;
};

DecodedText DecodeText(const std::uint8_t* data, std::size_t size, std::uint8_t encoding, bool terminated) {
    DecodedText decoded;
    if (encoding == 0 || encoding == 3) {
        std::size_t length = size;
        if (terminated) {
            length = 0;
            while (length < size && data[length] != 0) {
                ++length;
            }
            decoded.consumed = length < size ? length + 1 : length;
        } else if (length > 0 && data[length - 1] == 0) {
            --length;
            decoded.consumed = size;
        } else {
            decoded.consumed = size;
        }
        decoded.text = encoding == 0 ? Latin1ToUtf8(data, length) : std::string(reinterpret_cast<const char*>(data), length);
        return decoded;
    }

    bool big_endian = encoding == 2;
    std::size_t offset = 0;
    if (encoding == 1 && size >= 2) {
        if (data[0] == 0xFF && data[1] == 0xFE) {
            big_endian = false;
            offset = 2;
        } else if (data[0] == 0xFE && data[1] == 0xFF) {
            big_endian = true;
            offset = 2;
        }
    }
    std::size_t end = offset;
    if (terminated) {
        while (end + 1 < size && !(data[end] == 0 && data[end + 1] == 0)) {
            end += 2;
        }
        decoded.consumed = end + 1 < size ? end + 2 : size;
    } else {
        end = size;
        if (((end - offset) % 2) != 0) {
            --end;
        }
        if (end >= offset + 2 && data[end - 2] == 0 && data[end - 1] == 0) {
            end -= 2;
        }
        decoded.consumed = size;
    }
    decoded.text = Utf16ToUtf8(data + offset, end - offset, big_endian);
    return decoded;
}

std::vector<std::uint8_t> DeUnsync(const std::uint8_t* data, std::size_t size) {
    std::vector<std::uint8_t> out;
    out.reserve(size);
    for (std::size_t index = 0; index < size; ++index) {
        out.push_back(data[index]);
        if (data[index] == 0xFF && index + 1 < size && data[index + 1] == 0x00) {
            ++index;
        }
    }
    return out;
}

std::optional<double> ParseGainDb(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) {
        text.remove_prefix(1);
    }
    double value = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc{}) {
        return std::nullopt;
    }
    return value;
}

void Fail(DbReport& report, const std::string& message) {
    report.failures.push_back(message);
}

struct SongRow {
    std::int64_t id = 0;
    std::string path;
    std::string title;
    std::string artist;
    std::string album;
    bool has_rating = false;
    int rating = 0;
    bool has_track_gain = false;
    bool has_album_gain = false;
    double track_gain = 0;
    double album_gain = 0;
    bool dead = false;
    std::map<std::string, std::string> custom;
};

std::string ColumnText(sqlite3_stmt* statement, int column) {
    const auto* text = sqlite3_column_text(statement, column);
    if (text == nullptr) {
        return {};
    }
    return reinterpret_cast<const char*>(text);
}

const SongRow* FindSong(const std::vector<SongRow>& songs, const std::string& path) {
    const std::string needle = NormalizeSongPath(path);
    for (const SongRow& song : songs) {
        if (NormalizeSongPath(song.path) == needle) {
            return &song;
        }
    }
    return nullptr;
}

bool SongHasCover(sqlite3* database, std::int64_t song_id) {
    if (!HasColumn(database, "Covers", "IDSong")) {
        return false;
    }
    std::vector<std::string> blobs;
    for (const char* name : {"CoverImage", "CoverStorage", "Image", "Picture", "Cover"}) {
        if (HasColumn(database, "Covers", name)) {
            blobs.emplace_back(name);
        }
    }
    std::vector<std::string> paths;
    for (const char* name : {"CoverPath", "Path"}) {
        if (HasColumn(database, "Covers", name)) {
            paths.emplace_back(name);
        }
    }
    if (blobs.empty() && paths.empty()) {
        return false;
    }
    std::string sql = "SELECT ";
    for (std::size_t index = 0; index < blobs.size(); ++index) {
        if (index > 0) {
            sql += ", ";
        }
        sql += "length(" + blobs[index] + ")";
    }
    for (std::size_t index = 0; index < paths.size(); ++index) {
        if (!blobs.empty() || index > 0) {
            sql += ", ";
        }
        sql += paths[index];
    }
    sql += " FROM Covers WHERE IDSong = ?";
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(database, sql.c_str(), -1, &statement, nullptr) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_int64(statement, 1, song_id);
    bool found = false;
    while (sqlite3_step(statement) == SQLITE_ROW) {
        int column = 0;
        for (std::size_t index = 0; index < blobs.size(); ++index, ++column) {
            if (sqlite3_column_type(statement, column) != SQLITE_NULL && sqlite3_column_int64(statement, column) > 0) {
                found = true;
            }
        }
        for (std::size_t index = 0; index < paths.size(); ++index, ++column) {
            if (sqlite3_column_type(statement, column) != SQLITE_NULL && sqlite3_column_bytes(statement, column) > 0) {
                found = true;
            }
        }
    }
    sqlite3_finalize(statement);
    return found;
}

}  // namespace

std::int32_t SignedVolumeSerial(std::uint32_t serial) {
    return static_cast<std::int32_t>(serial);
}

std::optional<int> PopmByteToMmRating(std::uint8_t byte) {
    switch (byte) {
    case 0:
        return 0;
    case 1:
        return 20;
    case 13:
        return 10;
    case 54:
        return 30;
    case 64:
        return 40;
    case 118:
        return 50;
    case 128:
        return 60;
    case 186:
        return 70;
    case 196:
        return 80;
    case 242:
        return 90;
    case 255:
        return 100;
    default:
        return std::nullopt;
    }
}

const TxxxFrame* FindTxxx(const ParseResult& tag, std::string_view description) {
    for (const TxxxFrame& frame : tag.txxx) {
        if (AsciiEqual(frame.description, description)) {
            return &frame;
        }
    }
    return nullptr;
}

ParseResult ParseId3(const std::uint8_t* data, std::size_t size) {
    ParseResult result;
    if (size == 0) {
        result.ok = true;
        return result;
    }
    if (size < 10 || data[0] != 'I' || data[1] != 'D' || data[2] != '3') {
        result.error = "ID3 header is missing";
        return result;
    }
    result.major = data[3];
    result.revision = data[4];
    if ((result.major != 3 && result.major != 4) || result.revision != 0) {
        result.error = "ID3 version is not 2.3 or 2.4";
        return result;
    }
    std::uint32_t tag_size = 0;
    if (!Synchsafe32(data + 6, tag_size)) {
        result.error = "ID3 tag size is not synchsafe";
        return result;
    }
    const bool footer = result.major == 4 && (data[5] & 0x10) != 0;
    const std::size_t declared = 10u + tag_size + (footer ? 10u : 0u);
    if (size < declared) {
        result.error = "ID3 tag is truncated";
        return result;
    }
    for (std::size_t index = declared; index < size; ++index) {
        if (data[index] != 0) {
            result.error = "ID3 tag has non-zero trailing bytes";
            return result;
        }
    }

    std::vector<std::uint8_t> owned;
    const std::uint8_t* body = data + 10;
    std::size_t body_size = tag_size;
    if ((data[5] & 0x80) != 0) {
        owned = DeUnsync(body, body_size);
        body = owned.data();
        body_size = owned.size();
    }
    std::size_t offset = 0;
    if ((data[5] & 0x40) != 0) {
        if (body_size < 4) {
            result.error = "ID3 extended header is truncated";
            return result;
        }
        std::uint32_t extended = 0;
        if (result.major == 4) {
            if (!Synchsafe32(body, extended) || extended < 4 || extended > body_size) {
                result.error = "ID3v2.4 extended header size is invalid";
                return result;
            }
            offset = extended;
        } else {
            extended = Be32(body);
            if (extended > body_size - 4) {
                result.error = "ID3v2.3 extended header size is invalid";
                return result;
            }
            offset = 4u + extended;
        }
    }

    while (offset + 10 <= body_size) {
        if (body[offset] == 0) {
            break;
        }
        const std::string id(reinterpret_cast<const char*>(body + offset), 4);
        std::uint32_t frame_size = 0;
        if (result.major == 4) {
            if (!Synchsafe32(body + offset + 4, frame_size)) {
                result.error = "ID3v2.4 frame size is not synchsafe";
                return result;
            }
        } else {
            frame_size = Be32(body + offset + 4);
        }
        if (offset + 10u + frame_size > body_size) {
            result.error = "ID3 frame is truncated";
            return result;
        }
        const std::uint8_t* payload = body + offset + 10;
        std::size_t payload_size = frame_size;
        std::vector<std::uint8_t> frame_owned;
        const unsigned format_flags = body[offset + 9];
        if (result.major == 4 && (format_flags & 0x01) != 0) {
            std::uint32_t indicated = 0;
            if (payload_size < 4 || !Synchsafe32(payload, indicated)) {
                result.error = "ID3v2.4 data-length indicator is invalid";
                return result;
            }
            payload += 4;
            payload_size -= 4;
            if (indicated > 16u * 1024u * 1024u) {
                result.error = "ID3v2.4 data-length indicator is too large";
                return result;
            }
        }
        if (result.major == 4 && (format_flags & 0x02) != 0) {
            frame_owned = DeUnsync(payload, payload_size);
            payload = frame_owned.data();
            payload_size = frame_owned.size();
        }
        const bool compressed = (result.major == 3 && (format_flags & 0x80) != 0) || (result.major == 4 && (format_flags & 0x08) != 0);
        if (!compressed && payload_size > 0) {
            const std::uint8_t encoding = payload[0];
            if (id == "TIT2" || id == "TPE1" || id == "TALB") {
                const DecodedText text = DecodeText(payload + 1, payload_size - 1, encoding, false);
                if (id == "TIT2" && result.title.empty()) {
                    result.title = text.text;
                } else if (id == "TPE1" && result.artist.empty()) {
                    result.artist = text.text;
                } else if (id == "TALB" && result.album.empty()) {
                    result.album = text.text;
                }
            } else if (id == "TXXX") {
                const DecodedText description = DecodeText(payload + 1, payload_size - 1, encoding, true);
                const std::size_t used = 1 + description.consumed;
                std::string value;
                if (used < payload_size) {
                    value = DecodeText(payload + used, payload_size - used, encoding, false).text;
                }
                result.txxx.push_back(TxxxFrame{description.text, std::move(value)});
            } else if (id == "COMM" && payload_size >= 4) {
                const DecodedText description = DecodeText(payload + 4, payload_size - 4, encoding, true);
                const std::size_t used = 4 + description.consumed;
                std::string text;
                if (used < payload_size) {
                    text = DecodeText(payload + used, payload_size - used, encoding, false).text;
                }
                CommFrame frame;
                frame.language = std::string(reinterpret_cast<const char*>(payload + 1), 3);
                frame.description = description.text;
                frame.text = std::move(text);
                result.comm.push_back(std::move(frame));
            } else if (id == "POPM") {
                std::size_t email_end = 0;
                while (email_end < payload_size && payload[email_end] != 0) {
                    ++email_end;
                }
                if (email_end < payload_size) {
                    PopmFrame frame;
                    frame.email = Latin1ToUtf8(payload, email_end);
                    const std::size_t rating_at = email_end + 1;
                    if (rating_at < payload_size) {
                        frame.rating_byte = payload[rating_at];
                        frame.mm_rating = PopmByteToMmRating(frame.rating_byte);
                        if (rating_at + 1 < payload_size) {
                            std::uint64_t counter = 0;
                            for (std::size_t index = rating_at + 1; index < payload_size; ++index) {
                                counter = (counter << 8) | payload[index];
                            }
                            frame.counter = counter;
                        }
                        result.popm.push_back(std::move(frame));
                    }
                }
            } else if (id == "APIC" && payload_size >= 2) {
                std::size_t mime_end = 1;
                while (mime_end < payload_size && payload[mime_end] != 0) {
                    ++mime_end;
                }
                if (mime_end + 1 < payload_size) {
                    const std::size_t type_at = mime_end + 1;
                    const DecodedText description = DecodeText(payload + type_at + 1, payload_size - type_at - 1, encoding, true);
                    const std::size_t image_at = type_at + 1 + description.consumed;
                    ApicFrame frame;
                    frame.mime = Latin1ToUtf8(payload + 1, mime_end - 1);
                    frame.picture_type = payload[type_at];
                    frame.description = description.text;
                    frame.image_bytes = image_at <= payload_size ? payload_size - image_at : 0;
                    result.apic.push_back(std::move(frame));
                }
            }
        }
        offset += 10u + frame_size;
    }
    result.ok = true;
    return result;
}

DsfSidecarCheck CheckDsfHeader(const std::uint8_t* dsf, std::size_t dsf_size, std::size_t sidecar_size) {
    DsfSidecarCheck check;
    if (dsf_size < 0x1C || std::memcmp(dsf, "DSD ", 4) != 0) {
        check.error = "DSF header is missing the DSD chunk";
        return check;
    }
    check.total_file_size = Le64(dsf + 0x0C);
    check.metadata_offset = Le64(dsf + 0x14);
    if (sidecar_size == 0) {
        if (check.metadata_offset != 0) {
            check.error = "empty sidecar requires metadata_offset 0";
            return check;
        }
    } else if (check.metadata_offset == 0 || check.metadata_offset + sidecar_size != check.total_file_size) {
        check.error = "metadata_offset + sidecar length does not equal total_file_size";
        return check;
    }
    check.ok = true;
    return check;
}

DbReport InspectDatabase(sqlite3* database, const DbExpectations& expect) {
    DbReport report;
    report.expected_serial = SignedVolumeSerial(expect.volume_serial);
    if (database == nullptr) {
        Fail(report, "database is not open");
        return report;
    }
    if (!HasColumn(database, "Medias", "SerialNumber") || !HasColumn(database, "Medias", "IDMedia") ||
        !HasColumn(database, "Songs", "IDMedia") || !HasColumn(database, "Songs", "SongPath")) {
        Fail(report, "Medias.SerialNumber or Songs.SongPath is missing");
        report.ok = false;
        return report;
    }

    sqlite3_stmt* medias = nullptr;
    if (sqlite3_prepare_v2(database, "SELECT IDMedia, SerialNumber FROM Medias", -1, &medias, nullptr) != SQLITE_OK) {
        Fail(report, sqlite3_errmsg(database));
        return report;
    }
    std::vector<std::int64_t> media_ids;
    while (sqlite3_step(medias) == SQLITE_ROW) {
        if (sqlite3_column_type(medias, 1) == SQLITE_NULL) {
            continue;
        }
        const auto stored = sqlite3_column_int64(medias, 1);
        if (stored == static_cast<std::int64_t>(report.expected_serial)) {
            media_ids.push_back(sqlite3_column_int64(medias, 0));
            report.serial_found = true;
        }
    }
    sqlite3_finalize(medias);
    if (!report.serial_found) {
        Fail(report, "volume serial not found");
        return report;
    }

    const std::string track_gain = FirstColumn(database, "Songs", {"TrackGain", "NormalizeTrack"});
    const std::string album_gain = FirstColumn(database, "Songs", {"AlbumGain", "NormalizeAlbum"});
    std::vector<std::string> dead_terms;
    for (const char* name : {"DeadLink", "IsDead", "Unavailable"}) {
        if (HasColumn(database, "Songs", name)) {
            dead_terms.push_back(std::string("IFNULL(") + name + ",0)<>0");
        }
    }
    std::string dead_sql = "0";
    if (!dead_terms.empty()) {
        dead_sql = "(";
        for (std::size_t index = 0; index < dead_terms.size(); ++index) {
            if (index > 0) {
                dead_sql += " OR ";
            }
            dead_sql += dead_terms[index];
        }
        dead_sql += ")";
    }
    std::vector<std::string> custom_names;
    for (int index = 1; index <= 10; ++index) {
        const std::string name = "Custom" + std::to_string(index);
        if (HasColumn(database, "Songs", name.c_str())) {
            custom_names.push_back(name);
        }
    }
    const bool has_title = HasColumn(database, "Songs", "SongTitle");
    const bool has_artist = HasColumn(database, "Songs", "Artist");
    const bool has_album = HasColumn(database, "Songs", "Album");
    const bool has_rating = HasColumn(database, "Songs", "Rating");

    std::string sql = "SELECT ID, SongPath, ";
    sql += has_title ? "SongTitle, " : "NULL, ";
    sql += has_artist ? "Artist, " : "NULL, ";
    sql += has_album ? "Album, " : "NULL, ";
    sql += has_rating ? "Rating, " : "NULL, ";
    sql += track_gain.empty() ? "NULL, " : track_gain + ", ";
    sql += album_gain.empty() ? "NULL, " : album_gain + ", ";
    sql += dead_sql;
    for (const std::string& name : custom_names) {
        sql += ", " + name;
    }
    sql += " FROM Songs WHERE IDMedia = ? AND SongPath LIKE '%.dsf'";

    sqlite3_stmt* songs_stmt = nullptr;
    if (sqlite3_prepare_v2(database, sql.c_str(), -1, &songs_stmt, nullptr) != SQLITE_OK) {
        Fail(report, sqlite3_errmsg(database));
        return report;
    }
    std::vector<SongRow> songs;
    for (const std::int64_t media_id : media_ids) {
        sqlite3_reset(songs_stmt);
        sqlite3_clear_bindings(songs_stmt);
        sqlite3_bind_int64(songs_stmt, 1, media_id);
        while (sqlite3_step(songs_stmt) == SQLITE_ROW) {
            SongRow row;
            row.id = sqlite3_column_int64(songs_stmt, 0);
            row.path = ColumnText(songs_stmt, 1);
            row.title = ColumnText(songs_stmt, 2);
            row.artist = ColumnText(songs_stmt, 3);
            row.album = ColumnText(songs_stmt, 4);
            row.has_rating = sqlite3_column_type(songs_stmt, 5) != SQLITE_NULL;
            row.rating = row.has_rating ? sqlite3_column_int(songs_stmt, 5) : 0;
            row.has_track_gain = sqlite3_column_type(songs_stmt, 6) != SQLITE_NULL;
            row.track_gain = row.has_track_gain ? sqlite3_column_double(songs_stmt, 6) : 0;
            row.has_album_gain = sqlite3_column_type(songs_stmt, 7) != SQLITE_NULL;
            row.album_gain = row.has_album_gain ? sqlite3_column_double(songs_stmt, 7) : 0;
            row.dead = sqlite3_column_int(songs_stmt, 8) != 0;
            for (std::size_t index = 0; index < custom_names.size(); ++index) {
                if (sqlite3_column_type(songs_stmt, static_cast<int>(9 + index)) != SQLITE_NULL) {
                    row.custom[custom_names[index]] = ColumnText(songs_stmt, static_cast<int>(9 + index));
                }
            }
            songs.push_back(std::move(row));
        }
    }
    sqlite3_finalize(songs_stmt);
    report.dsf_count = static_cast<int>(songs.size());

    std::map<std::string, int> path_counts;
    std::vector<std::string> stereo_albums;
    std::vector<std::string> multi_albums;
    for (const SongRow& song : songs) {
        const std::string normalized = NormalizeSongPath(song.path);
        path_counts[normalized] += 1;
        if (song.dead) {
            Fail(report, "dead link: " + song.path);
        }
        if (normalized.find("\\stereo\\") != std::string::npos) {
            stereo_albums.push_back(AsciiLower(song.album));
        }
        if (normalized.find("\\multichannel\\") != std::string::npos) {
            multi_albums.push_back(AsciiLower(song.album));
        }
        if (expect.require_replaygain) {
            if (track_gain.empty() || album_gain.empty()) {
                Fail(report, "Songs is missing TrackGain/NormalizeTrack or AlbumGain/NormalizeAlbum");
                break;
            }
            if (!song.has_track_gain || !song.has_album_gain) {
                Fail(report, "missing replaygain: " + song.path);
            }
        }
    }
    for (const auto& entry : path_counts) {
        if (entry.second > 1) {
            Fail(report, "duplicate path: " + entry.first);
        }
    }
    if (expect.check_distinct_albums) {
        std::sort(stereo_albums.begin(), stereo_albums.end());
        std::sort(multi_albums.begin(), multi_albums.end());
        stereo_albums.erase(std::unique(stereo_albums.begin(), stereo_albums.end()), stereo_albums.end());
        multi_albums.erase(std::unique(multi_albums.begin(), multi_albums.end()), multi_albums.end());
        for (const std::string& album : stereo_albums) {
            if (std::binary_search(multi_albums.begin(), multi_albums.end(), album)) {
                Fail(report, "stereo and multichannel albums share a name: " + album);
            }
        }
    }
    if (expect.min_dsf_count.has_value() && report.dsf_count < *expect.min_dsf_count) {
        Fail(report, "dsf count " + std::to_string(report.dsf_count) + " is below " + std::to_string(*expect.min_dsf_count));
    }

    for (const GainSidecar& gain : expect.gains) {
        const SongRow* song = FindSong(songs, gain.song_path);
        if (song == nullptr) {
            Fail(report, "song not indexed: " + gain.song_path);
            continue;
        }
        if (!gain.tag.ok) {
            Fail(report, "sidecar parse: " + gain.song_path + " " + gain.tag.error);
            continue;
        }
        const TxxxFrame* track = FindTxxx(gain.tag, "REPLAYGAIN_TRACK_GAIN");
        const TxxxFrame* album = FindTxxx(gain.tag, "REPLAYGAIN_ALBUM_GAIN");
        if (track == nullptr || album == nullptr) {
            Fail(report, "sidecar missing replaygain: " + gain.song_path);
            continue;
        }
        const std::optional<double> track_db = ParseGainDb(track->value);
        const std::optional<double> album_db = ParseGainDb(album->value);
        if (!track_db || !album_db || !song->has_track_gain || !song->has_album_gain ||
            std::fabs(song->track_gain - *track_db) > expect.gain_tolerance_db ||
            std::fabs(song->album_gain - *album_db) > expect.gain_tolerance_db) {
            Fail(report, "replaygain mismatch: " + gain.song_path);
        }
    }

    for (const TagExpectation& expected : expect.tags) {
        const SongRow* song = FindSong(songs, expected.song_path);
        if (song == nullptr) {
            Fail(report, "song not indexed: " + expected.song_path);
            continue;
        }
        if (expected.title && song->title != *expected.title) {
            Fail(report, "title mismatch: " + expected.song_path);
        }
        if (expected.artist && song->artist != *expected.artist) {
            Fail(report, "artist mismatch: " + expected.song_path);
        }
        if (expected.album && song->album != *expected.album) {
            Fail(report, "album mismatch: " + expected.song_path);
        }
        if (expected.rating && (!song->has_rating || song->rating != *expected.rating)) {
            Fail(report, "rating mismatch: " + expected.song_path);
        }
        for (const auto& field : expected.custom) {
            const auto found = song->custom.find(field.first);
            if (found == song->custom.end() || found->second != field.second) {
                Fail(report, "custom mismatch: " + expected.song_path + " " + field.first);
            }
        }
        if (expected.require_cover && !SongHasCover(database, song->id)) {
            Fail(report, "missing embedded cover: " + expected.song_path);
        }
    }

    report.ok = report.failures.empty();
    return report;
}

}  // namespace sacdmmvfs
