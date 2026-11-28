#pragma once

namespace sacdmmvfs {

// True when this build of libavcodec registered the DST decoder.
bool DstDecoderAvailable();

int SqliteLibraryVersion();

}  // namespace sacdmmvfs
