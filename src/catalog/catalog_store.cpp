#include "catalog/catalog_store.hpp"

#include "catalog/id3_synthesizer.hpp"
#include "catalog/sidecar_store.hpp"
#include "core/iso_file.hpp"
#include "core/scarlet_book_parser.hpp"

#include <sqlite3.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <map>
#include <set>
#include <utility>

namespace sacdmmvfs {
namespace {

std::string WideToUtf8(std::wstring_view text) {
    if (text.empty()) {
        return {};
    }
    const int count = WideCharToMultiByte(
        CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (count <= 0) {
        throw CatalogError("text encoding failed");
    }
    std::string utf8(static_cast<std::size_t>(count), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), utf8.data(), count, nullptr, nullptr);
    return utf8;
}

std::wstring Utf8ToWide(std::string_view text) {
    if (text.empty()) {
        return {};
    }
    const int count = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (count <= 0) {
        throw CatalogError("text decoding failed");
    }
    std::wstring wide(static_cast<std::size_t>(count), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), count);
    return wide;
}

std::wstring Lower(std::wstring text) {
    if (!text.empty()) {
        CharLowerBuffW(text.data(), static_cast<DWORD>(text.size()));
    }
    return text;
}

std::string Sha256Hex(const std::uint8_t* data, std::size_t size) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) {
        throw CatalogError("SHA-256 provider failed");
    }
    DWORD object_length = 0;
    DWORD written = 0;
    if (BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&object_length), sizeof(object_length), &written, 0) < 0) {
        BCryptCloseAlgorithmProvider(algorithm, 0);
        throw CatalogError("SHA-256 object size failed");
    }
    std::vector<std::uint8_t> object(object_length);
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptCreateHash(algorithm, &hash, object.data(), object_length, nullptr, 0, 0) < 0) {
        BCryptCloseAlgorithmProvider(algorithm, 0);
        throw CatalogError("SHA-256 hash failed");
    }
    std::size_t offset = 0;
    bool failed = false;
    while (offset < size && !failed) {
        const ULONG chunk = static_cast<ULONG>(std::min<std::size_t>(size - offset, 1u << 20));
        failed = BCryptHashData(hash, const_cast<PUCHAR>(data + offset), chunk, 0) < 0;
        offset += chunk;
    }
    std::uint8_t digest[32] = {};
    if (!failed) {
        failed = BCryptFinishHash(hash, digest, sizeof(digest), 0) < 0;
    }
    BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (failed) {
        throw CatalogError("SHA-256 update failed");
    }
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string hex(64, '0');
    for (int index = 0; index < 32; ++index) {
        hex[static_cast<std::size_t>(index) * 2] = kDigits[digest[index] >> 4];
        hex[static_cast<std::size_t>(index) * 2 + 1] = kDigits[digest[index] & 0x0F];
    }
    return hex;
}

bool IsReservedBase(std::wstring base) {
    for (wchar_t& ch : base) {
        if (ch >= L'a' && ch <= L'z') {
            ch = static_cast<wchar_t>(ch - L'a' + L'A');
        }
    }
    if (base == L"CON" || base == L"PRN" || base == L"AUX" || base == L"NUL") {
        return true;
    }
    if (base.size() == 4 && base[3] >= L'1' && base[3] <= L'9' &&
        ((base[0] == L'C' && base[1] == L'O' && base[2] == L'M') || (base[0] == L'L' && base[1] == L'P' && base[2] == L'T'))) {
        return true;
    }
    return false;
}

void StripTail(std::wstring& value) {
    while (!value.empty() && (value.back() == L'.' || value.back() == L' ')) {
        value.pop_back();
    }
}

std::wstring FallbackName(std::wstring_view fallback) {
    std::wstring name;
    const std::wstring_view source = fallback.empty() ? std::wstring_view(L"Untitled") : fallback;
    for (wchar_t ch : source) {
        if (ch >= 32 && std::wcschr(L"<>:\"/\\|?*", ch) == nullptr) {
            name.push_back(ch);
        }
    }
    StripTail(name);
    if (IsReservedBase(name)) {
        name.push_back(L'_');
    }
    if (name.empty() || name == L"." || name == L"..") {
        return L"Untitled";
    }
    if (name.size() > 255) {
        name.resize(255);
        StripTail(name);
    }
    return name.empty() ? std::wstring(L"Untitled") : name;
}

bool EndsWithDsf(const std::wstring& name) {
    if (name.size() < 4) {
        return false;
    }
    const std::wstring tail = Lower(name.substr(name.size() - 4));
    return tail == L".dsf";
}

std::wstring MakeTrackFilename(std::uint8_t number, std::wstring_view title) {
    std::wstring clean = SanitizeNtfsComponent(title, L"Track");
    if (EndsWithDsf(clean)) {
        clean.resize(clean.size() - 4);
        StripTail(clean);
        if (clean.empty()) {
            clean = L"Track";
        }
    }
    const unsigned value = number == 0 ? 1u : number;
    std::wstring prefix;
    if (value >= 100) {
        prefix.push_back(static_cast<wchar_t>(L'0' + (value / 100) % 10));
    }
    prefix.push_back(static_cast<wchar_t>(L'0' + (value / 10) % 10));
    prefix.push_back(static_cast<wchar_t>(L'0' + value % 10));
    prefix += L" - ";
    const std::wstring extension = L".dsf";
    if (prefix.size() + clean.size() + extension.size() > 255) {
        const std::size_t room = 255 - prefix.size() - extension.size();
        clean.resize(std::min(clean.size(), room));
        StripTail(clean);
        if (clean.empty()) {
            clean = L"Track";
        }
    }
    return prefix + clean + extension;
}

