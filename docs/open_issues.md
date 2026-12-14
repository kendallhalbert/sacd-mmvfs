# Open issues

Findings from the 14 December 2026 review. The DST track that starts on the area audio sector is fixed in 1.0.1 and is not listed here.

## Direct-mode read fails when one sector's audio payload changes size

`ReadDirect` in `src/core/dst_decoder.cpp` throws `uncompressed sector audio size is not constant` when `AppendAudio` returns a length other than the first sector's payload. `Guard` in `src/vfs/winfsp_host.cpp` turns that exception into `STATUS_UNEXPECTED_IO_ERROR` for the whole read.

This path is the uncompressed reader (`frame_format` 2 and 3). It does not use the DST search start. The service log records the exception text and does not name the file, so the disc that produced the 14 December 2026 lines is not identified.

## Read failures are logged without a path

`Guard` writes `error.what()` and nothing else: no virtual path, no LSN, and no file offset. `HostCleanup` also has an empty `catch (...)` around tag commit, so a failure that is not a `std::exception` is discarded with no log line.
