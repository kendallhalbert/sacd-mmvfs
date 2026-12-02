#include "mm_qualify/qualify.hpp"

#include <windows.h>
#include <shellapi.h>

#include <cstdio>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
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

void Usage() {
    std::fprintf(
        stderr,
        "usage: verify_id3_sidecars --sidecar PATH [--dsf PATH]\n"
        "           [--expect-title TEXT] [--expect-artist TEXT] [--expect-album TEXT]\n"
        "           [--expect-popm-byte N] [--expect-rating N]\n"
        "           [--expect-txxx DESC VALUE] [--expect-comm DESC TEXT] [--expect-apic]\n");
}

}  // namespace

int main() {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv == nullptr) {
        return 2;
    }
    std::wstring sidecar_path;
    std::wstring dsf_path;
    std::optional<std::string> title;
    std::optional<std::string> artist;
    std::optional<std::string> album;
    std::optional<int> popm_byte;
    std::optional<int> rating;
    std::vector<std::pair<std::string, std::string>> txxx;
    std::vector<std::pair<std::string, std::string>> comm;
    bool expect_apic = false;
    try {
        for (int index = 1; index < argc; ++index) {
            const std::wstring arg = argv[index];
            const auto need = [&](int count) {
                if (index + count >= argc) {
                    throw std::runtime_error("missing argument for " + WideToUtf8(arg));
                }
            };
            if (arg == L"--sidecar") {
                need(1);
                sidecar_path = argv[++index];
            } else if (arg == L"--dsf") {
                need(1);
                dsf_path = argv[++index];
            } else if (arg == L"--expect-title") {
                need(1);
                title = WideToUtf8(argv[++index]);
            } else if (arg == L"--expect-artist") {
                need(1);
                artist = WideToUtf8(argv[++index]);
            } else if (arg == L"--expect-album") {
                need(1);
                album = WideToUtf8(argv[++index]);
            } else if (arg == L"--expect-popm-byte") {
                need(1);
                popm_byte = std::stoi(argv[++index]);
            } else if (arg == L"--expect-rating") {
                need(1);
                rating = std::stoi(argv[++index]);
            } else if (arg == L"--expect-txxx") {
                need(2);
                const std::string description = WideToUtf8(argv[++index]);
                txxx.emplace_back(description, WideToUtf8(argv[++index]));
            } else if (arg == L"--expect-comm") {
                need(2);
                const std::string description = WideToUtf8(argv[++index]);
                comm.emplace_back(description, WideToUtf8(argv[++index]));
            } else if (arg == L"--expect-apic") {
                expect_apic = true;
            } else if (arg == L"--help" || arg == L"-h") {
                Usage();
                LocalFree(argv);
                return 2;
            } else {
                throw std::runtime_error("unknown argument " + WideToUtf8(arg));
            }
        }
        if (sidecar_path.empty()) {
            throw std::runtime_error("--sidecar is required");
        }
        const std::vector<std::uint8_t> sidecar = ReadFileBytes(sidecar_path);
        const sacdmmvfs::ParseResult tag = sacdmmvfs::ParseId3(sidecar.data(), sidecar.size());
        std::vector<std::string> failures;
        if (!tag.ok) {
            failures.push_back(tag.error);
        } else if (sidecar.empty()) {
            std::cout << "ID3 empty\n";
        } else {
            std::cout << "ID3 v2." << tag.major << " rev " << tag.revision << "\n";
            if (!tag.title.empty()) {
                std::cout << "TIT2 " << tag.title << "\n";
            }
            if (!tag.artist.empty()) {
                std::cout << "TPE1 " << tag.artist << "\n";
            }
            if (!tag.album.empty()) {
                std::cout << "TALB " << tag.album << "\n";
            }
            for (const sacdmmvfs::TxxxFrame& frame : tag.txxx) {
                std::cout << "TXXX " << frame.description << "=" << frame.value << "\n";
            }
            for (const sacdmmvfs::PopmFrame& frame : tag.popm) {
                std::cout << "POPM email=" << frame.email << " rating_byte=" << static_cast<int>(frame.rating_byte);
                if (frame.mm_rating) {
                    std::cout << " mm_rating=" << *frame.mm_rating;
                    char stars[32] = {};
                    std::snprintf(stars, sizeof stars, "%.1f", static_cast<double>(*frame.mm_rating) / 20.0);
                    std::cout << " stars=" << stars;
                }
                if (frame.counter) {
                    std::cout << " counter=" << *frame.counter;
                }
                std::cout << "\n";
            }
            for (const sacdmmvfs::CommFrame& frame : tag.comm) {
                std::cout << "COMM lang=" << frame.language << " desc=" << frame.description << " text=" << frame.text << "\n";
            }
            for (const sacdmmvfs::ApicFrame& frame : tag.apic) {
                std::cout << "APIC mime=" << frame.mime << " type=" << static_cast<int>(frame.picture_type)
                          << " description=" << frame.description << " size=" << frame.image_bytes << "\n";
            }
        }
        if (title && tag.title != *title) {
            failures.push_back("title mismatch");
        }
        if (artist && tag.artist != *artist) {
            failures.push_back("artist mismatch");
        }
        if (album && tag.album != *album) {
            failures.push_back("album mismatch");
        }
        if (popm_byte) {
            bool found = false;
            for (const sacdmmvfs::PopmFrame& frame : tag.popm) {
                if (static_cast<int>(frame.rating_byte) == *popm_byte) {
                    found = true;
                }
            }
            if (!found) {
                failures.push_back("POPM byte mismatch");
            }
        }
        if (rating) {
            bool found = false;
            for (const sacdmmvfs::PopmFrame& frame : tag.popm) {
                if (frame.mm_rating && *frame.mm_rating == *rating) {
                    found = true;
                }
            }
            if (!found) {
                failures.push_back("POPM rating mismatch");
            }
        }
        for (const auto& expected : txxx) {
            const sacdmmvfs::TxxxFrame* frame = sacdmmvfs::FindTxxx(tag, expected.first);
            if (frame == nullptr || frame->value != expected.second) {
                failures.push_back("TXXX mismatch: " + expected.first);
            }
        }
        for (const auto& expected : comm) {
            bool found = false;
            for (const sacdmmvfs::CommFrame& frame : tag.comm) {
                if (frame.description == expected.first && frame.text == expected.second) {
                    found = true;
                }
            }
            if (!found) {
                failures.push_back("COMM mismatch: " + expected.first);
            }
        }
        if (expect_apic && tag.apic.empty()) {
            failures.push_back("APIC is missing");
        }
        if (!dsf_path.empty()) {
            const std::vector<std::uint8_t> dsf = ReadFileBytes(dsf_path);
            const sacdmmvfs::DsfSidecarCheck check = sacdmmvfs::CheckDsfHeader(dsf.data(), dsf.size(), sidecar.size());
            std::cout << "DSF total_file_size=" << check.total_file_size << " metadata_offset=" << check.metadata_offset
                      << " sidecar_bytes=" << sidecar.size() << " match=" << (check.ok ? "yes" : "no") << "\n";
            if (!check.ok) {
                failures.push_back(check.error);
            }
        }
        for (const std::string& failure : failures) {
            std::cout << "FAIL " << failure << "\n";
        }
        std::cout << (failures.empty() ? "PASS" : "FAIL") << "\n";
        LocalFree(argv);
        return failures.empty() ? 0 : 1;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "verify_id3_sidecars: %s\n", error.what());
        Usage();
        LocalFree(argv);
        return 2;
    }
}
