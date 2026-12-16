#include "core/dst_decoder.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <deque>
#include <map>
#include <string>
#include <utility>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/samplefmt.h>
}

namespace sacdmmvfs {
namespace {

constexpr std::uint32_t kRingFrames = 64;
constexpr std::uint32_t kBackwardSectors = 48;

struct PacketView {
    bool frame_start = false;
    std::uint8_t data_type = 0;
    std::uint16_t length = 0;
    std::uint32_t payload = 0;
};

struct ParsedSector {
    bool dst = false;
    std::vector<PacketView> packets;
    std::vector<AudioFrameInfo> frames;
    std::vector<std::uint8_t> bytes;
};

struct Cursor {
    std::uint32_t lsn = 0;
    std::uint16_t packet = 0;
    bool infos_loaded = false;
    std::deque<AudioFrameInfo> infos;
};

struct Taken {
    bool ok = false;
    std::vector<std::uint8_t> unit;
    Cursor next;
    AudioFrameInfo info{};
    std::uint32_t start_lsn = 0;
};

std::uint32_t ExpectedAudioPerSector(FrameFormat format, std::uint32_t channels) {
    std::uint32_t denominator = 0;
    if (format == FrameFormat::Dsd3In14) {
        denominator = 14;
    } else if (format == FrameFormat::Dsd3In16) {
        denominator = 16;
    } else {
        return 0;
    }
    const std::uint64_t numerator = 3ull * kSacdFrameBytesPerChannel * channels;
    if (denominator == 0 || numerator % denominator != 0) {
        return 0;
    }
    const std::uint64_t per_sector = numerator / denominator;
    if (per_sector == 0 || per_sector > kSacdLsnSize) {
        return 0;
    }
    return static_cast<std::uint32_t>(per_sector);
}

class TrackAudio final : public InterleavedAudio {
public:
    TrackAudio(std::shared_ptr<const IsoRandomAccess> iso, const Disc& disc, const Area& area, const Track& track)
        : iso_(std::move(iso)),
          sector_size_(disc.sector_size),
          sector_offset_(disc.sector_offset),
          area_(area),
          track_(track),
          channels_(area.channel_count),
          frames_(track.frame_count) {
        if (!iso_ || frames_ == 0 || channels_ == 0) {
            throw ScarletBookError("track audio source is incomplete");
        }
        const std::uint32_t limit = track_.start_lsn + track_.length_lsn;
        end_lsn_ = limit + 8;
        // Keep the eight-sector lookahead when it stays inside the area. A track
        // that ends on the area audio sector must not parse the sector after it.
        if (area_.track_end_lsn != 0 && area_.track_end_lsn >= track_.start_lsn && area_.track_end_lsn < end_lsn_) {
            end_lsn_ = area_.track_end_lsn;
        }
        begin_lsn_ = track_.start_lsn > kBackwardSectors ? track_.start_lsn - kBackwardSectors : 0;
        // Track 1 starts on the area audio sector. Include that sector so the
        // 48-sector lookback does not begin in the lead-in.
        if (area_.track_start_lsn != 0 && area_.track_start_lsn <= track_.start_lsn && area_.track_start_lsn > begin_lsn_) {
            begin_lsn_ = area_.track_start_lsn;
        }
        if (area_.frame_format == FrameFormat::Dst) {
            OpenDecoder();
            return;
        }
        ParsedSector first;
        const std::uint32_t expected = ExpectedAudioPerSector(area_.frame_format, channels_);
        if (ReadParsed(track_.start_lsn, first) && first.dst) {
            OpenDecoder();
            return;
        }
        if (expected != 0 && AudioPayloadSize(first) == expected && !first.dst) {
            direct_ = true;
            audio_per_sector_ = expected;
            origin_lsn_ = track_.start_lsn;
            AlignToStartFrame(first);
        }
        next_lsn_ = track_.start_lsn;
    }

    ~TrackAudio() override { avcodec_free_context(&codec_); }

    TrackAudio(const TrackAudio&) = delete;
    TrackAudio& operator=(const TrackAudio&) = delete;

    std::uint32_t Channels() const override { return channels_; }
    std::uint32_t FrameCount() const override { return frames_; }
    bool UsesDirectSectorSeek() const override { return direct_; }

