#pragma once

#include "core/iso_file.hpp"
#include "core/sacd_model.hpp"

#include <string>

namespace sacdmmvfs {

// Parses a Scarlet Book image. The ISO is read with the caller's accessor and is never written.
Disc ParseScarletBook(const IsoRandomAccess& iso, std::wstring source_path = {});

}  // namespace sacdmmvfs
