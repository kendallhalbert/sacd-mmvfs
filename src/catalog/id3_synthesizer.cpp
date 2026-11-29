#include "catalog/id3_synthesizer.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdio>
#include <stdexcept>
#include <string>

namespace sacdmmvfs {
namespace {

class Id3Error : public std::runtime_error {
public:
    explicit Id3Error(const std::string& message) : std::runtime_error(message) {}
};

std::wstring Utf8ToWide(const std::string& text) {
    if (text.empty()) {
        return {};
    }
    const int count = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (count <= 0) {
        throw Id3Error("ID3 text is not valid UTF-8");
    }
    std::wstring wide(static_cast<std::size_t>(count), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), wide.data(), count);
    return wide;
}

void AppendBe32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 24));
    out.push_back(static_cast<std::uint8_t>(value >> 16));
    out.push_back(static_cast<std::uint8_t>(value >> 8));
    out.push_back(static_cast<std::uint8_t>(value));
}

void AppendTextFrame(std::vector<std::uint8_t>& out, const char* id, const std::string& utf8) {
    if (utf8.empty()) {
        return;
    }
    const std::wstring wide = Utf8ToWide(utf8);
    const std::uint32_t payload = 3u + static_cast<std::uint32_t>(wide.size()) * 2u;
    out.push_back(static_cast<std::uint8_t>(id[0]));
    out.push_back(static_cast<std::uint8_t>(id[1]));
    out.push_back(static_cast<std::uint8_t>(id[2]));
    out.push_back(static_cast<std::uint8_t>(id[3]));
    AppendBe32(out, payload);
    out.push_back(0);
    out.push_back(0);
    out.push_back(0x01);
    out.push_back(0xFF);
    out.push_back(0xFE);
    for (wchar_t unit : wide) {
        const auto code = static_cast<std::uint16_t>(unit);
        out.push_back(static_cast<std::uint8_t>(code & 0xFF));
        out.push_back(static_cast<std::uint8_t>(code >> 8));
    }
}

std::string PaddedFraction(std::uint32_t number, std::uint32_t count) {
    char buffer[32] = {};
    std::snprintf(buffer, sizeof(buffer), "%02u/%02u", static_cast<unsigned>(number), static_cast<unsigned>(count));
    return buffer;
}

const std::string& FirstNonEmpty(const std::string& first, const std::string& second) {
    return !first.empty() ? first : second;
}

}  // namespace

std::vector<std::uint8_t> SynthesizeId3v23(const Id3Fields& fields) {
    std::vector<std::uint8_t> tag(10, 0);
    tag[0] = 'I';
    tag[1] = 'D';
    tag[2] = '3';
    tag[3] = 0x03;
    tag[4] = 0x00;
    tag[5] = 0x00;

    AppendTextFrame(tag, "TIT2", fields.title);
    AppendTextFrame(tag, "TPE1", fields.artist);
    AppendTextFrame(tag, "TPE2", fields.album_artist);

    std::string album = fields.album.empty() ? std::string("Album") : fields.album;
    if (fields.area_mode == AreaMode::Both && fields.multichannel && !fields.mch_album_suffix.empty()) {
        album += " ";
        album += fields.mch_album_suffix;
    }
    AppendTextFrame(tag, "TALB", album);

    if (fields.track_number > 0) {
        const std::uint32_t count = fields.track_count == 0 ? fields.track_number : fields.track_count;
        AppendTextFrame(tag, "TRCK", PaddedFraction(fields.track_number, count));
    }
    if (fields.disc_count > 1 && fields.disc_number > 0) {
        AppendTextFrame(tag, "TPOS", PaddedFraction(fields.disc_number, fields.disc_count));
    }
    if (fields.year > 0) {
        AppendTextFrame(tag, "TYER", std::to_string(fields.year));
    }
    AppendTextFrame(tag, "TCOM", fields.composer);
    AppendTextFrame(tag, "TSRC", fields.isrc);
    AppendTextFrame(tag, "TPUB", fields.publisher);

    const std::uint32_t body = static_cast<std::uint32_t>(tag.size() - 10);
    if (body > 0x0FFFFFFFu) {
        throw Id3Error("ID3 tag exceeds the synchsafe size limit");
    }
    EncodeSynchsafe32(body, tag.data() + 6);
    return tag;
}

std::vector<std::uint8_t> SynthesizeDefaultId3(
    const Disc& disc,
    const Area& area,
    const Track& track,
    const ServiceConfig& config) {
    Id3Fields fields;
    fields.title = track.text.title;
    fields.artist = FirstNonEmpty(track.text.performer, FirstNonEmpty(disc.text.album_artist, disc.text.disc_artist));
    fields.album_artist = FirstNonEmpty(disc.text.album_artist, disc.text.disc_artist);
    fields.album = FirstNonEmpty(disc.text.album_title, disc.text.disc_title);
    fields.composer = track.text.composer;
    fields.publisher = FirstNonEmpty(disc.text.album_publisher, disc.text.disc_publisher);
    if (!track.isrc.country.empty() || !track.isrc.owner.empty() || !track.isrc.year.empty() || !track.isrc.designation.empty()) {
        fields.isrc = track.isrc.country + track.isrc.owner + track.isrc.year + track.isrc.designation;
    }
    fields.track_number = track.number == 0 ? 1u : track.number;
    fields.track_count = static_cast<std::uint32_t>(area.tracks.empty() ? fields.track_number : area.tracks.size());
    fields.disc_number = disc.album_sequence_number;
    fields.disc_count = disc.album_set_size;
    fields.year = disc.disc_date_year;
    fields.multichannel = area.type == AreaType::Multichannel;
    fields.area_mode = config.area_mode;
    fields.mch_album_suffix = config.mch_album_suffix;
    return SynthesizeId3v23(fields);
}

}  // namespace sacdmmvfs
