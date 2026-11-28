# Sprint 2 — SQLite Catalog Cache & Raw `.id3` Sidecar Store

Implement Sprint 2 (`src/catalog/`): a persistent SQLite WAL catalog cache for sub-200ms cold-start mounts, a compliant ID3v2.3 synthesizer, and a raw `.id3` sidecar store that preserves MediaMonkey tags and artwork losslessly.

Use `@docs/dsf_id3_spec.md` Sections 2 and 4 for ID3v2.3 binary encoding rules and sidecar presence semantics.

### Technical Requirements
1. **SQLite Catalog (`src/catalog/catalog_store.hpp/.cpp`):**
   - Enable WAL mode (`PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL; PRAGMA foreign_keys=ON;`).
   - Schema (`schema_version = 1`):
     - `isos` (`id`, `source_path` UNIQUE, `iso_sha256_prefix`, `file_size`, `mtime_ft`, `album_folder_name`, `master_toc_blob`, `last_verified_ft`)
     - `areas` (`id`, `iso_id`, `area_type` [2CH/MCH], `channel_count`, `frame_format`, `folder_name`)
     - `tracks` (`id`, `area_id`, `track_num`, `filename`, `start_lsn`, `end_lsn`, `start_frame`, `frame_count`, `audio_bytes`, `default_id3_blob`, `has_sidecar` INTEGER, `sidecar_size`, `sidecar_mtime_ft`)
   - Sanitize virtual folder and filenames for Windows NTFS rules (strip `<>:"/\|?*`, trailing dots/spaces, reserved device names like `CON`/`NUL`, resolve duplicate album folder collisions deterministically by appending a short hash).
   - Provide fast in-memory snapshot hydration (`LoadVirtualTree()`) from `catalog.db` so the WinFsp host mounts immediately before background ISO verification runs.
   - Provide incremental diffing (`SyncIsoRoots()`) that only re-parses ISOs whose `file_size` or `mtime_ft` changed, returning added/updated/removed virtual paths for WinFsp notifications.

2. **Default ID3v2.3 Synthesizer (`src/catalog/id3_synthesizer.hpp/.cpp`):**
   - Follow `@docs/dsf_id3_spec.md` Section 2 strictly:
     - 10-byte ID3v2.3.0 header (`0x03 0x00`) with 28-bit **synchsafe** `tag_size`.
     - 10-byte frame headers with **non-synchsafe `be32`** `frame_size`.
     - UTF-16LE with `0xFF 0xFE` BOM (`0x01` encoding byte; never emit `0x03` UTF-8 in v2.3).
   - Synthesize `TIT2`, `TPE1`, `TPE2`, `TALB`, `TRCK` (`NN/TT`), `TPOS` (when `album_set_size > 1`), `TYER`, `TCOM`, `TSRC`, and `TPUB`.
   - When `config.area_mode == Both` and the track is Multichannel, append `" " + config.mch_album_suffix` to `TALB` so MediaMonkey never interleaves Stereo and 5.1 tracks into one album.

3. **Raw Sidecar Store (`src/catalog/sidecar_store.hpp/.cpp`):**
   - Layout under `data_dir\sidecars\<iso_sha256_prefix>\`:
     - `<area>_track<NN>.id3` storing raw byte-for-byte ID3v2 payloads written by MediaMonkey (zero re-serialization).
     - `artwork\<area>\` storing whitelisted album-folder cover images (`.jpg`, `.jpeg`, `.png`, `.webp`).
   - Implement exact sidecar presence semantics per `@docs/dsf_id3_spec.md` Section 4.3:
     - Sidecar absent (`has_sidecar == 0`): serve `default_id3_blob`.
     - Sidecar exists with 0 bytes (`has_sidecar == 1, sidecar_size == 0`): serve empty ID3 (`metadata_offset = 0`), do NOT fall back to `default_id3_blob`.
   - Implement atomic sidecar writes: write to `<target>.tmp.<tid>`, `FlushFileBuffers`, then `MoveFileExW(..., MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)`.
   - Compute deterministic track metadata: `FileSize = 92 + audio_bytes + active_id3.size()` and `LastWriteTime = max(iso_mtime_ft, sidecar_mtime_ft)`.
   - Support explicit timestamp updates (`SetSidecarTimestamp`) when MediaMonkey restores timestamps after a tag write.

4. **Tests (`tests/test_catalog.cpp`, `tests/test_sidecar.cpp`, `tests/test_id3_synthesizer.cpp`):**
   - Cold-start benchmark: populate `catalog.db` with 500 synthetic multi-area ISOs (6,000+ virtual `.dsf` tracks), close DB, reopen, call `LoadVirtualTree()`, and assert total load time is under 200 ms.
   - Verify ID3v2.3 binary output: synchsafe tag header size, `be32` (non-synchsafe) frame sizes for payloads exceeding 128 bytes, UTF-16LE BOM encoding, and `TALB` suffix logic across all three `area_mode` values.
   - Verify absent sidecar vs. explicit 0-byte sidecar behavior, atomic sidecar commits leaving no `.tmp` files, and NTFS filename sanitization on hostile SACD titles.

### Verification Gate
- Build `x64-release` cleanly and run `ctest --preset x64-release --output-on-failure`. All tests—including the 500-ISO under-200ms benchmark—must pass.