    std::size_t ReadInterleaved(std::uint64_t offset, std::span<std::uint8_t> destination) override {
        const std::uint64_t total = static_cast<std::uint64_t>(frames_) * kSacdFrameBytesPerChannel * channels_;
        if (destination.empty() || offset >= total) {
            return 0;
        }
        const std::uint64_t remain = total - offset;
        const std::size_t want = static_cast<std::uint64_t>(destination.size()) < remain
            ? destination.size()
            : static_cast<std::size_t>(remain);
        if (codec_ != nullptr) {
            return ReadDst(offset, destination.first(want));
        }
        if (direct_) {
            return ReadDirect(offset, destination.first(want));
        }
        return ReadSequential(offset, destination.first(want));
    }

private:
    struct Slot {
        std::uint32_t frame = ~std::uint32_t{0};
        std::vector<std::uint8_t> bytes;
    };

    void OpenDecoder() {
        const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_DST);
        if (codec == nullptr) {
            throw ScarletBookError("FFmpeg DST decoder is unavailable");
        }
        // FFmpeg 9 reports AV_SAMPLE_FMT_DSD, where one sample is one byte.
        // 2,822,400 therefore yields 37,632 bytes/channel. Probe and keep the
        // rate that returns the Scarlet Book 4,704-byte channel frame.
        if (!TryOpen(codec, static_cast<int>(kSacdSampleRate)) && !TryOpen(codec, 352800)) {
            avcodec_free_context(&codec_);
            throw ScarletBookError("DST decoder frame size is not 4704 bytes per channel");
        }
    }

    bool TryOpen(const AVCodec* codec, int sample_rate) {
        avcodec_free_context(&codec_);
        codec_ = avcodec_alloc_context3(codec);
        if (codec_ == nullptr) {
            return false;
        }
        codec_->sample_rate = sample_rate;
        av_channel_layout_default(&codec_->ch_layout, static_cast<int>(channels_));
        codec_->request_sample_fmt = AV_SAMPLE_FMT_DSD;
        if (avcodec_open2(codec_, codec, nullptr) < 0) {
            avcodec_free_context(&codec_);
            return false;
        }
        const std::uint8_t probe[2] = {0x00, 0xA5};
        AVFrame* frame = DecodePacket(probe, 2, false);
        const bool ok = frame != nullptr && frame->nb_samples == static_cast<int>(kSacdFrameBytesPerChannel) &&
                        frame->format == static_cast<int>(AV_SAMPLE_FMT_DSD);
        av_frame_free(&frame);
        if (!ok) {
            avcodec_free_context(&codec_);
            return false;
        }
        avcodec_flush_buffers(codec_);
        return true;
    }

    AVFrame* DecodePacket(const std::uint8_t* data, std::size_t size, bool required) {
        if (size > 0x7FFFFFFFu) {
            if (required) {
                throw ScarletBookError("DST access unit is too large");
            }
            return nullptr;
        }
        AVPacket* packet = av_packet_alloc();
        AVFrame* frame = av_frame_alloc();
        if (packet == nullptr || frame == nullptr || av_new_packet(packet, static_cast<int>(size)) < 0) {
            av_packet_free(&packet);
            av_frame_free(&frame);
            if (required) {
                throw ScarletBookError("DST packet allocation failed");
            }
            return nullptr;
        }
        std::memcpy(packet->data, data, size);
        const int sent = avcodec_send_packet(codec_, packet);
        av_packet_free(&packet);
        if (sent < 0) {
            av_frame_free(&frame);
            if (required) {
                throw ScarletBookError("DST decode send failed (" + std::to_string(sent) + ")");
            }
            return nullptr;
        }
        const int received = avcodec_receive_frame(codec_, frame);
        if (received < 0) {
            av_frame_free(&frame);
            if (required) {
                throw ScarletBookError("DST decode receive failed (" + std::to_string(received) + ")");
            }
            return nullptr;
        }
        return frame;
    }

