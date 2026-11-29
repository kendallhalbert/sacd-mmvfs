#pragma once

#include "core/iso_file.hpp"
#include "core/sacd_model.hpp"
#include "core/virtual_dsf_stream.hpp"

#include <memory>
#include <vector>

namespace sacdmmvfs {

// Opens one track. The stream owns a per-instance DST decoder when the area is DST.
std::unique_ptr<VirtualDsfStream> OpenTrackStream(
    std::shared_ptr<const IsoRandomAccess> iso,
    const Disc& disc,
    const Area& area,
    const Track& track,
    std::vector<std::uint8_t> id3,
    std::uint8_t pad_byte);

}  // namespace sacdmmvfs
