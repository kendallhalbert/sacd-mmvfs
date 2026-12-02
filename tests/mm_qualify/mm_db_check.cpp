#include "mm_qualify/qualify.hpp"

#include <windows.h>
#include <shellapi.h>
#include <sqlite3.h>

#include <cstdint>
#include <cstdio>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::string WideToUtf8(std::wstring_view text) {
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

bool ParseSerial(const std::wstring& text, std::uint32_t& out) {
    std::wstring digits = text;
    int base = 10;
    if (digits.size() > 2 && digits[0] == L'0' && (digits[1] == L'x' || digits[1] == L'X')) {
        digits.erase(0, 2);
        base = 16;
    } else if (digits.find_first_of(L"abcdefABCDEF") != std::wstring::npos) {
        base = 16;
    }
    wchar_t* end = nullptr;
    const unsigned long long value = std::wcstoull(digits.c_str(), &end, base);
    if (end == digits.c_str() || *end != L'\0' || value > 0xFFFFFFFFull) {
        return false;
    }
    out = static_cast<std::uint32_t>(value);
    return true;
}

std::vector<std::uint8_t> ReadFileBytes(const std::wstring& path) {
    const HANDLE handle = CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        throw std::runtime_error("could not open " + WideToUtf8(path));
    }
    LARGE_INTEGER size{};
    if (GetFileSizeEx(handle, &size) == FALSE || size.QuadPart < 0 || size.QuadPart > 64 * 1024 * 1024) {
        CloseHandle(handle);
        throw std::runtime_error("could not read " + WideToUtf8(path));
    }
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size.QuadPart));
    DWORD read = 0;
    const BOOL ok = bytes.empty() ? TRUE : ReadFile(handle, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr);
    CloseHandle(handle);
    if (ok == FALSE || read != bytes.size()) {
        throw std::runtime_error("could not read " + WideToUtf8(path));
    }
    return bytes;
}

struct TempDatabase {
    std::wstring path;
    ~TempDatabase() {
        if (!path.empty()) {
            DeleteFileW(path.c_str());
            DeleteFileW((path + L"-wal").c_str());
            DeleteFileW((path + L"-shm").c_str());
        }
    }
};

void CopyIfExists(const std::wstring& source, const std::wstring& destination) {
    if (GetFileAttributesW(source.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return;
    }
    if (CopyFileW(source.c_str(), destination.c_str(), FALSE) == FALSE) {
        throw std::runtime_error("could not copy " + WideToUtf8(source));
    }
}

TempDatabase CopyDatabase(const std::wstring& source) {
    wchar_t directory[MAX_PATH] = {};
    if (GetTempPathW(MAX_PATH, directory) == 0) {
        throw std::runtime_error("could not locate the temp directory");
    }
    wchar_t file[MAX_PATH] = {};
    if (GetTempFileNameW(directory, L"mm5", 0, file) == 0) {
        throw std::runtime_error("could not create a temp database");
    }
    TempDatabase copy;
    copy.path = file;
    CopyIfExists(source, copy.path);
    CopyIfExists(source + L"-wal", copy.path + L"-wal");
    CopyIfExists(source + L"-shm", copy.path + L"-shm");
    return copy;
}

void Usage() {
    std::fprintf(
        stderr,
        "usage: mm_db_check --db PATH --serial 0xA1B2C3D4 [--area-mode Both]\n"
        "           [--min-dsf N] [--require-replaygain]\n"
        "           [--gain-sidecar SONGPATH ID3PATH]\n"
        "           [--expect-title SONGPATH TITLE]\n"
        "           [--expect-artist SONGPATH ARTIST]\n"
        "           [--expect-album SONGPATH ALBUM]\n"
        "           [--expect-rating SONGPATH RATING]\n"
        "           [--expect-custom SONGPATH Custom1 VALUE]\n"
        "           [--expect-apic SONGPATH]\n");
}

sacdmmvfs::TagExpectation& Expect(std::vector<sacdmmvfs::TagExpectation>& tags, const std::string& path) {
    for (sacdmmvfs::TagExpectation& tag : tags) {
        if (tag.song_path == path) {
            return tag;
        }
    }
    tags.push_back(sacdmmvfs::TagExpectation{});
    tags.back().song_path = path;
    return tags.back();
}

}  // namespace