    bool ReadParsed(std::uint32_t lsn, ParsedSector& parsed) const {
        const std::uint64_t offset = static_cast<std::uint64_t>(lsn) * sector_size_ + sector_offset_;
        if (offset + kSacdLsnSize > iso_->Size()) {
            return false;
        }
        parsed = ParsedSector{};
        parsed.bytes.resize(kSacdLsnSize);
        iso_->ReadAt(offset, parsed.bytes);
        const AudioSectorHeader header = DecodeAudioSectorHeader(parsed.bytes[0]);
        parsed.dst = header.dst_encoded;
        std::size_t cursor = 1;
        if (cursor + static_cast<std::size_t>(header.packet_info_count) * 2 > kSacdLsnSize) {
            throw ScarletBookError("audio sector packet table exceeds the sector");
        }
        parsed.packets.resize(header.packet_info_count);
        for (std::uint8_t index = 0; index < header.packet_info_count; ++index) {
            const std::uint16_t word = static_cast<std::uint16_t>(
                (static_cast<std::uint16_t>(parsed.bytes[cursor]) << 8) | parsed.bytes[cursor + 1]);
            cursor += 2;
            const AudioPacketInfo info = DecodeAudioPacketInfo(word);
            parsed.packets[index].frame_start = info.frame_start;
            parsed.packets[index].data_type = info.data_type;
            parsed.packets[index].length = info.packet_length;
        }
        if (header.frame_info_count != 0) {
            const std::size_t frame_bytes = header.dst_encoded ? 4u : 3u;
            if (cursor + static_cast<std::size_t>(header.frame_info_count) * frame_bytes > kSacdLsnSize) {
                throw ScarletBookError("audio sector frame table exceeds the sector");
            }
            parsed.frames.resize(header.frame_info_count);
            for (std::uint8_t index = 0; index < header.frame_info_count; ++index) {
                const std::uint8_t flags = header.dst_encoded ? parsed.bytes[cursor + 3] : 0;
                parsed.frames[index] = DecodeAudioFrameInfo(
                    parsed.bytes[cursor], parsed.bytes[cursor + 1], parsed.bytes[cursor + 2], flags);
                cursor += frame_bytes;
            }
        }
        for (PacketView& packet : parsed.packets) {
            if (cursor + packet.length > kSacdLsnSize) {
                throw ScarletBookError("audio packet exceeds the sector");
            }
            packet.payload = static_cast<std::uint32_t>(cursor);
            cursor += packet.length;
        }
        return true;
    }

    static std::uint32_t AudioPayloadSize(const ParsedSector& sector) {
        std::uint32_t total = 0;
        for (const PacketView& packet : sector.packets) {
            if (packet.data_type == kDataTypeAudio) {
                total += packet.length;
            }
        }
        return total;
    }

    bool FrameInSector(const ParsedSector& sector, std::uint32_t lsn) {
        if (sector.frames.empty()) {
            return false;
        }
        std::uint32_t audio_before = 0;
        std::size_t info = 0;
        for (const PacketView& packet : sector.packets) {
            if (packet.data_type != kDataTypeAudio) {
                continue;
            }
            if (packet.frame_start) {
                if (info >= sector.frames.size()) {
                    throw ScarletBookError("audio sector has more frame starts than timecodes");
                }
                const AudioFrameInfo& frame = sector.frames[info++];
                if (FrameIndex(frame.minutes, frame.seconds, frame.frames) == track_.start_frame) {
                    if (audio_before >= audio_per_sector_) {
                        throw ScarletBookError("track starts past the audio in its first sector");
                    }
                    lead_bytes_ = audio_before;
                    origin_lsn_ = lsn;
                    return true;
                }
            }
            audio_before += packet.length;
        }
        return false;
    }

    void AlignToStartFrame(const ParsedSector& first) {
        if (first.frames.empty() || FrameInSector(first, track_.start_lsn)) {
            return;
        }
        for (std::uint32_t lsn = track_.start_lsn + 1; lsn <= end_lsn_; ++lsn) {
            ParsedSector sector;
            if (!ReadParsed(lsn, sector)) {
                break;
            }
            if (FrameInSector(sector, lsn)) {
                return;
            }
        }
        throw ScarletBookError("track frame was not found in the uncompressed stream");
    }