void Check(sqlite3* db, int rc) {
    if (rc != SQLITE_OK && rc != SQLITE_DONE && rc != SQLITE_ROW) {
        const char* message = sqlite3_errmsg(db);
        throw CatalogError(message == nullptr ? "sqlite error" : message);
    }
}

void Exec(sqlite3* db, const char* sql) {
    char* error = nullptr;
    const int rc = sqlite3_exec(db, sql, nullptr, nullptr, &error);
    if (rc != SQLITE_OK) {
        std::string message = error == nullptr ? "sqlite exec failed" : error;
        sqlite3_free(error);
        throw CatalogError(message);
    }
}

struct Statement {
    sqlite3_stmt* raw = nullptr;
    explicit Statement(sqlite3* db, const char* sql) {
        Check(db, sqlite3_prepare_v2(db, sql, -1, &raw, nullptr));
    }
    ~Statement() { sqlite3_finalize(raw); }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;
};

void BindText(sqlite3_stmt* statement, int index, std::string_view text) {
    sqlite3_bind_text(statement, index, text.data(), static_cast<int>(text.size()), SQLITE_TRANSIENT);
}

void BindWide(sqlite3_stmt* statement, int index, std::wstring_view text) {
    const std::string utf8 = WideToUtf8(text);
    BindText(statement, index, utf8);
}

void BindBlob(sqlite3_stmt* statement, int index, const std::vector<std::uint8_t>& bytes) {
    const char* data = bytes.empty() ? "" : reinterpret_cast<const char*>(bytes.data());
    sqlite3_bind_blob(statement, index, data, static_cast<int>(bytes.size()), SQLITE_TRANSIENT);
}

std::wstring ColumnWide(sqlite3_stmt* statement, int index) {
    const auto* text = sqlite3_column_text(statement, index);
    if (text == nullptr) {
        return {};
    }
    return Utf8ToWide(reinterpret_cast<const char*>(text));
}

std::string ColumnUtf8(sqlite3_stmt* statement, int index) {
    const auto* text = sqlite3_column_text(statement, index);
    return text == nullptr ? std::string() : reinterpret_cast<const char*>(text);
}

std::vector<std::uint8_t> ColumnBlob(sqlite3_stmt* statement, int index) {
    const int size = sqlite3_column_bytes(statement, index);
    const auto* data = static_cast<const std::uint8_t*>(sqlite3_column_blob(statement, index));
    if (data == nullptr || size <= 0) {
        return {};
    }
    return std::vector<std::uint8_t>(data, data + size);
}

std::uint64_t ColumnU64(sqlite3_stmt* statement, int index) {
    const sqlite3_int64 value = sqlite3_column_int64(statement, index);
    return value < 0 ? 0 : static_cast<std::uint64_t>(value);
}

struct Transaction {
    sqlite3* db = nullptr;
    bool open = false;
    explicit Transaction(sqlite3* database) : db(database), open(true) { Exec(db, "BEGIN IMMEDIATE"); }
    void Commit() {
        Exec(db, "COMMIT");
        open = false;
    }
    ~Transaction() {
        if (open) {
            sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
        }
    }
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;
};

void EnsureParentDirectory(const std::wstring& file_path) {
    const auto slash = file_path.find_last_of(L"\\/");
    if (slash == std::wstring::npos || slash <= 2) {
        return;
    }
    const std::wstring directory = file_path.substr(0, slash);
    const DWORD attributes = GetFileAttributesW(directory.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return;
    }
    if (CreateDirectoryW(directory.c_str(), nullptr) == FALSE && GetLastError() != ERROR_ALREADY_EXISTS) {
        throw CatalogError("failed to create the catalog directory");
    }
}

std::wstring FullPath(const std::wstring& path) {
    const DWORD count = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
    if (count == 0) {
        throw CatalogError("failed to resolve a path");
    }
    std::wstring full(count, L'\0');
    const DWORD written = GetFullPathNameW(path.c_str(), count, full.data(), nullptr);
    if (written == 0 || written >= count) {
        throw CatalogError("failed to resolve a path");
    }
    full.resize(written);
    return full;
}

bool EndsWithIso(std::wstring_view name) {
    if (name.size() < 4) {
        return false;
    }
    const std::wstring tail = Lower(std::wstring(name.substr(name.size() - 4)));
    return tail == L".iso";
}

constexpr char kTextParserRevision[] = "4";

std::string ReadMeta(sqlite3* db, const char* key) {
    Statement statement(db, "SELECT value FROM meta WHERE key = ?");
    sqlite3_bind_text(statement.raw, 1, key, -1, SQLITE_TRANSIENT);
    if (sqlite3_step(statement.raw) != SQLITE_ROW) {
        return {};
    }
    return ColumnUtf8(statement.raw, 0);
}