int main() {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv == nullptr) {
        return 2;
    }
    std::wstring db_path;
    std::uint32_t serial = 0;
    bool have_serial = false;
    sacdmmvfs::DbExpectations expect;
    try {
        for (int index = 1; index < argc; ++index) {
            const std::wstring arg = argv[index];
            const auto need = [&](int count) {
                if (index + count >= argc) {
                    throw std::runtime_error("missing argument for " + WideToUtf8(arg));
                }
            };
            if (arg == L"--db") {
                need(1);
                db_path = argv[++index];
            } else if (arg == L"--serial") {
                need(1);
                if (!ParseSerial(argv[++index], serial)) {
                    throw std::runtime_error("volume serial is not a uint32");
                }
                have_serial = true;
            } else if (arg == L"--drive") {
                need(1);
                ++index;
            } else if (arg == L"--area-mode") {
                need(1);
                const std::wstring mode = argv[++index];
                expect.check_distinct_albums = mode == L"Both";
            } else if (arg == L"--min-dsf") {
                need(1);
                expect.min_dsf_count = std::stoi(argv[++index]);
            } else if (arg == L"--require-replaygain") {
                expect.require_replaygain = true;
            } else if (arg == L"--gain-sidecar") {
                need(2);
                const std::string song = WideToUtf8(argv[++index]);
                const std::vector<std::uint8_t> bytes = ReadFileBytes(argv[++index]);
                sacdmmvfs::GainSidecar gain;
                gain.song_path = song;
                gain.tag = sacdmmvfs::ParseId3(bytes.data(), bytes.size());
                expect.gains.push_back(std::move(gain));
            } else if (arg == L"--expect-title" || arg == L"--expect-artist" || arg == L"--expect-album") {
                need(2);
                const std::string song = WideToUtf8(argv[++index]);
                const std::string value = WideToUtf8(argv[++index]);
                sacdmmvfs::TagExpectation& tag = Expect(expect.tags, song);
                if (arg == L"--expect-title") {
                    tag.title = value;
                } else if (arg == L"--expect-artist") {
                    tag.artist = value;
                } else {
                    tag.album = value;
                }
            } else if (arg == L"--expect-rating") {
                need(2);
                const std::string song = WideToUtf8(argv[++index]);
                Expect(expect.tags, song).rating = std::stoi(argv[++index]);
            } else if (arg == L"--expect-custom") {
                need(3);
                const std::string song = WideToUtf8(argv[++index]);
                const std::string field = WideToUtf8(argv[++index]);
                const std::string value = WideToUtf8(argv[++index]);
                Expect(expect.tags, song).custom.emplace_back(field, value);
            } else if (arg == L"--expect-apic") {
                need(1);
                Expect(expect.tags, WideToUtf8(argv[++index])).require_cover = true;
            } else if (arg == L"--help" || arg == L"-h") {
                Usage();
                LocalFree(argv);
                return 2;
            } else {
                throw std::runtime_error("unknown argument " + WideToUtf8(arg));
            }
        }
        if (db_path.empty() || !have_serial) {
            throw std::runtime_error("--db and --serial are required");
        }
        expect.volume_serial = serial;
        const TempDatabase copy = CopyDatabase(db_path);
        sqlite3* database = nullptr;
        const std::string utf8 = WideToUtf8(copy.path);
        if (sqlite3_open_v2(utf8.c_str(), &database, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
            const std::string message = database == nullptr ? "could not open the database copy" : sqlite3_errmsg(database);
            sqlite3_close(database);
            throw std::runtime_error(message);
        }
        sqlite3_exec(database, "PRAGMA query_only=ON", nullptr, nullptr, nullptr);
        const sacdmmvfs::DbReport report = sacdmmvfs::InspectDatabase(database, expect);
        sqlite3_close(database);
        std::cout << "serial " << report.expected_serial << (report.serial_found ? " found" : " missing") << "\n";
        std::cout << "dsf-count " << report.dsf_count << "\n";
        for (const std::string& failure : report.failures) {
            std::cout << "FAIL " << failure << "\n";
        }
        std::cout << (report.ok ? "PASS" : "FAIL") << "\n";
        LocalFree(argv);
        return report.ok ? 0 : 1;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "mm_db_check: %s\n", error.what());
        Usage();
        LocalFree(argv);
        return 2;
    }
}
