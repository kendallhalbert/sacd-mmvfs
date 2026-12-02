#include "catalog/id3_synthesizer.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdio>
#include <optional>
#include <span>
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

struct ParsedFrame {
    char id[4] = {};
    std::vector<std::uint8_t> data;
};

struct ParsedTag {
    int version = 0;
    std::uint8_t flags = 0;
    std::vector<ParsedFrame> frames;
};

bool SameId(const char left[4], const char right[4]) {
    return left[0] == right[0] && left[1] == right[1] && left[2] == right[2] && left[3] == right[3];
}

bool IsTextFrame(const char id[4]) {
    return id[0] == 'T' && !(id[1] == 'X' && id[2] == 'X' && id[3] == 'X');
}

bool TextPayloadEmpty(std::span<const std::uint8_t> data) {
    if (data.empty()) {
        return true;
    }
    const std::uint8_t encoding = data[0];
    const std::span<const std::uint8_t> text = data.subspan(1);
    if (encoding == 0 || encoding == 3) {
        for (const std::uint8_t byte : text) {
            if (byte != 0) {
                return false;
            }
        }
        return true;
    }
    if (encoding != 1 && encoding != 2) {
        return false;
    }
    std::size_t index = 0;
    if (encoding == 1 && text.size() >= 2 &&
        ((text[0] == 0xFF && text[1] == 0xFE) || (text[0] == 0xFE && text[1] == 0xFF))) {
        index = 2;
    }
    for (; index + 1 < text.size(); index += 2) {
        if (text[index] != 0 || text[index + 1] != 0) {
            return false;
        }
    }
    return true;
}

bool FrameHeaderBlocked(int version, std::uint8_t status, std::uint8_t format) {
    if (version == 3) {
        return (format & 0xE0) != 0;
    }
    return (format & 0x4F) != 0 || (status & 0x80) != 0;
}

std::uint32_t ReadBe32(const std::uint8_t* bytes) {
    return (static_cast<std::uint32_t>(bytes[0]) << 24) | (static_cast<std::uint32_t>(bytes[1]) << 16) |
           (static_cast<std::uint32_t>(bytes[2]) << 8) | static_cast<std::uint32_t>(bytes[3]);
}

std::optional<ParsedTag> ParsePlainTag(std::span<const std::uint8_t> bytes) {
    if (bytes.size() < 10 || bytes[0] != 'I' || bytes[1] != 'D' || bytes[2] != '3') {
        return std::nullopt;
    }
    if ((bytes[3] != 3 && bytes[3] != 4) || bytes[4] != 0) {
        return std::nullopt;
    }
    const std::uint8_t flags = bytes[5];
    if ((flags & 0xC0) != 0 || (bytes[3] == 4 && (flags & 0x10) != 0)) {
        return std::nullopt;
    }
    std::uint32_t body = 0;
    if (!DecodeSynchsafe32(bytes.data() + 6, body) || static_cast<std::uint64_t>(body) + 10 > bytes.size()) {
        return std::nullopt;
    }
    ParsedTag tag;
    tag.version = bytes[3];
    tag.flags = flags;
    std::size_t cursor = 10;
    const std::size_t end = 10 + body;
    while (cursor + 10 <= end) {
        if (bytes[cursor] == 0) {
            break;
        }
        ParsedFrame frame;
        frame.id[0] = static_cast<char>(bytes[cursor]);
        frame.id[1] = static_cast<char>(bytes[cursor + 1]);
        frame.id[2] = static_cast<char>(bytes[cursor + 2]);
        frame.id[3] = static_cast<char>(bytes[cursor + 3]);
        for (const char unit : frame.id) {
            const bool ok = (unit >= 'A' && unit <= 'Z') || (unit >= '0' && unit <= '9');
            if (!ok) {
                return std::nullopt;
            }
        }
        std::uint32_t size = 0;
        if (tag.version == 4) {
            if (!DecodeSynchsafe32(bytes.data() + cursor + 4, size)) {
                return std::nullopt;
            }
        } else {
            size = ReadBe32(bytes.data() + cursor + 4);
        }
        if (FrameHeaderBlocked(tag.version, bytes[cursor + 8], bytes[cursor + 9])) {
            return std::nullopt;
        }
        if (cursor + 10ull + size > end) {
            return std::nullopt;
        }
        frame.data.assign(bytes.begin() + static_cast<std::ptrdiff_t>(cursor + 10),
                          bytes.begin() + static_cast<std::ptrdiff_t>(cursor + 10 + size));
        tag.frames.push_back(std::move(frame));
        cursor += 10ull + size;
    }
    return tag;
}

void AppendFrame(std::vector<std::uint8_t>& out, int version, const ParsedFrame& frame) {
    out.push_back(static_cast<std::uint8_t>(frame.id[0]));
    out.push_back(static_cast<std::uint8_t>(frame.id[1]));
    out.push_back(static_cast<std::uint8_t>(frame.id[2]));
    out.push_back(static_cast<std::uint8_t>(frame.id[3]));
    if (version == 4) {
        std::uint8_t size[4] = {};
        EncodeSynchsafe32(static_cast<std::uint32_t>(frame.data.size()), size);
        out.insert(out.end(), size, size + 4);
    } else {
        AppendBe32(out, static_cast<std::uint32_t>(frame.data.size()));
    }
    out.push_back(0);
    out.push_back(0);
    out.insert(out.end(), frame.data.begin(), frame.data.end());
}

std::vector<std::uint8_t> SerializeTag(const ParsedTag& tag) {
    std::vector<std::uint8_t> out(10, 0);
    out[0] = 'I';
    out[1] = 'D';
    out[2] = '3';
    out[3] = static_cast<std::uint8_t>(tag.version);
    out[5] = tag.flags;
    for (const ParsedFrame& frame : tag.frames) {
        AppendFrame(out, tag.version, frame);
    }
    const std::uint32_t body = static_cast<std::uint32_t>(out.size() - 10);
    EncodeSynchsafe32(body, out.data() + 6);
    return out;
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

std::optional<std::vector<std::uint8_t>> FillMissingTextFrames(
    std::span<const std::uint8_t> sidecar,
    std::span<const std::uint8_t> synthesized) {
    const std::optional<ParsedTag> target = ParsePlainTag(sidecar);
    const std::optional<ParsedTag> source = ParsePlainTag(synthesized);
    if (!target || !source) {
        return std::nullopt;
    }
    ParsedTag merged = *target;
    bool changed = false;
    std::vector<ParsedFrame> added;
    for (const ParsedFrame& frame : source->frames) {
        if (!IsTextFrame(frame.id) || TextPayloadEmpty(frame.data)) {
            continue;
        }
        bool found = false;
        for (ParsedFrame& existing : merged.frames) {
            if (!SameId(existing.id, frame.id)) {
                continue;
            }
            found = true;
            if (TextPayloadEmpty(existing.data)) {
                existing.data = frame.data;
                changed = true;
            }
            break;
        }
        if (!found) {
            added.push_back(frame);
            changed = true;
        }
    }
    if (!changed) {
        return std::nullopt;
    }
    merged.frames.insert(merged.frames.begin(), added.begin(), added.end());
    return SerializeTag(merged);
}

}  // namespace sacdmmvfs
