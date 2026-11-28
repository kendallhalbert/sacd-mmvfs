#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// Domain model for a parsed Scarlet Book disc. These are decoded values, not
// packed wire images. Multi-byte Scarlet Book fields are big-endian on disk
// and must be read with explicit shifts and masks (see DecodeAudioSectorHeader
// and DecodeAudioPacketInfo). Do not overlay C++ bitfields on those bytes.

namespace sacdmmvfs {

inline constexpr std::uint32_t kSacdLsnSize = 2048;
inline constexpr std::uint32_t kSacdPsnSize = 2064;
inline constexpr std::uint32_t kMasterTocLsn = 510;
inline constexpr std::uint32_t kMasterTocSectors = 10;
inline constexpr std::uint32_t kSacdSampleRate = 2822400;
inline constexpr std::uint32_t kSacdFrameRate = 75;
inline constexpr std::uint32_t kSacdFrameSamples = 37632;
inline constexpr std::uint32_t kSacdFrameBytesPerChannel = 4704;
inline constexpr std::uint32_t kDsfBlockBytes = 4096;
inline constexpr std::uint8_t kSampleFrequencyCode2822400 = 0x04;

inline constexpr std::uint8_t kDataTypeAudio = 2;
inline constexpr std::uint8_t kDataTypeSupplementary = 3;
inline constexpr std::uint8_t kDataTypePadding = 7;

inline constexpr std::uint8_t kFrameFormatDst = 0;
inline constexpr std::uint8_t kFrameFormatDsd3In14 = 2;
inline constexpr std::uint8_t kFrameFormatDsd3In16 = 3;

struct Version {
    std::uint8_t major = 0;
    std::uint8_t minor = 0;

    friend bool operator==(const Version&, const Version&) = default;
};

struct Genre {
    std::uint8_t category = 0;
    std::uint8_t genre = 0;

    friend bool operator==(const Genre&, const Genre&) = default;
};

struct Locale {
    // Two-character language code from locale_table_t (for example "en").
    std::string language_code;
    std::uint8_t character_set = 0;

    friend bool operator==(const Locale&, const Locale&) = default;
};

struct Isrc {
    std::string country;
    std::string owner;
    std::string year;
    std::string designation;

    friend bool operator==(const Isrc&, const Isrc&) = default;
};

struct SacdTime {
    std::uint8_t minutes = 0;
    std::uint8_t seconds = 0;
    std::uint8_t frames = 0;

    friend bool operator==(const SacdTime&, const SacdTime&) = default;
};

struct MasterText {
    std::string album_title;
    std::string album_artist;
    std::string album_publisher;
    std::string album_copyright;
    std::string album_title_phonetic;
    std::string album_artist_phonetic;
    std::string album_publisher_phonetic;
    std::string album_copyright_phonetic;
    std::string disc_title;
    std::string disc_artist;
    std::string disc_publisher;
    std::string disc_copyright;
    std::string disc_title_phonetic;
    std::string disc_artist_phonetic;
    std::string disc_publisher_phonetic;
    std::string disc_copyright_phonetic;

    friend bool operator==(const MasterText&, const MasterText&) = default;
};

struct TrackText {
    std::string title;
    std::string performer;
    std::string songwriter;
    std::string composer;
    std::string arranger;
    std::string message;
    std::string extra_message;
    std::string title_phonetic;
    std::string performer_phonetic;
    std::string songwriter_phonetic;
    std::string composer_phonetic;
    std::string arranger_phonetic;
    std::string message_phonetic;
    std::string extra_message_phonetic;

    friend bool operator==(const TrackText&, const TrackText&) = default;
};

struct Track {
    std::uint8_t number = 0;
    std::uint32_t start_lsn = 0;
    std::uint32_t length_lsn = 0;
    std::uint32_t start_frame = 0;
    std::uint32_t frame_count = 0;
    SacdTime start{};
    SacdTime duration{};
    Isrc isrc{};
    Genre genre{};
    TrackText text{};

