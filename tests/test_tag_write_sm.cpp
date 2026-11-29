#include "catalog/catalog_store.hpp"
#include "catalog/id3_synthesizer.hpp"
#include "catalog/sidecar_store.hpp"
#include "core/virtual_dsf_stream.hpp"
#include "vfs/tag_write_session.hpp"

#include <catch2/catch_test_macros.hpp>

#include <windows.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace {

std::uint64_t AudioBytes() {
    return sacdmmvfs::DsfAudioBytes(1, 2);
}

std::vector<std::uint8_t> HeaderFor(std::uint64_t id3_size) {
    return sacdmmvfs::BuildDsfHeader(2, 1, AudioBytes(), id3_size);
}

std::vector<std::uint8_t> MakeId3(std::uint8_t major, std::uint32_t body, std::uint8_t flags, std::size_t extra, std::uint8_t fill) {
    std::vector<std::uint8_t> tag(10u + body, 0);
    tag[0] = 'I';
    tag[1] = 'D';
    tag[2] = '3';
    tag[3] = major;
    tag[4] = 0;
    tag[5] = flags;
    sacdmmvfs::EncodeSynchsafe32(body, tag.data() + 6);
    tag.resize(tag.size() + extra, fill);
    return tag;
}

void WriteAll(sacdmmvfs::TagWriteSession& session, std::uint64_t offset, const std::vector<std::uint8_t>& bytes) {
    std::uint32_t written = 0;
    REQUIRE(session.Write(offset, bytes, &written) == sacdmmvfs::kNtSuccess);
    REQUIRE(written == bytes.size());
}

void WriteMatchingHeader(sacdmmvfs::TagWriteSession& session, std::uint64_t id3_size) {
    WriteAll(session, 0, HeaderFor(id3_size));
}

std::vector<std::uint8_t> CommitOk(sacdmmvfs::TagWriteSession& session) {
    std::vector<std::uint8_t> id3;
    REQUIRE(session.Commit(id3) == sacdmmvfs::kNtSuccess);
    return id3;
}

std::wstring MakeTempDir() {
    wchar_t temp[MAX_PATH] = {};
    REQUIRE(GetTempPathW(MAX_PATH, temp) != 0);
    const std::wstring dir = std::wstring(temp) + L"sacd-mmvfs-tag-" + std::to_wstring(GetCurrentProcessId());
    if (CreateDirectoryW(dir.c_str(), nullptr) == FALSE) {
        REQUIRE(GetLastError() == ERROR_ALREADY_EXISTS);
    }
    return dir;
}

void RemoveTree(const std::wstring& directory) {
    WIN32_FIND_DATAW data{};
    const HANDLE find = FindFirstFileW((directory + L"\\*").c_str(), &data);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (std::wcscmp(data.cFileName, L".") == 0 || std::wcscmp(data.cFileName, L"..") == 0) {
                continue;
            }
            const std::wstring child = directory + L"\\" + data.cFileName;
            if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                RemoveTree(child);
            } else {
                DeleteFileW(child.c_str());
            }
        } while (FindNextFileW(find, &data) != FALSE);
        FindClose(find);
    }
    RemoveDirectoryW(directory.c_str());
}

struct TempDir {
    std::wstring path;
    ~TempDir() { RemoveTree(path); }
};

}  // namespace

TEST_CASE("tag writes accept a no-op header rewrite and reject audio and fmt changes", "[tag]") {
    const auto original = MakeId3(3, 4, 0, 0, 0);
    sacdmmvfs::TagWriteSession session(AudioBytes(), HeaderFor(original.size()), original);
    WriteAll(session, 0, HeaderFor(original.size()));
    CHECK_FALSE(session.dirty());

    const std::vector<std::uint8_t> header = session.Header();
    const std::vector<std::uint8_t> fmt(header.begin() + 28, header.end());
    WriteAll(session, 28, fmt);
    CHECK_FALSE(session.dirty());

    std::vector<std::uint8_t> bad_fmt = fmt;
    bad_fmt[0] = 'X';
    std::uint32_t written = 0;
    CHECK(session.Write(28, bad_fmt, &written) == sacdmmvfs::kNtAccessDenied);
    CHECK(written == 0);
    CHECK_FALSE(session.dirty());

    std::uint8_t audio = 0x11;
    CHECK(session.Write(92, std::span<const std::uint8_t>(&audio, 1), &written) == sacdmmvfs::kNtAccessDenied);
    CHECK(session.Write(92 + AudioBytes() - 1, std::span<const std::uint8_t>(&audio, 1), &written) == sacdmmvfs::kNtAccessDenied);
    std::uint8_t span[5] = {};
    CHECK(session.Write(90, span, &written) == sacdmmvfs::kNtAccessDenied);
    CHECK(session.Header()[90] == HeaderFor(original.size())[90]);
    CHECK_FALSE(session.dirty());
    CHECK(session.SetEndOfFile(92 + AudioBytes() - 1, false) == sacdmmvfs::kNtAccessDenied);
    CHECK(session.SetEndOfFile(session.FileSize() + 4096, true) == sacdmmvfs::kNtSuccess);
    CHECK_FALSE(session.dirty());
}

