#include "core/dst_decoder.hpp"
#include "core/iso_file.hpp"
#include "core/scarlet_book_parser.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <bcrypt.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::uint64_t LoadLe64(const std::uint8_t* source) {
    std::uint64_t value = 0;
    for (int shift = 0; shift < 8; ++shift) {
        value |= static_cast<std::uint64_t>(source[shift]) << (8 * shift);
    }
    return value;
}

std::string Hex(const std::uint8_t* bytes, std::size_t size) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string text(size * 2, '0');
    for (std::size_t index = 0; index < size; ++index) {
        text[index * 2] = kDigits[bytes[index] >> 4];
        text[index * 2 + 1] = kDigits[bytes[index] & 0x0F];
    }
    return text;
}

std::string Sha256(const std::uint8_t* data, std::size_t size) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) {
        throw sacdmmvfs::ScarletBookError("SHA-256 provider failed");
    }
    DWORD object_length = 0;
    DWORD written = 0;
    if (BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&object_length), sizeof(object_length), &written, 0) < 0) {
        BCryptCloseAlgorithmProvider(algorithm, 0);
        throw sacdmmvfs::ScarletBookError("SHA-256 object size failed");
    }
    std::vector<std::uint8_t> object(object_length);
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptCreateHash(algorithm, &hash, object.data(), object_length, nullptr, 0, 0) < 0) {
        BCryptCloseAlgorithmProvider(algorithm, 0);
        throw sacdmmvfs::ScarletBookError("SHA-256 hash failed");
    }
    std::size_t offset = 0;
    while (offset < size) {
        const ULONG chunk = static_cast<ULONG>(std::min<std::size_t>(size - offset, 1u << 20));
        if (BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<std::uint8_t*>(data + offset)), chunk, 0) < 0) {
            BCryptDestroyHash(hash);
            BCryptCloseAlgorithmProvider(algorithm, 0);
            throw sacdmmvfs::ScarletBookError("SHA-256 update failed");
        }
        offset += chunk;
    }
    std::uint8_t digest[32] = {};
    const NTSTATUS finished = BCryptFinishHash(hash, digest, sizeof(digest), 0);
    BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (finished < 0) {
        throw sacdmmvfs::ScarletBookError("SHA-256 finish failed");
    }
    return Hex(digest, sizeof(digest));
}

std::vector<std::uint8_t> ReferencePayload(const sacdmmvfs::FileIso& file) {
    if (file.Size() < sacdmmvfs::kDsfFileHeaderBytes) {
        throw sacdmmvfs::ScarletBookError("reference DSF is shorter than the header");
    }
    std::uint8_t header[92] = {};
    file.ReadAt(0, header);
    if (std::memcmp(header, "DSD ", 4) != 0 || std::memcmp(header + 0x50, "data", 4) != 0) {
        throw sacdmmvfs::ScarletBookError("reference file is not a Sony DSF");
    }
    const std::uint64_t chunk = LoadLe64(header + 0x54);
    if (chunk < 12) {
        throw sacdmmvfs::ScarletBookError("reference data chunk is invalid");
    }
    const std::uint64_t audio_bytes = chunk - 12;
    if (sacdmmvfs::kDsfFileHeaderBytes + audio_bytes > file.Size()) {
        throw sacdmmvfs::ScarletBookError("reference data chunk exceeds the file");
    }
    std::vector<std::uint8_t> payload(static_cast<std::size_t>(audio_bytes));
    if (!payload.empty()) {
        file.ReadAt(sacdmmvfs::kDsfFileHeaderBytes, payload);
    }
    return payload;
}

bool IsPaddingByte(std::uint64_t audio_offset, std::uint32_t channels, std::uint32_t frames) {
    const std::uint64_t group_bytes = 4096ull * channels;
    const std::uint64_t group = audio_offset / group_bytes;
    const std::uint64_t within = audio_offset % group_bytes;
    const std::uint64_t channel_index = group * 4096ull + (within % 4096ull);
    return channel_index >= static_cast<std::uint64_t>(frames) * sacdmmvfs::kSacdFrameBytesPerChannel;
}

void Usage() {
    std::cerr
        << "dsf_parity_check <iso_path> <area:2ch|mch> <track_num> <reference_sacd_extract.dsf> [--pad-byte 0x00|0x69]\n";
}

}  // namespace