    void AppendTrackAudio(std::vector<std::uint8_t>& destination, const ParsedSector& sector) {
        if (sector.frames.empty() && !saw_timecode_) {
            AppendAudio(destination, sector);
            return;
        }
        saw_timecode_ = saw_timecode_ || !sector.frames.empty();
        std::size_t info = 0;
        for (const PacketView& packet : sector.packets) {
            if (packet.data_type != kDataTypeAudio) {
                continue;
            }
            if (packet.frame_start) {
                if (info >= sector.frames.size()) {
                    throw ScarletBookError("audio sector has more frame starts than timecodes");
                }
                const AudioFrameInfo& frame = sector.frames[info++];
                if (!started_ && FrameIndex(frame.minutes, frame.seconds, frame.frames) == track_.start_frame) {
                    started_ = true;
                }
            }
            if (!started_) {
                continue;
            }
            if (static_cast<std::size_t>(packet.payload) + packet.length > sector.bytes.size()) {
                throw ScarletBookError("audio packet exceeds the sector");
            }
            destination.insert(
                destination.end(),
                sector.bytes.begin() + packet.payload,
                sector.bytes.begin() + packet.payload + packet.length);
        }
    }

    void AppendAudio(std::vector<std::uint8_t>& destination, const ParsedSector& sector) const {
        for (const PacketView& packet : sector.packets) {
            if (packet.data_type != kDataTypeAudio) {
                continue;
            }
            destination.insert(
                destination.end(),
                sector.bytes.begin() + packet.payload,
                sector.bytes.begin() + packet.payload + packet.length);
        }
    }

    std::size_t ReadDirect(std::uint64_t offset, std::span<std::uint8_t> destination) {
        std::size_t filled = 0;
        std::uint64_t position = offset;
        while (filled < destination.size()) {
            const std::uint64_t head = audio_per_sector_ - lead_bytes_;
            std::uint64_t sector_index = 0;
            std::uint64_t skip = 0;
            if (position < head) {
                skip = lead_bytes_ + position;
            } else {
                const std::uint64_t rest = position - head;
                sector_index = 1 + rest / audio_per_sector_;
                skip = rest % audio_per_sector_;
            }
            if (sector_index > 0xFFFFFFFFull || origin_lsn_ > 0xFFFFFFFFu - static_cast<std::uint32_t>(sector_index)) {
                throw ScarletBookError("uncompressed sector index overflow");
            }
            const std::uint32_t lsn = origin_lsn_ + static_cast<std::uint32_t>(sector_index);
            if (area_.track_end_lsn != 0 && lsn > area_.track_end_lsn) {
                return filled;
            }
            ParsedSector sector;
            if (!ReadParsed(lsn, sector)) {
                throw ScarletBookError("uncompressed audio sector is outside the ISO");
            }
            std::vector<std::uint8_t> audio;
            AppendAudio(audio, sector);
            const bool area_tail = area_.track_end_lsn != 0 && lsn == area_.track_end_lsn;
            if (area_tail && audio.size() < audio_per_sector_) {
                if (skip >= audio.size()) {
                    return filled;
                }
            } else if (audio.size() != audio_per_sector_ || skip > audio.size()) {
                throw ScarletBookError("uncompressed sector audio size is not constant");
            }
            const std::size_t take = std::min(destination.size() - filled, audio.size() - static_cast<std::size_t>(skip));
            if (take == 0) {
                return filled;
            }
            std::memcpy(destination.data() + filled, audio.data() + static_cast<std::size_t>(skip), take);
            filled += take;
            position += take;
        }
        return filled;
    }

    std::size_t ReadSequential(std::uint64_t offset, std::span<std::uint8_t> destination) {
        const std::uint64_t end = offset + destination.size();
        while (prefix_.size() < end && !sequential_done_) {
            if (next_lsn_ > end_lsn_) {
                sequential_done_ = true;
                break;
            }
            ParsedSector sector;
            if (!ReadParsed(next_lsn_, sector)) {
                sequential_done_ = true;
                break;
            }
            ++next_lsn_;
            AppendTrackAudio(prefix_, sector);
        }
        if (offset > prefix_.size()) {
            return 0;
        }
        const std::size_t available = prefix_.size() - static_cast<std::size_t>(offset);
        const std::size_t count = destination.size() < available ? destination.size() : available;
        if (count != destination.size()) {
            throw ScarletBookError("uncompressed track ended before the requested byte");
        }
        std::memcpy(destination.data(), prefix_.data() + static_cast<std::size_t>(offset), count);
        return count;
    }