TEST_CASE("ID3v2.3 and ID3v2.4 tails grow and shrink in either write order", "[tag]") {
    const auto audio = AudioBytes();
    const auto small = MakeId3(3, 10, 0, 0, 0);
    const auto grown = MakeId3(3, 200, 0, 0, 0);
    REQUIRE(grown.size() > 128);

    sacdmmvfs::TagWriteSession header_first(audio, HeaderFor(small.size()), small);
    WriteMatchingHeader(header_first, grown.size());
    REQUIRE(header_first.SetEndOfFile(92 + audio + grown.size(), false) == sacdmmvfs::kNtSuccess);
    WriteAll(header_first, 92 + audio, grown);
    CHECK(CommitOk(header_first) == grown);

    sacdmmvfs::TagWriteSession tail_first(audio, HeaderFor(small.size()), small);
    REQUIRE(tail_first.SetEndOfFile(92 + audio + grown.size(), false) == sacdmmvfs::kNtSuccess);
    WriteAll(tail_first, 92 + audio, grown);
    WriteMatchingHeader(tail_first, grown.size());
    CHECK(CommitOk(tail_first) == grown);

    const auto v24 = MakeId3(4, 8, 0x10, 10, 0xAB);
    sacdmmvfs::TagWriteSession version4(audio, HeaderFor(small.size()), small);
    REQUIRE(version4.SetEndOfFile(92 + audio + v24.size(), false) == sacdmmvfs::kNtSuccess);
    WriteAll(version4, 92 + audio, v24);
    WriteMatchingHeader(version4, v24.size());
    CHECK(CommitOk(version4) == v24);

    sacdmmvfs::TagWriteSession shrink(audio, HeaderFor(grown.size()), grown);
    REQUIRE(shrink.SetEndOfFile(92 + audio + small.size(), false) == sacdmmvfs::kNtSuccess);
    WriteAll(shrink, 92 + audio, small);
    WriteMatchingHeader(shrink, small.size());
    CHECK(CommitOk(shrink) == small);
}