void WriteMeta(sqlite3* db, const char* key, const char* value) {
    Statement statement(
        db, "INSERT INTO meta(key, value) VALUES (?1, ?2) ON CONFLICT(key) DO UPDATE SET value = excluded.value");
    sqlite3_bind_text(statement.raw, 1, key, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(statement.raw, 2, value, -1, SQLITE_TRANSIENT);
    Check(db, sqlite3_step(statement.raw));
}

void RepairMultichannelLeadSidecar(SidecarStore& sidecars, CatalogIso& iso) {
    for (CatalogArea& area : iso.areas) {
        if (area.area_type != AreaType::Multichannel) {
            continue;
        }
        for (CatalogTrack& track : area.tracks) {
            if (track.track_num != 1 || !track.has_sidecar) {
                continue;
            }
            const TrackSidecarRef ref{iso.iso_sha256_prefix, area.area_type, track.track_num};
            if (sidecars.Presence(ref) != SidecarPresence::Present) {
                continue;
            }
            const std::vector<std::uint8_t> current = sidecars.ReadId3(ref);
            const std::optional<std::vector<std::uint8_t>> filled = FillMissingTextFrames(current, track.default_id3);
            if (!filled) {
                continue;
            }
            sidecars.WriteId3Atomic(ref, *filled);
            const ResolvedTrack resolved = sidecars.ResolveTrack(track.audio_bytes, iso.mtime_ft, ref, track.default_id3);
            track.has_sidecar = resolved.presence != SidecarPresence::Absent;
            track.sidecar_size = resolved.id3.size();
            track.sidecar_mtime_ft = resolved.last_write_ft;
        }
    }
}

void RemoveEmptyMultichannelLeadSidecar(SidecarStore& sidecars, const std::wstring& iso_path) {
    const TrackSidecarRef track{IsoSha256Prefix(iso_path), AreaType::Multichannel, 1};
    if (sidecars.Presence(track) != SidecarPresence::Empty) {
        return;
    }
    DeleteFileW(sidecars.Id3Path(track).c_str());
}

std::uint64_t NowFileTime() {
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    return (static_cast<std::uint64_t>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
}

const char* kSchemaSql = R"SQL(
CREATE TABLE IF NOT EXISTS meta (
  key TEXT PRIMARY KEY,
  value TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS isos (
  id INTEGER PRIMARY KEY,
  source_path TEXT NOT NULL UNIQUE,
  iso_sha256_prefix TEXT NOT NULL,
  file_size INTEGER NOT NULL,
  mtime_ft INTEGER NOT NULL,
  album_folder_name TEXT NOT NULL,
  master_toc_blob BLOB,
  last_verified_ft INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS areas (
  id INTEGER PRIMARY KEY,
  iso_id INTEGER NOT NULL REFERENCES isos(id) ON DELETE CASCADE,
  area_type TEXT NOT NULL CHECK (area_type IN ('2CH', 'MCH')),
  channel_count INTEGER NOT NULL,
  frame_format INTEGER NOT NULL,
  folder_name TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS tracks (
  id INTEGER PRIMARY KEY,
  area_id INTEGER NOT NULL REFERENCES areas(id) ON DELETE CASCADE,
  track_num INTEGER NOT NULL,
  filename TEXT NOT NULL,
  start_lsn INTEGER NOT NULL,
  end_lsn INTEGER NOT NULL,
  start_frame INTEGER NOT NULL,
  frame_count INTEGER NOT NULL,
  audio_bytes INTEGER NOT NULL,
  default_id3_blob BLOB NOT NULL,
  has_sidecar INTEGER NOT NULL DEFAULT 0,
  sidecar_size INTEGER NOT NULL DEFAULT 0,
  sidecar_mtime_ft INTEGER NOT NULL DEFAULT 0,
  UNIQUE(area_id, track_num)
);
CREATE INDEX IF NOT EXISTS idx_areas_iso_id ON areas(iso_id);
CREATE INDEX IF NOT EXISTS idx_tracks_area_id ON tracks(area_id);
)SQL";

void InitSchema(sqlite3* db) {
    {
        Statement mode(db, "PRAGMA journal_mode=WAL");
        Check(db, sqlite3_step(mode.raw));
        const auto* text = sqlite3_column_text(mode.raw, 0);
        if (text == nullptr || std::string(reinterpret_cast<const char*>(text)) != "wal") {
            throw CatalogError("failed to enable SQLite WAL mode");
        }
    }
    Exec(db, "PRAGMA synchronous=NORMAL");
    Exec(db, "PRAGMA foreign_keys=ON");
    Exec(db, "PRAGMA busy_timeout=5000");
    {
        Statement flag(db, "PRAGMA foreign_keys");
        Check(db, sqlite3_step(flag.raw));
        if (sqlite3_column_int(flag.raw, 0) != 1) {
            throw CatalogError("failed to enable SQLite foreign keys");
        }
    }
    Exec(db, kSchemaSql);
    std::string version;
    {
        Statement read(db, "SELECT value FROM meta WHERE key = 'schema_version'");
        const int rc = sqlite3_step(read.raw);
        if (rc == SQLITE_ROW) {
            version = ColumnUtf8(read.raw, 0);
        } else {
            Check(db, rc);
        }
    }
    if (version.empty()) {
        Exec(db, "INSERT INTO meta(key, value) VALUES ('schema_version', '1')");
    } else if (version != "1") {
        throw CatalogError("catalog schema version is unsupported");
    }
}

std::vector<std::wstring> PathsOf(const CatalogIso& iso) {
    std::vector<std::wstring> paths;
    paths.push_back(L"\\" + iso.album_folder_name);
    for (const CatalogArea& area : iso.areas) {
        if (!area.folder_name.empty()) {
            paths.push_back(L"\\" + iso.album_folder_name + L"\\" + area.folder_name);
        }
        for (const CatalogTrack& track : area.tracks) {
            paths.push_back(VirtualTrackPath(iso, area, track));
        }
    }
    return paths;
}

void ReadTree(sqlite3* db, sqlite3_stmt* statement, VirtualTree& tree) {
    std::size_t iso_index = static_cast<std::size_t>(-1);
    std::size_t area_index = static_cast<std::size_t>(-1);
    int step = SQLITE_DONE;
    for (;;) {
        step = sqlite3_step(statement);
        if (step != SQLITE_ROW) {
            break;
        }
        const std::int64_t iso_id = sqlite3_column_int64(statement, 0);
        if (iso_index == static_cast<std::size_t>(-1) || tree.isos[iso_index].id != iso_id) {
            CatalogIso iso;
            iso.id = iso_id;
            iso.source_path = ColumnWide(statement, 1);
            iso.iso_sha256_prefix = ColumnUtf8(statement, 2);
            iso.file_size = ColumnU64(statement, 3);
            iso.mtime_ft = ColumnU64(statement, 4);
            iso.album_folder_name = ColumnWide(statement, 5);
            tree.isos.push_back(std::move(iso));
            iso_index = tree.isos.size() - 1;
            area_index = static_cast<std::size_t>(-1);
        }
        if (sqlite3_column_type(statement, 6) == SQLITE_NULL) {
            continue;
        }
        const std::int64_t area_id = sqlite3_column_int64(statement, 6);
        if (area_index == static_cast<std::size_t>(-1) || tree.isos[iso_index].areas[area_index].id != area_id) {
            CatalogArea area;
            area.id = area_id;
            const std::string kind = ColumnUtf8(statement, 7);
            area.area_type = kind == "MCH" ? AreaType::Multichannel : AreaType::Stereo;
            area.channel_count = static_cast<std::uint8_t>(sqlite3_column_int(statement, 8));
            area.frame_format = static_cast<FrameFormat>(sqlite3_column_int(statement, 9));
            area.folder_name = ColumnWide(statement, 10);
            tree.isos[iso_index].areas.push_back(std::move(area));
            area_index = tree.isos[iso_index].areas.size() - 1;
        }
        if (sqlite3_column_type(statement, 11) == SQLITE_NULL) {
            continue;
        }
        CatalogTrack track;
        track.id = sqlite3_column_int64(statement, 11);
        track.track_num = static_cast<std::uint8_t>(sqlite3_column_int(statement, 12));
        track.filename = ColumnWide(statement, 13);
        track.start_lsn = static_cast<std::uint32_t>(ColumnU64(statement, 14));
        track.end_lsn = static_cast<std::uint32_t>(ColumnU64(statement, 15));
        track.start_frame = static_cast<std::uint32_t>(ColumnU64(statement, 16));
        track.frame_count = static_cast<std::uint32_t>(ColumnU64(statement, 17));
        track.audio_bytes = ColumnU64(statement, 18);
        track.default_id3 = ColumnBlob(statement, 19);
        track.has_sidecar = sqlite3_column_int(statement, 20) != 0;
        track.sidecar_size = ColumnU64(statement, 21);
        track.sidecar_mtime_ft = ColumnU64(statement, 22);
        tree.isos[iso_index].areas[area_index].tracks.push_back(std::move(track));
    }
    Check(db, step);
}

const char* kTreeSql =
    "SELECT i.id, i.source_path, i.iso_sha256_prefix, i.file_size, i.mtime_ft, i.album_folder_name, "
    "a.id, a.area_type, a.channel_count, a.frame_format, a.folder_name, "
    "t.id, t.track_num, t.filename, t.start_lsn, t.end_lsn, t.start_frame, t.frame_count, t.audio_bytes, "
    "t.default_id3_blob, t.has_sidecar, t.sidecar_size, t.sidecar_mtime_ft "
    "FROM isos i "
    "LEFT JOIN areas a ON a.iso_id = i.id "
    "LEFT JOIN tracks t ON t.area_id = a.id ";

bool FolderTaken(sqlite3* db, const std::wstring& folder, const std::wstring& source_path) {
    Statement statement(
        db, "SELECT 1 FROM isos WHERE album_folder_name = ?2 COLLATE NOCASE AND source_path != ?1 COLLATE NOCASE");
    BindWide(statement.raw, 1, source_path);
    BindWide(statement.raw, 2, folder);
    const int rc = sqlite3_step(statement.raw);
    if (rc == SQLITE_ROW) {
        return true;
    }
    Check(db, rc);
    return false;
}

std::wstring HashSuffix(std::wstring_view source_path, std::size_t hex_chars) {
    const std::string prefix = IsoSha256Prefix(source_path);
    const std::size_t count = std::min(hex_chars, prefix.size());
    return L"_" + std::wstring(prefix.begin(), prefix.begin() + static_cast<std::ptrdiff_t>(count));
}

void DisambiguateFilenames(std::vector<CatalogTrack>& tracks) {
    std::map<std::wstring, int> seen;
    for (CatalogTrack& track : tracks) {
        const std::wstring key = Lower(track.filename);
        const int count = seen[key]++;
        if (count == 0) {
            continue;
        }
        const std::wstring mark = L"_" + std::to_wstring(track.track_num);
        const auto dot = track.filename.rfind(L'.');
        if (dot == std::wstring::npos) {
            track.filename += mark;
        } else {
            track.filename.insert(dot, mark);
        }
    }
}

std::wstring SanitizeAlbumPath(std::wstring_view folder) {
    std::wstring result;
    std::wstring component;
    const auto flush = [&]() {
        if (component.empty()) {
            return;
        }
        if (!result.empty()) {
            result.push_back(L'\\');
        }
        result += SanitizeNtfsComponent(component, L"Album");
        component.clear();
    };
    for (wchar_t ch : folder) {
        if (ch == L'\\' || ch == L'/') {
            flush();
        } else {
            component.push_back(ch);
        }
    }
    flush();
    if (result.empty()) {
        return L"Album";
    }
    return result;
}

std::wstring SuffixLastComponent(std::wstring path, const std::wstring& source_path, std::size_t hex_chars) {
    const auto slash = path.find_last_of(L'\\');
    const std::wstring head = slash == std::wstring::npos ? std::wstring() : path.substr(0, slash + 1);
    std::wstring tail = slash == std::wstring::npos ? std::move(path) : path.substr(slash + 1);
    tail += HashSuffix(source_path, hex_chars);
    if (tail.size() > 255) {
        tail.resize(255);
    }
    return head + tail;
}

std::wstring NormalizeAlbumFolder(sqlite3* db, std::wstring folder, const std::wstring& source_path) {
    folder = SanitizeAlbumPath(folder);
    if (!FolderTaken(db, folder, source_path)) {
        return folder;
    }
    const std::wstring short_suffix = SuffixLastComponent(folder, source_path, 8);
    if (!FolderTaken(db, short_suffix, source_path)) {
        return short_suffix;
    }
    return SuffixLastComponent(folder, source_path, 16);
}

bool UnderRoot(const std::wstring& path, const std::wstring& root);

// Directories between the ISO root and the file are preserved. The leaf is the file stem.
std::wstring RelativeAlbumFolder(const std::wstring& iso_path, const std::vector<std::wstring>& roots) {
    std::wstring root;
    for (const std::wstring& candidate : roots) {
        if (UnderRoot(iso_path, candidate) && candidate.size() > root.size()) {
            root = candidate;
        }
    }
    std::wstring relative;
    if (!root.empty()) {
        relative = iso_path.substr(root.size() + 1);
    } else {
        const auto slash = iso_path.find_last_of(L"\\/");
        relative = slash == std::wstring::npos ? iso_path : iso_path.substr(slash + 1);
    }
    if (EndsWithIso(relative)) {
        relative.resize(relative.size() - 4);
    }
    return SanitizeAlbumPath(relative);
}

void AppendArea(
    CatalogIso& iso,
    const Disc& disc,
    const Area& area,
    const ServiceConfig& config,
    const SidecarStore* sidecars) {
    if (config.area_mode == AreaMode::StereoOnly && area.type != AreaType::Stereo) {
        return;
    }
    if (config.area_mode == AreaMode::MultichannelOnly && area.type != AreaType::Multichannel) {
        return;
    }
    CatalogArea catalog_area;
    catalog_area.area_type = area.type;
    catalog_area.channel_count = area.channel_count;
    catalog_area.frame_format = area.frame_format;
    if (config.area_mode == AreaMode::Both) {
        catalog_area.folder_name = area.type == AreaType::Stereo ? L"Stereo" : L"Multichannel";
    }
    for (const Track& track : area.tracks) {
        CatalogTrack row;
        row.track_num = track.number == 0 ? 1 : track.number;
        row.filename = MakeTrackFilename(row.track_num, Utf8ToWide(track.text.title));
        row.start_lsn = track.start_lsn;
        row.end_lsn = track.length_lsn == 0 ? track.start_lsn : track.start_lsn + track.length_lsn - 1;
        row.start_frame = track.start_frame;
        row.frame_count = track.frame_count;
        row.audio_bytes = DsfAudioBytes(track.frame_count, area.channel_count);
        row.default_id3 = SynthesizeDefaultId3(disc, area, track, config);
        if (sidecars != nullptr) {
            const TrackSidecarRef ref{iso.iso_sha256_prefix, area.type, row.track_num};
            const ResolvedTrack resolved = sidecars->ResolveTrack(row.audio_bytes, 0, ref, row.default_id3);
            if (resolved.presence != SidecarPresence::Absent) {
                row.has_sidecar = true;
                row.sidecar_size = resolved.id3.size();
                row.sidecar_mtime_ft = resolved.last_write_ft;
            }
        }
        catalog_area.tracks.push_back(std::move(row));
    }
    DisambiguateFilenames(catalog_area.tracks);
    iso.areas.push_back(std::move(catalog_area));
}

struct FoundIso {
    std::wstring path;
    std::uint64_t size = 0;
    std::uint64_t mtime = 0;
};

FoundIso StatIso(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info) == FALSE) {
        throw CatalogError("failed to stat ISO");
    }
    FoundIso found;
    found.path = path;
    found.size = (static_cast<std::uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
    found.mtime = (static_cast<std::uint64_t>(info.ftLastWriteTime.dwHighDateTime) << 32) | info.ftLastWriteTime.dwLowDateTime;
    return found;
}

void EnumerateIsos(const std::wstring& directory, std::vector<FoundIso>& out) {
    WIN32_FIND_DATAW data{};
    const HANDLE find = FindFirstFileW((directory + L"\\*").c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) {
        return;
    }
    do {
        if (std::wcscmp(data.cFileName, L".") == 0 || std::wcscmp(data.cFileName, L"..") == 0) {
            continue;
        }
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            continue;
        }
        const std::wstring child = directory + L"\\" + data.cFileName;
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            EnumerateIsos(child, out);
        } else if (EndsWithIso(data.cFileName)) {
            FoundIso found;
            found.path = FullPath(child);
            found.size = (static_cast<std::uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
            found.mtime = (static_cast<std::uint64_t>(data.ftLastWriteTime.dwHighDateTime) << 32) | data.ftLastWriteTime.dwLowDateTime;
            out.push_back(std::move(found));
        }
    } while (FindNextFileW(find, &data) != FALSE);
    FindClose(find);
}

bool UnderRoot(const std::wstring& path, const std::wstring& root) {
    if (path.size() <= root.size() || path[root.size()] != L'\\') {
        return false;
    }
    return _wcsnicmp(path.c_str(), root.c_str(), root.size()) == 0;
}

}  // namespace

CatalogError::CatalogError(const std::string& message) : std::runtime_error(message) {}

std::wstring SanitizeNtfsComponent(std::wstring_view name, std::wstring_view fallback) {
    std::wstring cleaned;
    cleaned.reserve(name.size());
    for (wchar_t ch : name) {
        if (ch >= 32 && std::wcschr(L"<>:\"/\\|?*", ch) == nullptr) {
            cleaned.push_back(ch);
        }
    }
    StripTail(cleaned);
    std::wstring extension;
    const auto dot = cleaned.rfind(L'.');
    if (dot != std::wstring::npos && dot > 0) {
        extension = cleaned.substr(dot);
        cleaned.resize(dot);
        StripTail(cleaned);
    }
    if (IsReservedBase(cleaned)) {
        cleaned.push_back(L'_');
    }
    if (cleaned.empty() || cleaned == L"." || cleaned == L"..") {
        return FallbackName(fallback);
    }
    if (cleaned.size() + extension.size() > 255) {
        const std::size_t room = extension.size() >= 255 ? 0 : 255 - extension.size();
        cleaned.resize(std::min(cleaned.size(), room));
        StripTail(cleaned);
        if (cleaned.empty()) {
            return FallbackName(fallback);
        }
    }
    return cleaned + extension;
}

std::string IsoSha256Prefix(std::wstring_view absolute_path) {
    const std::string utf8 = WideToUtf8(absolute_path);
    return Sha256Hex(reinterpret_cast<const std::uint8_t*>(utf8.data()), utf8.size()).substr(0, 16);
}

std::uint64_t DsfAudioBytes(std::uint32_t frame_count, std::uint8_t channel_count) {
    if (frame_count == 0 || channel_count == 0) {
        return 0;
    }
    const std::uint64_t channel_bytes = static_cast<std::uint64_t>(frame_count) * kSacdFrameBytesPerChannel;
    const std::uint64_t blocks = (channel_bytes + kDsfBlockBytes - 1) / kDsfBlockBytes;
    return blocks * kDsfBlockBytes * channel_count;
}

std::wstring VirtualTrackPath(const CatalogIso& iso, const CatalogArea& area, const CatalogTrack& track) {
    std::wstring path = L"\\" + iso.album_folder_name;
    if (!area.folder_name.empty()) {
        path += L"\\";
        path += area.folder_name;
    }
    path += L"\\";
    path += track.filename;
    return path;
}

struct CatalogStore::Impl {
    sqlite3* db = nullptr;
    ~Impl() {
        if (db != nullptr) {
            sqlite3_close(db);
            db = nullptr;
        }
    }

    std::optional<CatalogIso> LoadOne(const std::wstring& source_path) {
        const std::string sql = std::string(kTreeSql) + "WHERE i.source_path = ? COLLATE NOCASE ORDER BY a.id, t.track_num";
        Statement statement(db, sql.c_str());
        BindWide(statement.raw, 1, source_path);
        VirtualTree tree;
        ReadTree(db, statement.raw, tree);
        if (tree.isos.empty()) {
            return std::nullopt;
        }
        return std::move(tree.isos.front());
    }

    void DeletePath(const std::wstring& source_path) {
        Statement statement(db, "DELETE FROM isos WHERE source_path = ?");
        BindWide(statement.raw, 1, source_path);
        Check(db, sqlite3_step(statement.raw));
    }

    void InsertIso(const CatalogIso& iso) {
        const std::string blob = WideToUtf8(iso.album_folder_name);
        {
            Statement statement(
                db,
                "INSERT INTO isos(source_path, iso_sha256_prefix, file_size, mtime_ft, album_folder_name, master_toc_blob, last_verified_ft) "
                "VALUES (?, ?, ?, ?, ?, ?, ?)");
            BindWide(statement.raw, 1, iso.source_path);
            BindText(statement.raw, 2, iso.iso_sha256_prefix);
            sqlite3_bind_int64(statement.raw, 3, static_cast<sqlite3_int64>(iso.file_size));
            sqlite3_bind_int64(statement.raw, 4, static_cast<sqlite3_int64>(iso.mtime_ft));
            BindWide(statement.raw, 5, iso.album_folder_name);
            sqlite3_bind_blob(statement.raw, 6, blob.data(), static_cast<int>(blob.size()), SQLITE_TRANSIENT);
            sqlite3_bind_int64(statement.raw, 7, static_cast<sqlite3_int64>(NowFileTime()));
            Check(db, sqlite3_step(statement.raw));
        }
        const sqlite3_int64 iso_id = sqlite3_last_insert_rowid(db);
        for (const CatalogArea& area : iso.areas) {
            sqlite3_int64 area_id = 0;
            {
                Statement statement(
                    db,
                    "INSERT INTO areas(iso_id, area_type, channel_count, frame_format, folder_name) VALUES (?, ?, ?, ?, ?)");
                sqlite3_bind_int64(statement.raw, 1, iso_id);
                BindText(statement.raw, 2, area.area_type == AreaType::Multichannel ? "MCH" : "2CH");
                sqlite3_bind_int(statement.raw, 3, area.channel_count);
                sqlite3_bind_int(statement.raw, 4, static_cast<int>(area.frame_format));
                BindWide(statement.raw, 5, area.folder_name);
                Check(db, sqlite3_step(statement.raw));
                area_id = sqlite3_last_insert_rowid(db);
            }
            for (const CatalogTrack& track : area.tracks) {
                Statement statement(
                    db,
                    "INSERT INTO tracks(area_id, track_num, filename, start_lsn, end_lsn, start_frame, frame_count, audio_bytes, "
                    "default_id3_blob, has_sidecar, sidecar_size, sidecar_mtime_ft) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
                sqlite3_bind_int64(statement.raw, 1, area_id);
                sqlite3_bind_int(statement.raw, 2, track.track_num);
                BindWide(statement.raw, 3, track.filename);
                sqlite3_bind_int64(statement.raw, 4, track.start_lsn);
                sqlite3_bind_int64(statement.raw, 5, track.end_lsn);
                sqlite3_bind_int64(statement.raw, 6, track.start_frame);
                sqlite3_bind_int64(statement.raw, 7, track.frame_count);
                sqlite3_bind_int64(statement.raw, 8, static_cast<sqlite3_int64>(track.audio_bytes));
                BindBlob(statement.raw, 9, track.default_id3);
                sqlite3_bind_int(statement.raw, 10, track.has_sidecar ? 1 : 0);
                sqlite3_bind_int64(statement.raw, 11, static_cast<sqlite3_int64>(track.sidecar_size));
                sqlite3_bind_int64(statement.raw, 12, static_cast<sqlite3_int64>(track.sidecar_mtime_ft));
                Check(db, sqlite3_step(statement.raw));
            }
        }
    }
};

CatalogStore::CatalogStore(std::wstring database_path) : impl_(std::make_unique<Impl>()) {
    EnsureParentDirectory(database_path);
    if (sqlite3_open16(database_path.c_str(), &impl_->db) != SQLITE_OK) {
        const char* message = impl_->db == nullptr ? "failed to open catalog" : sqlite3_errmsg(impl_->db);
        std::string text = message == nullptr ? "failed to open catalog" : message;
        if (impl_->db != nullptr) {
            sqlite3_close(impl_->db);
            impl_->db = nullptr;
        }
        throw CatalogError(text);
    }
    InitSchema(impl_->db);
}

CatalogStore::~CatalogStore() = default;

VirtualTree CatalogStore::LoadVirtualTree() {
    const std::string sql = std::string(kTreeSql) + "ORDER BY i.id, a.id, t.track_num";
    Statement statement(impl_->db, sql.c_str());
    VirtualTree tree;
    {
        Statement count(impl_->db, "SELECT COUNT(*) FROM isos");
        if (sqlite3_step(count.raw) == SQLITE_ROW) {
            tree.isos.reserve(static_cast<std::size_t>(sqlite3_column_int64(count.raw, 0)));
        }
    }
    ReadTree(impl_->db, statement.raw, tree);
    return tree;
}

void CatalogStore::ReplaceIso(CatalogIso iso) {
    if (iso.source_path.empty()) {
        throw CatalogError("catalog ISO path is empty");
    }
    if (iso.iso_sha256_prefix.size() != 16) {
        iso.iso_sha256_prefix = IsoSha256Prefix(iso.source_path);
    }
    for (char ch : iso.iso_sha256_prefix) {
        const bool hex = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
        if (!hex) {
            throw CatalogError("ISO SHA-256 prefix is invalid");
        }
    }
    iso.album_folder_name = NormalizeAlbumFolder(impl_->db, iso.album_folder_name, iso.source_path);
    for (CatalogArea& area : iso.areas) {
        if (!area.folder_name.empty()) {
            area.folder_name = SanitizeNtfsComponent(area.folder_name, L"Area");
        }
        for (CatalogTrack& track : area.tracks) {
            if (track.track_num == 0) {
                track.track_num = 1;
            }
            if (track.filename.empty()) {
                track.filename = MakeTrackFilename(track.track_num, L"Track");
            } else {
                track.filename = SanitizeNtfsComponent(track.filename, L"Track");
                if (!EndsWithDsf(track.filename)) {
                    track.filename += L".dsf";
                }
            }
        }
        DisambiguateFilenames(area.tracks);
    }

    Transaction transaction(impl_->db);
    if (const std::optional<CatalogIso> existing = impl_->LoadOne(iso.source_path)) {
        impl_->DeletePath(existing->source_path);
    }
    impl_->DeletePath(iso.source_path);
    impl_->InsertIso(iso);
    transaction.Commit();
}

void CatalogStore::UpdateTrackSidecar(
    std::int64_t track_id,
    bool has_sidecar,
    std::uint64_t sidecar_size,
    std::uint64_t sidecar_mtime_ft) {
    Statement statement(
        impl_->db,
        "UPDATE tracks SET has_sidecar = ?, sidecar_size = ?, sidecar_mtime_ft = ? WHERE id = ?");
    sqlite3_bind_int(statement.raw, 1, has_sidecar ? 1 : 0);
    sqlite3_bind_int64(statement.raw, 2, static_cast<sqlite3_int64>(sidecar_size));
    sqlite3_bind_int64(statement.raw, 3, static_cast<sqlite3_int64>(sidecar_mtime_ft));
    sqlite3_bind_int64(statement.raw, 4, track_id);
    Check(impl_->db, sqlite3_step(statement.raw));
    if (sqlite3_changes(impl_->db) == 0) {
        throw CatalogError("catalog track was not found");
    }
}

IsoSyncDiff CatalogStore::SyncIsoRoots(const std::vector<std::wstring>& iso_roots, const ServiceConfig& config) {
    std::map<std::wstring, FoundIso> found;
    std::vector<std::wstring> live_roots;
    for (const std::wstring& root : iso_roots) {
        if (root.empty()) {
            continue;
        }
        const std::wstring full = FullPath(root);
        const DWORD attributes = GetFileAttributesW(full.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) {
            continue;
        }
        if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            live_roots.push_back(full);
            std::vector<FoundIso> nested;
            EnumerateIsos(full, nested);
            for (FoundIso& iso : nested) {
                found[Lower(iso.path)] = std::move(iso);
            }
        } else if (EndsWithIso(full)) {
            found[Lower(full)] = StatIso(full);
        }
    }

    struct Known {
        std::wstring path;
        std::uint64_t size = 0;
        std::uint64_t mtime = 0;
        std::wstring folder;
    };
    std::map<std::wstring, Known> known;
    {
        Statement statement(impl_->db, "SELECT source_path, file_size, mtime_ft, album_folder_name FROM isos");
        while (sqlite3_step(statement.raw) == SQLITE_ROW) {
            Known row;
            row.path = ColumnWide(statement.raw, 0);
            row.size = ColumnU64(statement.raw, 1);
            row.mtime = ColumnU64(statement.raw, 2);
            row.folder = ColumnWide(statement.raw, 3);
            known[Lower(row.path)] = std::move(row);
        }
    }

    std::vector<FoundIso> ordered;
    ordered.reserve(found.size());
    for (auto& entry : found) {
        ordered.push_back(std::move(entry.second));
    }
    std::sort(ordered.begin(), ordered.end(), [](const FoundIso& left, const FoundIso& right) {
        return _wcsicmp(left.path.c_str(), right.path.c_str()) < 0;
    });

    std::unique_ptr<SidecarStore> sidecars;
    if (!config.data_dir.empty()) {
        sidecars = std::make_unique<SidecarStore>(config.data_dir);
    }
    const bool refresh_text = ReadMeta(impl_->db, "text_parser_revision") != kTextParserRevision;

    IsoSyncDiff diff;
    const auto record_diff = [&](const std::vector<std::wstring>& old_paths, const std::vector<std::wstring>& new_paths) {
        std::set<std::wstring> old_set(old_paths.begin(), old_paths.end());
        std::set<std::wstring> new_set(new_paths.begin(), new_paths.end());
        for (const std::wstring& path : new_set) {
            if (old_set.find(path) == old_set.end()) {
                diff.added.push_back(path);
            } else {
                diff.updated.push_back(path);
            }
        }
        for (const std::wstring& path : old_set) {
            if (new_set.find(path) == new_set.end()) {
                diff.removed.push_back(path);
            }
        }
    };
    std::set<std::wstring> seen;
    bool parsed_all = true;
    for (const FoundIso& iso_file : ordered) {
        const std::wstring key = Lower(iso_file.path);
        seen.insert(key);
        const std::wstring assigned = NormalizeAlbumFolder(
            impl_->db, RelativeAlbumFolder(iso_file.path, live_roots), iso_file.path);
        const auto previous = known.find(key);
        if (!refresh_text && previous != known.end() && previous->second.size == iso_file.size &&
            previous->second.mtime == iso_file.mtime) {
            if (_wcsicmp(previous->second.folder.c_str(), assigned.c_str()) != 0) {
                if (const std::optional<CatalogIso> old = impl_->LoadOne(iso_file.path)) {
                    CatalogIso renamed = *old;
                    renamed.album_folder_name = assigned;
                    const std::vector<std::wstring> old_paths = PathsOf(*old);
                    ReplaceIso(std::move(renamed));
                    const std::optional<CatalogIso> stored = impl_->LoadOne(iso_file.path);
                    record_diff(old_paths, stored ? PathsOf(*stored) : std::vector<std::wstring>{});
                }
            }
            continue;
        }
        try {
            if (refresh_text && sidecars) {
                RemoveEmptyMultichannelLeadSidecar(*sidecars, iso_file.path);
            }
            FileIso image(iso_file.path);
            const Disc disc = ParseScarletBook(image, iso_file.path);
            CatalogIso iso;
            iso.source_path = iso_file.path;
            iso.iso_sha256_prefix = IsoSha256Prefix(iso_file.path);
            iso.file_size = iso_file.size;
            iso.mtime_ft = iso_file.mtime;
            iso.album_folder_name = assigned;
            if (disc.stereo) {
                AppendArea(iso, disc, *disc.stereo, config, sidecars.get());
            }
            if (disc.multichannel) {
                AppendArea(iso, disc, *disc.multichannel, config, sidecars.get());
            }
            if (refresh_text && sidecars) {
                RepairMultichannelLeadSidecar(*sidecars, iso);
            }
            if (refresh_text) {
                const std::uint64_t stamped = NowFileTime();
                for (CatalogArea& area : iso.areas) {
                    for (CatalogTrack& track : area.tracks) {
                        if (!track.has_sidecar) {
                            track.sidecar_mtime_ft = stamped;
                        }
                    }
                }
            }
            const std::optional<CatalogIso> old = impl_->LoadOne(iso.source_path);
            ReplaceIso(iso);
            const std::optional<CatalogIso> stored = impl_->LoadOne(iso.source_path);
            record_diff(old ? PathsOf(*old) : std::vector<std::wstring>{}, stored ? PathsOf(*stored) : std::vector<std::wstring>{});
        } catch (const ScarletBookError&) {
            parsed_all = false;
        }
    }

    for (const auto& entry : known) {
        if (seen.find(entry.first) != seen.end()) {
            continue;
        }
        bool covered = false;
        for (const std::wstring& root : live_roots) {
            if (UnderRoot(entry.second.path, root)) {
                covered = true;
                break;
            }
        }
        if (!covered) {
            continue;
        }
        if (const std::optional<CatalogIso> old = impl_->LoadOne(entry.second.path)) {
            for (const std::wstring& path : PathsOf(*old)) {
                diff.removed.push_back(path);
            }
        }
        Transaction transaction(impl_->db);
        impl_->DeletePath(entry.second.path);
        transaction.Commit();
    }
    // A share that is not visible yet must not freeze the old track text.
    const bool offline_with_catalog = found.empty() && !known.empty();
    if (refresh_text && parsed_all && !offline_with_catalog) {
        WriteMeta(impl_->db, "text_parser_revision", kTextParserRevision);
    }
    return diff;
}

}  // namespace sacdmmvfs
