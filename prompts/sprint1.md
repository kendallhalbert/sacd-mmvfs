# Sprint 1 — Scarlet Book ISO Parser & Virtual DSF Byte-Mapper

Implement Sprint 1 (`src/core/`): a pure, WinFsp-independent library that parses Scarlet Book SACD `.iso` images and serves deterministic, arbitrary-offset Sony DSF byte reads for both uncompressed DSD and DST-compressed tracks.

Use `@docs/scarlet_book_spec.md` for all Scarlet Book offsets, sector geometry, and DST framing, and `@docs/dsf_id3_spec.md` Section 1 for the exact 92-byte Sony DSF v1.01 header layout.

### Technical Requirements
1. **Scarlet Book ISO Parser (`src/core/scarlet_book_parser.hpp/.cpp`):**
   - Auto-detect 2,048-byte (`SACD_LSN_SIZE`) vs. 2,064-byte (`SACD_PSN_SIZE`) sectors via `"SACDMTOC"` at LSN 510 per `docs/scarlet_book_spec.md` Section 1.
   - Parse Master TOC (`SACDMTOC`), Master Text (`SACDText`, prefer `"en"` channel else channel `0`, decode character sets `0..7` to UTF-8 via `MultiByteToWideChar`), and Area TOCs (`TWOCHTOC` / `MULCHTOC`, falling back to `area_X_toc_2_start` if primary fails).
   - Walk Area TOC sectors `1 .. size - 1` by 8-byte ASCII signature (`SACDTRL1`, `SACDTRL2`, `SACD_IGL`, `SACDTTxt`)—never hardcode sector indices.
   - Open `.iso` strictly read-only (`GENERIC_READ`, `FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE`).

2. **Virtual DSF Synthesizer (`src/core/virtual_dsf_stream.hpp/.cpp`):**
   - Emit the exact 92-byte Sony DSF v1.01 header (`DSD `, `fmt `, `data`) defined in `docs/dsf_id3_spec.md` Section 1 (`bits_per_sample = 1`, `block_size_per_channel = 4096`, `sample_rate = 2822400`).
   - Compute `BlocksPerChannel = ceil((sacd_frames * 4704) / 4096)` and `AudioBytes = BlocksPerChannel * 4096 * channels`.
   - Implement arbitrary `Read(uint64_t offset, std::span<uint8_t> out)` across header-to-audio, audio-to-ID3, partial DSF blocks, and 4,704-to-4,096 SACD frame crossings.
   - Apply a `constexpr` 256-byte MSB-to-LSB bit-reversal lookup table to all DSD audio bytes. Pad unused trailing bytes in the final block with `config.final_block_pad_byte` (default `0x00`).

3. **Uncompressed DSD & Per-Instance FFmpeg DST Decoder (`src/core/dst_decoder.hpp/.cpp`):**
   - Decode `audio_sector_header_t`, `audio_packet_info_t`, and `audio_frame_info_t` using explicit big-endian shifts/masks per `docs/scarlet_book_spec.md` Section 7 (no C bitfields).
   - Uncompressed DSD (`dst_encoded == 0`): support direct sector-offset seeking for `DSD 3-in-14` / `3-in-16` using positional `ReadFile` (`OVERLAPPED.Offset`).
   - DST compressed (`dst_encoded == 1`): reassemble multi-sector DST access units matched to track `SACDTRL2` frame bounds, build a sparse on-demand `(frame_idx -> start_lsn)` seek index using `sector_count`, and decode via a **per-instance** FFmpeg `AVCodecContext` (`AV_CODEC_ID_DST`, `AV_SAMPLE_FMT_U8` packed output).
   - Attach a bounded 64-frame decoded ring cache and optional 2-frame sequential lookahead per `VirtualDsfStream` instance.

4. **Tests & Parity Tool:**
   - `tests/test_dsf_mapper.cpp`:
     - Construct synthetic uncompressed DSD tracks in memory spanning exact block alignments, non-aligned tail blocks, stereo and 6-channel layouts.
     - Fuzz 5,000 randomized `(offset, length)` reads and assert byte-for-byte equality against a contiguous reference DSF buffer.
     - Verify exact 92-byte header offsets, bit-reversal accuracy, and `0x00` vs `0x69` tail padding.
   - `tests/tools/dsf_parity_check.cpp`:
     - CLI utility `dsf_parity_check.exe <iso_path> <area:2ch|mch> <track_num> <reference_sacd_extract.dsf> [--pad-byte 0x00|0x69]` that streams the virtual track in randomized chunk sizes, verifies exact SHA-256 parity on the `data` chunk payload, and reports first-mismatch byte offset (noting specifically if any mismatch occurs only in the final 4,096-byte padding region).

### Verification Gate
- Build `x64-release` cleanly at `/W4` and pass all Catch2 tests via `ctest`.
- Report exact command syntax to run `dsf_parity_check.exe` against a local SACD `.iso` and `sacd_extract` reference `.dsf`.
