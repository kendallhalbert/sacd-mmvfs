# Open issues

Findings from the 14 December 2026 review. The DST track that starts on the area audio sector is fixed in 1.0.1 and is not listed here.

## Direct-mode read fails when one sector's audio payload changes size

`ReadDirect` in `src/core/dst_decoder.cpp` throws `uncompressed sector audio size is not constant` when `AppendAudio` returns a length other than the first sector's payload. `HostRead` returns `STATUS_UNEXPECTED_IO_ERROR` for that read.

This path is the uncompressed reader (`frame_format` 2 and 3). It does not use the DST search start. The first failure on an open file is logged with the virtual path, offset, and length. Lines written before that change named no file, so the disc that produced the 14 December 2026 lines is not identified.