TEST_CASE("explicit empty tags, padding, and corrupt ID3 follow the commit rules", "[tag]") {
    const auto audio = AudioBytes();
    const auto original = MakeId3(3, 16, 0, 0, 0);
    sacdmmvfs::TagWriteSession strip(audio, HeaderFor(original.size()), original);
    REQUIRE(strip.SetEndOfFile(92 + audio, false) == sacdmmvfs::kNtSuccess);
    WriteMatchingHeader(strip, 0);
    CHECK(CommitOk(strip).empty());

    TempDir temp{MakeTempDir()};
    sacdmmvfs::SidecarStore store(temp.path);
    const sacdmmvfs::TrackSidecarRef ref{"0123456789abcdef", sacdmmvfs::AreaType::Stereo, 1};
    store.WriteId3Atomic(ref, {});
    const sacdmmvfs::ResolvedTrack resolved = store.ResolveTrack(audio, 10, ref, original);
    CHECK(resolved.presence == sacdmmvfs::SidecarPresence::Empty);
    CHECK(resolved.id3.empty());
    CHECK(resolved.file_size == 92 + audio);

    const auto padded = MakeId3(3, 6, 0, 4, 0);
    sacdmmvfs::TagWriteSession padding(audio, HeaderFor(original.size()), original);
    REQUIRE(padding.SetEndOfFile(92 + audio + padded.size(), false) == sacdmmvfs::kNtSuccess);
    WriteAll(padding, 92 + audio, padded);
    WriteMatchingHeader(padding, padded.size());
    CHECK(CommitOk(padding) == padded);

    const auto dirty_pad = MakeId3(3, 6, 0, 2, 0x01);
    sacdmmvfs::TagWriteSession rejected_pad(audio, HeaderFor(original.size()), original);
    REQUIRE(rejected_pad.SetEndOfFile(92 + audio + dirty_pad.size(), false) == sacdmmvfs::kNtSuccess);
    WriteAll(rejected_pad, 92 + audio, dirty_pad);
    WriteMatchingHeader(rejected_pad, dirty_pad.size());
    std::vector<std::uint8_t> ignored;
    CHECK(rejected_pad.Commit(ignored) == sacdmmvfs::kNtInvalidParameter);

    auto truncated = MakeId3(3, 30, 0, 0, 0);
    truncated.resize(15);
    sacdmmvfs::TagWriteSession short_tag(audio, HeaderFor(original.size()), original);
    REQUIRE(short_tag.SetEndOfFile(92 + audio + truncated.size(), false) == sacdmmvfs::kNtSuccess);
    WriteAll(short_tag, 92 + audio, truncated);
    WriteMatchingHeader(short_tag, truncated.size());
    CHECK(short_tag.Commit(ignored) == sacdmmvfs::kNtInvalidParameter);

    auto corrupt = MakeId3(2, 4, 0, 0, 0);
    sacdmmvfs::TagWriteSession bad_major(audio, HeaderFor(corrupt.size()), corrupt);
    CHECK(bad_major.Commit(ignored) == sacdmmvfs::kNtInvalidParameter);

    auto high_bit = MakeId3(3, 4, 0, 0, 0);
    high_bit[6] = 0x80;
    sacdmmvfs::TagWriteSession bad_sync(audio, HeaderFor(high_bit.size()), high_bit);
    CHECK(bad_sync.Commit(ignored) == sacdmmvfs::kNtInvalidParameter);

    auto missing_footer = MakeId3(4, 8, 0x10, 0, 0);
    sacdmmvfs::TagWriteSession footer(audio, HeaderFor(missing_footer.size()), missing_footer);
    CHECK(footer.Commit(ignored) == sacdmmvfs::kNtInvalidParameter);

    sacdmmvfs::TagWriteSession bad_chunk(audio, HeaderFor(original.size()), original);
    const std::uint8_t chunk = 0xFF;
    std::uint32_t written = 0;
    REQUIRE(bad_chunk.Write(4, std::span<const std::uint8_t>(&chunk, 1), &written) == sacdmmvfs::kNtSuccess);
    CHECK(bad_chunk.Commit(ignored) == sacdmmvfs::kNtInvalidParameter);
}

TEST_CASE("MediaMonkey timestamp reset is kept only for a dirty honored handle", "[tag]") {
    const auto original = MakeId3(3, 4, 0, 0, 0);
    sacdmmvfs::TagWriteSession clean(AudioBytes(), HeaderFor(original.size()), original);
    clean.NoteLastWriteTime(5000);
    CHECK_FALSE(sacdmmvfs::ShouldApplySidecarTimestamp(clean, true));

    sacdmmvfs::TagWriteSession dirty(AudioBytes(), HeaderFor(original.size()), original);
    REQUIRE(dirty.SetEndOfFile(92 + AudioBytes(), false) == sacdmmvfs::kNtSuccess);
    WriteMatchingHeader(dirty, 0);
    dirty.NoteLastWriteTime(5000);
    CHECK(dirty.dirty());
    CHECK(sacdmmvfs::ShouldApplySidecarTimestamp(dirty, true));
    CHECK_FALSE(sacdmmvfs::ShouldApplySidecarTimestamp(dirty, false));
    CHECK(dirty.explicit_last_write_time() == 5000);

    TempDir temp{MakeTempDir()};
    sacdmmvfs::SidecarStore store(temp.path);
    const sacdmmvfs::TrackSidecarRef ref{"0123456789abcdef", sacdmmvfs::AreaType::Stereo, 2};
    const auto committed = CommitOk(dirty);
    store.WriteId3Atomic(ref, committed);
    store.SetSidecarTimestamp(ref, dirty.explicit_last_write_time());
    const sacdmmvfs::ResolvedTrack resolved = store.ResolveTrack(AudioBytes(), 0, ref, original);
    CHECK(resolved.last_write_ft == 5000);
    CHECK(resolved.id3.empty());
}