    Taken TakeFrame(Cursor cursor) const {
        Taken taken;
        bool started = false;
        for (int guard = 0; guard < 8192; ++guard) {
            if (cursor.lsn > end_lsn_) {
                break;
            }
            ParsedSector sector;
            if (!ReadParsed(cursor.lsn, sector)) {
                break;
            }
            if (!cursor.infos_loaded) {
                cursor.infos.insert(cursor.infos.end(), sector.frames.begin(), sector.frames.end());
                cursor.infos_loaded = true;
            }
            if (cursor.packet >= sector.packets.size()) {
                ++cursor.lsn;
                cursor.packet = 0;
                cursor.infos.clear();
                cursor.infos_loaded = false;
                continue;
            }
            const PacketView& packet = sector.packets[cursor.packet];
            const bool audio = packet.data_type == kDataTypeAudio;
            if (audio && packet.frame_start && started) {
                taken.next = cursor;
                taken.ok = !taken.unit.empty();
                return taken;
            }
            if (audio && packet.frame_start && !started) {
                started = true;
                taken.start_lsn = cursor.lsn;
                if (!cursor.infos.empty()) {
                    taken.info = cursor.infos.front();
                    cursor.infos.pop_front();
                }
            }
            if (audio && started) {
                if (static_cast<std::size_t>(packet.payload) + packet.length > sector.bytes.size()) {
                    throw ScarletBookError("DST packet exceeds the sector");
                }
                taken.unit.insert(
                    taken.unit.end(),
                    sector.bytes.begin() + packet.payload,
                    sector.bytes.begin() + packet.payload + packet.length);
            }
            ++cursor.packet;
        }
        if (started && !taken.unit.empty()) {
            taken.ok = true;
            taken.next.lsn = end_lsn_ + 1;
        }
        return taken;
    }

    bool FirstAudioStartsFrame(std::uint32_t lsn) const {
        if (lsn > end_lsn_) {
            return false;
        }
        ParsedSector sector;
        if (!ReadParsed(lsn, sector)) {
            return false;
        }
        for (const PacketView& packet : sector.packets) {
            if (packet.data_type == kDataTypeAudio) {
                return packet.frame_start;
            }
        }
        return false;
    }

    void EnsureOrigin() {
        if (origin_ready_) {
            return;
        }
        Cursor cursor;
        cursor.lsn = begin_lsn_;
        while (cursor.lsn <= end_lsn_) {
            const Cursor at = cursor;
            const Taken taken = TakeFrame(cursor);
            if (!taken.ok) {
                break;
            }
            const std::uint32_t absolute = FrameIndex(taken.info.minutes, taken.info.seconds, taken.info.frames);
            if (absolute == track_.start_frame) {
                index_[0] = at;
                origin_ready_ = true;
                return;
            }
            if (absolute > track_.start_frame) {
                break;
            }
            cursor = taken.next;
        }
        throw ScarletBookError("track frame was not found in the DST stream");
    }

    Cursor CursorFor(std::uint32_t relative) {
        EnsureOrigin();
        auto it = index_.upper_bound(relative);
        if (it == index_.begin()) {
            throw ScarletBookError("DST frame index has no origin");
        }
        --it;
        std::uint32_t frame = it->first;
        Cursor cursor = it->second;
        while (frame < relative) {
            const Taken taken = TakeFrame(cursor);
            if (!taken.ok) {
                throw ScarletBookError("DST frame ended before the requested frame");
            }
            Cursor next = taken.next;
            const std::uint32_t span = taken.info.sector_count;
            if (span > 1 && taken.start_lsn <= 0xFFFFFFFFu - span) {
                const std::uint32_t candidate = taken.start_lsn + span;
                if (FirstAudioStartsFrame(candidate)) {
                    Cursor trial;
                    trial.lsn = candidate;
                    const Taken peek = TakeFrame(trial);
                    const std::uint32_t expected = track_.start_frame + frame + 1;
                    if (peek.ok && FrameIndex(peek.info.minutes, peek.info.seconds, peek.info.frames) == expected) {
                        next = trial;
                    }
                }
            }
            ++frame;
            index_[frame] = next;
            cursor = next;
        }
        return cursor;
    }