int main() {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv == nullptr) {
        return 2;
    }
    struct LocalFreeArgv {
        wchar_t** argv;
        ~LocalFreeArgv() { LocalFree(argv); }
    } free_argv{argv};

    if (argc != 5 && argc != 7) {
        Usage();
        return 2;
    }
    std::uint8_t pad = 0x00;
    if (argc == 7) {
        if (std::wstring_view(argv[5]) != L"--pad-byte") {
            Usage();
            return 2;
        }
        const std::wstring_view value(argv[6]);
        if (value == L"0x00" || value == L"0") {
            pad = 0x00;
        } else if (value == L"0x69" || value == L"105") {
            pad = 0x69;
        } else {
            Usage();
            return 2;
        }
    }

    try {
        const std::wstring iso_path = argv[1];
        const std::wstring area_text = argv[2];
        const std::wstring track_text = argv[3];
        const std::wstring reference_path = argv[4];
        const bool multichannel = area_text == L"mch" || area_text == L"MCH";
        const bool stereo = area_text == L"2ch" || area_text == L"2CH";
        if (!multichannel && !stereo) {
            Usage();
            return 2;
        }
        wchar_t* end = nullptr;
        const unsigned long track_number = std::wcstoul(track_text.c_str(), &end, 10);
        if (end == track_text.c_str() || *end != L'\0' || track_number == 0 || track_number > 255) {
            Usage();
            return 2;
        }

        auto iso = std::make_shared<sacdmmvfs::FileIso>(iso_path);
        const sacdmmvfs::Disc disc = sacdmmvfs::ParseScarletBook(*iso, iso_path);
        const std::optional<sacdmmvfs::Area>& area = multichannel ? disc.multichannel : disc.stereo;
        if (!area) {
            throw sacdmmvfs::ScarletBookError("requested area is not present");
        }
        const sacdmmvfs::Track* track = nullptr;
        for (const sacdmmvfs::Track& candidate : area->tracks) {
            if (candidate.number == static_cast<std::uint8_t>(track_number)) {
                track = &candidate;
                break;
            }
        }
        if (track == nullptr) {
            throw sacdmmvfs::ScarletBookError("track number was not found");
        }

        sacdmmvfs::FileIso reference_file(reference_path);
        const std::vector<std::uint8_t> reference = ReferencePayload(reference_file);
        auto stream = sacdmmvfs::OpenTrackStream(iso, disc, *area, *track, {}, pad);
        std::vector<std::uint8_t> virtual_audio(static_cast<std::size_t>(stream->AudioBytes()));
        std::mt19937 rng(0x5ACD5A25u);
        std::uniform_int_distribution<std::uint32_t> sizes(1, 65536);
        std::size_t filled = 0;
        while (filled < virtual_audio.size()) {
            const std::size_t ask = std::min<std::size_t>(sizes(rng), virtual_audio.size() - filled);
            const std::size_t got = stream->Read(
                sacdmmvfs::kDsfFileHeaderBytes + filled, std::span<std::uint8_t>(virtual_audio.data() + filled, ask));
            if (got != ask) {
                throw sacdmmvfs::ScarletBookError("virtual DSF read ended early");
            }
            filled += got;
        }

        const std::string virtual_sha = Sha256(virtual_audio.data(), virtual_audio.size());
        const std::string reference_sha = Sha256(reference.data(), reference.size());
        std::cout << "area: " << (multichannel ? "mch" : "2ch") << "\n";
        std::cout << "track: " << track_number << "\n";
        std::cout << "channels: " << stream->Channels() << "\n";
        std::cout << "frames: " << stream->FrameCount() << "\n";
        std::cout << "direct_seek: " << (stream->UsesDirectSectorSeek() ? "yes" : "no") << "\n";
        std::cout << "pad_byte: 0x" << (pad == 0 ? "00" : "69") << "\n";
        std::cout << "virtual_audio_bytes: " << virtual_audio.size() << "\n";
        std::cout << "reference_audio_bytes: " << reference.size() << "\n";
        std::cout << "virtual_sha256: " << virtual_sha << "\n";
        std::cout << "reference_sha256: " << reference_sha << "\n";

        bool mismatch = virtual_audio.size() != reference.size();
        bool padding_only = !mismatch;
        std::uint64_t first = 0;
        bool saw = false;
        const std::size_t common = std::min(virtual_audio.size(), reference.size());
        for (std::size_t index = 0; index < common; ++index) {
            if (virtual_audio[index] == reference[index]) {
                continue;
            }
            if (!saw) {
                first = index;
                saw = true;
            }
            mismatch = true;
            if (!IsPaddingByte(index, stream->Channels(), stream->FrameCount())) {
                padding_only = false;
            }
        }
        if (virtual_audio.size() != reference.size()) {
            if (!saw) {
                first = common;
                saw = true;
            }
            padding_only = false;
        }
        if (!mismatch) {
            std::cout << "result: match\n";
            return 0;
        }
        std::cout << "result: mismatch\n";
        std::cout << "first_mismatch: " << first << "\n";
        if (padding_only) {
            std::cout << "padding_only: yes (final 4096-byte padding region only)\n";
        } else {
            std::cout << "padding_only: no\n";
        }
        return 1;
    } catch (const std::exception& error) {
        std::cerr << "error: " << error.what() << "\n";
        return 2;
    }
}
