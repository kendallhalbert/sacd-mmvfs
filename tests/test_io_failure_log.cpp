#include "vfs/io_failure_log.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>

TEST_CASE("a read failure names the virtual track, offset, and length", "[log]") {
    const std::wstring path = L"\\Depeche Mode\\Depeche Mode - A Broken Frame (1982)\\01 - Leave In Silence.dsf";
    const std::string line = sacdmmvfs::FormatReadFailure(path, 92, 65536, "uncompressed sector audio size is not constant");
    CHECK(line ==
          "read failed \\Depeche Mode\\Depeche Mode - A Broken Frame (1982)\\01 - Leave In Silence.dsf "
          "offset=92 length=65536: uncompressed sector audio size is not constant");
}

TEST_CASE("a read failure path is UTF-8", "[log]") {
    const std::wstring path = L"\\\u97F3\u697D\\01.dsf";
    const std::string line = sacdmmvfs::FormatReadFailure(path, 0, 92, "audio packet exceeds the sector");
    const std::string utf8_name = "\\\xE9\x9F\xB3\xE6\xA5\xBD\\01.dsf";
    CHECK(line.find(utf8_name) != std::string::npos);
    CHECK(line.find("offset=0 length=92: audio packet exceeds the sector") != std::string::npos);
}

TEST_CASE("only the first read failure for an open file is logged", "[log]") {
    sacdmmvfs::ReadFailureOnce once;
    const std::wstring path = L"\\Album\\01.dsf";
    const std::string first = once.Record(path, 92, 4096, "uncompressed sector audio size is not constant");
    CHECK(first.find("\\Album\\01.dsf") != std::string::npos);
    CHECK(once.Record(path, 4096, 4096, "uncompressed sector audio size is not constant").empty());
    CHECK(once.Record(path, 8192, 4096, "audio packet exceeds the sector").empty());
}

TEST_CASE("a tag commit failure names the virtual track", "[log]") {
    const std::wstring path = L"\\Album\\01.dsf";
    CHECK(sacdmmvfs::FormatTagCommitFailure(path, "rejected virtual DSF tag write") ==
          "tag commit failed \\Album\\01.dsf: rejected virtual DSF tag write");
}
