#include "core/contracts.hpp"

#include "catalog/catalog_store.hpp"
#include "catalog/sidecar_store.hpp"
#include "core/sacd_model.hpp"
#include "core/virtual_dsf_stream.hpp"
#include "vfs/winfsp_host.hpp"

#include <sqlite3.h>

extern "C" {
#include <libavcodec/avcodec.h>
}

namespace sacdmmvfs {

bool DstDecoderAvailable() {
    return avcodec_find_decoder(AV_CODEC_ID_DST) != nullptr;
}

int SqliteLibraryVersion() {
    return sqlite3_libversion_number();
}

}  // namespace sacdmmvfs