    std::vector<std::uint8_t> DecodeRelative(std::uint32_t relative) {
        const Cursor cursor = CursorFor(relative);
        const Taken taken = TakeFrame(cursor);
        if (!taken.ok) {
            throw ScarletBookError("DST frame could not be reassembled");
        }
        const std::uint32_t absolute = FrameIndex(taken.info.minutes, taken.info.seconds, taken.info.frames);
        if (absolute != track_.start_frame + relative) {
            throw ScarletBookError("DST frame timecode does not match the track");
        }
        if (relative + 1 < frames_) {
            index_[relative + 1] = taken.next;
        }
        AVFrame* frame = DecodePacket(taken.unit.data(), taken.unit.size(), true);
        const int samples = frame->nb_samples;
        const int decoded_channels = frame->ch_layout.nb_channels;
        const bool format_ok = frame->format == static_cast<int>(AV_SAMPLE_FMT_DSD) &&
                               samples == static_cast<int>(kSacdFrameBytesPerChannel) &&
                               decoded_channels == static_cast<int>(channels_) && frame->data[0] != nullptr;
        std::vector<std::uint8_t> bytes;
        if (format_ok) {
            bytes.assign(frame->data[0], frame->data[0] + static_cast<std::size_t>(samples) * static_cast<std::size_t>(decoded_channels));
        }
        av_frame_free(&frame);
        if (!format_ok) {
            throw ScarletBookError("DST decoder returned an unexpected frame");
        }
        return bytes;
    }

    void Cache(std::uint32_t relative) {
        Slot& slot = ring_[relative % kRingFrames];
        if (slot.frame == relative) {
            return;
        }
        slot.bytes = DecodeRelative(relative);
        slot.frame = relative;
    }

    const std::vector<std::uint8_t>& FrameBytes(std::uint32_t relative) {
        Cache(relative);
        if (relative + 1 < frames_) {
            Cache(relative + 1);
        }
        if (relative + 2 < frames_) {
            Cache(relative + 2);
        }
        return ring_[relative % kRingFrames].bytes;
    }

    std::size_t ReadDst(std::uint64_t offset, std::span<std::uint8_t> destination) {
        const std::uint64_t bytes_per_frame = static_cast<std::uint64_t>(kSacdFrameBytesPerChannel) * channels_;
        std::size_t filled = 0;
        while (filled < destination.size()) {
            const std::uint64_t position = offset + filled;
            const std::uint32_t relative = static_cast<std::uint32_t>(position / bytes_per_frame);
            const std::uint64_t within = position % bytes_per_frame;
            if (relative >= frames_) {
                break;
            }
            const std::vector<std::uint8_t>& frame = FrameBytes(relative);
            if (within >= frame.size()) {
                throw ScarletBookError("DST frame is shorter than a Scarlet Book frame");
            }
            const std::size_t take = std::min(destination.size() - filled, frame.size() - static_cast<std::size_t>(within));
            std::memcpy(destination.data() + filled, frame.data() + static_cast<std::size_t>(within), take);
            filled += take;
        }
        return filled;
    }

    std::shared_ptr<const IsoRandomAccess> iso_;
    std::uint32_t sector_size_ = kSacdLsnSize;
    std::uint32_t sector_offset_ = 0;
    Area area_;
    Track track_;
    std::uint32_t channels_ = 0;
    std::uint32_t frames_ = 0;
    std::uint32_t begin_lsn_ = 0;
    std::uint32_t end_lsn_ = 0;
    bool direct_ = false;
    std::uint32_t audio_per_sector_ = 0;
    std::uint32_t origin_lsn_ = 0;
    std::uint32_t lead_bytes_ = 0;
    bool saw_timecode_ = false;
    bool started_ = false;
    std::vector<std::uint8_t> prefix_;
    std::uint32_t next_lsn_ = 0;
    bool sequential_done_ = false;
    AVCodecContext* codec_ = nullptr;
    bool origin_ready_ = false;
    std::map<std::uint32_t, Cursor> index_;
    std::array<Slot, kRingFrames> ring_{};
};

}  // namespace

std::unique_ptr<VirtualDsfStream> OpenTrackStream(
    std::shared_ptr<const IsoRandomAccess> iso,
    const Disc& disc,
    const Area& area,
    const Track& track,
    std::vector<std::uint8_t> id3,
    std::uint8_t pad_byte) {
    auto audio = std::make_unique<TrackAudio>(std::move(iso), disc, area, track);
    return std::make_unique<VirtualDsfStream>(std::move(audio), std::move(id3), pad_byte);
}

}  // namespace sacdmmvfs
