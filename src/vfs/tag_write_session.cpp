#include "vfs/tag_write_session.hpp"

#include "catalog/id3_synthesizer.hpp"
#include "core/virtual_dsf_stream.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace sacdmmvfs {
namespace {

std::uint64_t LoadLe64(const std::uint8_t* bytes) {
    std::uint64_t value = 0;
    for (int shift = 0; shift < 8; ++shift) {
        value |= static_cast<std::uint64_t>(bytes[shift]) << (8 * shift);
    }
    return value;
}

long ValidateId3(const std::vector<std::uint8_t>& staged) {
    if (staged.empty()) {
        return kNtSuccess;
    }
    if (staged.size() < 10 || staged[0] != 'I' || staged[1] != 'D' || staged[2] != '3') {
        return kNtInvalidParameter;
    }
    const std::uint8_t major = staged[3];
    const std::uint8_t revision = staged[4];
    const std::uint8_t flags = staged[5];
    if ((major != 3 && major != 4) || revision != 0) {
        return kNtInvalidParameter;
    }
    std::uint32_t tag_size = 0;
    if (!DecodeSynchsafe32(staged.data() + 6, tag_size)) {
        return kNtInvalidParameter;
    }
    const std::uint64_t footer = (major == 4 && (flags & 0x10) != 0) ? 10ull : 0ull;
    const std::uint64_t declared = 10ull + static_cast<std::uint64_t>(tag_size) + footer;
    if (staged.size() < declared) {
        return kNtInvalidParameter;
    }
    for (std::size_t index = static_cast<std::size_t>(declared); index < staged.size(); ++index) {
        if (staged[index] != 0) {
            return kNtInvalidParameter;
        }
    }
    return kNtSuccess;
}

}  // namespace

TagWriteSession::TagWriteSession(std::uint64_t audio_bytes, std::vector<std::uint8_t> header, std::vector<std::uint8_t> id3)
    : audio_bytes_(audio_bytes), header_(std::move(header)), original_id3_(std::move(id3)), staged_(original_id3_) {
    if (header_.size() != kDsfFileHeaderBytes) {
        throw std::invalid_argument("DSF header must be 92 bytes");
    }
    std::memcpy(shadow_, header_.data(), sizeof(shadow_));
}

std::uint64_t TagWriteSession::FileSize() const {
    return kDsfFileHeaderBytes + audio_bytes_ + staged_.size();
}

std::vector<std::uint8_t> TagWriteSession::Header() const {
    std::vector<std::uint8_t> header = header_;
    std::memcpy(header.data(), shadow_, sizeof(shadow_));
    return header;
}

void TagWriteSession::RecomputeDirty() {
    const bool header_changed = std::memcmp(shadow_, header_.data(), sizeof(shadow_)) != 0;
    dirty_ = header_changed || staged_ != original_id3_;
}

void TagWriteSession::NoteLastWriteTime(std::uint64_t filetime) {
    if (filetime == 0) {
        return;
    }
    explicit_last_write_ = true;
    explicit_last_write_time_ = filetime;
}

long TagWriteSession::Write(std::uint64_t offset, std::span<const std::uint8_t> data, std::uint32_t* bytes_written) {
    if (bytes_written != nullptr) {
        *bytes_written = 0;
    }
    if (data.empty()) {
        return kNtSuccess;
    }
    if (data.size() > 0xFFFFFFFFu || offset > ~std::uint64_t{0} - data.size()) {
        return kNtInvalidParameter;
    }
    const std::uint64_t end = offset + data.size();
    const std::uint64_t audio_begin = kDsfFileHeaderBytes;
    const std::uint64_t audio_end = kDsfFileHeaderBytes + audio_bytes_;
    if (offset < audio_end && end > audio_begin) {
        return kNtAccessDenied;
    }
    if (offset < kDsfFileHeaderBytes && end > 28) {
        const std::uint64_t begin = std::max<std::uint64_t>(offset, 28);
        const std::uint64_t last = std::min<std::uint64_t>(end, kDsfFileHeaderBytes);
        for (std::uint64_t index = begin; index < last; ++index) {
            if (data[static_cast<std::size_t>(index - offset)] != header_[static_cast<std::size_t>(index)]) {
                return kNtAccessDenied;
            }
        }
    }
    if (offset < 28) {
        const std::uint64_t last = std::min<std::uint64_t>(end, 28);
        std::memcpy(shadow_ + offset, data.data(), static_cast<std::size_t>(last - offset));
    }
    if (end > audio_end) {
        const std::uint64_t begin = std::max<std::uint64_t>(offset, audio_end);
        const std::uint64_t id3_begin = begin - audio_end;
        const std::uint64_t id3_end = end - audio_end;
        if (staged_.size() < id3_end) {
            staged_.resize(static_cast<std::size_t>(id3_end), 0);
        }
        std::memcpy(
            staged_.data() + static_cast<std::size_t>(id3_begin),
            data.data() + static_cast<std::size_t>(begin - offset),
            static_cast<std::size_t>(id3_end - id3_begin));
    }
    RecomputeDirty();
    if (bytes_written != nullptr) {
        *bytes_written = static_cast<std::uint32_t>(data.size());
    }
    return kNtSuccess;
}

long TagWriteSession::SetEndOfFile(std::uint64_t new_size, bool set_allocation_size) {
    const std::uint64_t current = FileSize();
    if (set_allocation_size && new_size >= current) {
        return kNtSuccess;
    }
    if (new_size < kDsfFileHeaderBytes + audio_bytes_) {
        return kNtAccessDenied;
    }
    staged_.resize(static_cast<std::size_t>(new_size - kDsfFileHeaderBytes - audio_bytes_), 0);
    RecomputeDirty();
    return kNtSuccess;
}

long TagWriteSession::Commit(std::vector<std::uint8_t>& id3) const {
    if (std::memcmp(shadow_, "DSD ", 4) != 0 || LoadLe64(shadow_ + 4) != 28) {
        return kNtInvalidParameter;
    }
    const std::uint64_t expect_total = kDsfFileHeaderBytes + audio_bytes_ + staged_.size();
    const std::uint64_t expect_meta = staged_.empty() ? 0 : kDsfFileHeaderBytes + audio_bytes_;
    if (LoadLe64(shadow_ + 0x0C) != expect_total || LoadLe64(shadow_ + 0x14) != expect_meta) {
        return kNtInvalidParameter;
    }
    const long id3_status = ValidateId3(staged_);
    if (id3_status != kNtSuccess) {
        return id3_status;
    }
    id3 = staged_;
    return kNtSuccess;
}

void TagWriteSession::AcceptCommit() {
    std::memcpy(header_.data(), shadow_, sizeof(shadow_));
    original_id3_ = staged_;
    explicit_last_write_ = false;
    explicit_last_write_time_ = 0;
    dirty_ = false;
}

bool ShouldApplySidecarTimestamp(const TagWriteSession& session, bool honor_mm_timestamp_reset) {
    return session.dirty() && honor_mm_timestamp_reset && session.has_explicit_last_write_time();
}

}  // namespace sacdmmvfs