    friend bool operator==(const Track&, const Track&) = default;
};

enum class AreaType {
    Stereo,
    Multichannel,
};

enum class FrameFormat : std::uint8_t {
    Dst = kFrameFormatDst,
    Dsd3In14 = kFrameFormatDsd3In14,
    Dsd3In16 = kFrameFormatDsd3In16,
};

struct Area {
    AreaType type = AreaType::Stereo;
    Version version{};
    std::uint32_t max_byte_rate = 0;
    std::uint8_t sample_frequency = 0;
    FrameFormat frame_format = FrameFormat::Dst;
    std::uint8_t channel_count = 0;
    std::uint8_t loudspeaker_config = 0;
    std::uint8_t extra_settings = 0;
    std::uint32_t track_start_lsn = 0;
    std::uint32_t track_end_lsn = 0;
    SacdTime total_playtime{};
    std::string description;
    std::string copyright;
    std::vector<Locale> languages;
    std::vector<Track> tracks;

    friend bool operator==(const Area&, const Area&) = default;
};

struct Disc {
    Version version{};
    std::uint16_t album_set_size = 0;
    std::uint16_t album_sequence_number = 0;
    std::string album_catalog_number;
    std::string disc_catalog_number;
    std::array<Genre, 4> album_genres{};
    std::array<Genre, 4> disc_genres{};
    std::uint16_t disc_date_year = 0;
    std::uint8_t disc_date_month = 0;
    std::uint8_t disc_date_day = 0;
    bool hybrid = false;
    std::uint32_t sector_size = kSacdLsnSize;
    std::uint32_t sector_offset = 0;
    std::vector<Locale> locales;
    MasterText text{};
    std::optional<Area> stereo;
    std::optional<Area> multichannel;
    std::wstring source_path;

    friend bool operator==(const Disc&, const Disc&) = default;
};

// Sony DSF fmt channel_type for a Scarlet Book channel count.
// 2 -> 2 (L, R), 5 -> 6 (L, R, C, Ls, Rs), 6 -> 7 (L, R, C, LFE, Ls, Rs).
constexpr std::uint32_t DsfChannelType(std::uint8_t channel_count) noexcept {
    switch (channel_count) {
    case 2:
        return 2;
    case 5:
        return 6;
    case 6:
        return 7;
    default:
        return 0;
    }
}

struct AudioSectorHeader {
    std::uint8_t packet_info_count = 0;
    std::uint8_t frame_info_count = 0;
    bool dst_encoded = false;
};

inline AudioSectorHeader DecodeAudioSectorHeader(std::uint8_t header) noexcept {
    AudioSectorHeader decoded;
    decoded.packet_info_count = static_cast<std::uint8_t>((header >> 5) & 0x07);
    decoded.frame_info_count = static_cast<std::uint8_t>((header >> 2) & 0x07);
    decoded.dst_encoded = (header & 0x01) != 0;
    return decoded;
}

struct AudioPacketInfo {
    bool frame_start = false;
    std::uint8_t data_type = 0;
    std::uint16_t packet_length = 0;
};

// `word` is the big-endian packet descriptor already assembled into host order.
inline AudioPacketInfo DecodeAudioPacketInfo(std::uint16_t word) noexcept {
    AudioPacketInfo decoded;
    decoded.frame_start = ((word >> 15) & 0x01) != 0;
    decoded.data_type = static_cast<std::uint8_t>((word >> 11) & 0x07);
    decoded.packet_length = static_cast<std::uint16_t>(word & 0x07FF);
    return decoded;
}

struct AudioFrameInfo {
    std::uint8_t minutes = 0;
    std::uint8_t seconds = 0;
    std::uint8_t frames = 0;
    std::uint8_t channel_bit_1 = 0;
    std::uint8_t sector_count = 0;
    std::uint8_t channel_bit_2 = 0;
    std::uint8_t channel_bit_3 = 0;
};

inline AudioFrameInfo DecodeAudioFrameInfo(
    std::uint8_t minutes,
    std::uint8_t seconds,
    std::uint8_t frames,
    std::uint8_t flags) noexcept {
    AudioFrameInfo decoded;
    decoded.minutes = minutes;
    decoded.seconds = seconds;
    decoded.frames = frames;
    decoded.channel_bit_1 = static_cast<std::uint8_t>((flags >> 7) & 0x01);
    decoded.sector_count = static_cast<std::uint8_t>((flags >> 2) & 0x1F);
    decoded.channel_bit_2 = static_cast<std::uint8_t>((flags >> 1) & 0x01);
    decoded.channel_bit_3 = static_cast<std::uint8_t>(flags & 0x01);
    return decoded;
}

inline std::uint32_t FrameIndex(std::uint8_t minutes, std::uint8_t seconds, std::uint8_t frames) noexcept {
    return (static_cast<std::uint32_t>(minutes) * 60u + seconds) * 75u + frames;
}

}  // namespace sacdmmvfs
