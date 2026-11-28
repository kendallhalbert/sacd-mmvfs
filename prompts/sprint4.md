# Sprint 4 — MediaMonkey 2024 Qualification & `MM5.DB` Verification Toolkit

Implement Sprint 4 (`tests/mm_qualify/`): an automated MediaMonkey 2024 database and playback qualification suite that verifies `MM5.DB` invariants, tag round-trips, artwork persistence, and restart continuity against a live mounted `sacd-mmvfs` drive.

Use `@docs/dsf_id3_spec.md` Section 3 for parsing MediaMonkey-specific ID3v2 frames (`TXXX`, `POPM`, `APIC`, `COMM`).

### Technical Requirements
1. **`MM5.DB` Inspector (`tests/mm_qualify/mm_db_check.cpp` + `inspect_mmdb.ps1`):**
   - Copy `%APPDATA%\MediaMonkey5\MM5.DB` (or `-DbPath`) to a temp file before opening read-only so MediaMonkey never encounters SQLite lock contention.
   - Compile `mm_db_check.exe` linked against vcpkg `sqlite3` (no external sqlite CLI dependency) to verify:
     - `Medias.SerialNumber` matches `static_cast<int32_t>(config.volume_serial)` (verifying signed 32-bit storage of unsigned Windows `VolumeSerialNumber`).
     - `Songs`: count indexed `.dsf` tracks under the virtual drive, assert zero dead-link flags or duplicate paths, and verify Stereo and Multichannel albums have distinct `Album` names when `area_mode == Both`.
     - `TrackGain` / `AlbumGain` populate after MediaMonkey ReplayGain analysis and align with `TXXX:REPLAYGAIN_*` frames in the `.id3` sidecar.
     - Edited tags (`SongTitle`, `Artist`, `Rating`, custom fields) and embedded `APIC` artwork persist in both `.id3` sidecars and `MM5.DB` across a full service restart + MediaMonkey restart.
2. **ID3 Sidecar Verifier (`tests/mm_qualify/verify_id3_sidecars.cpp`):**
   - Parse both ID3v2.3 (`be32` frame sizes) and ID3v2.4 (synchsafe frame sizes) sidecar files written by MediaMonkey.
   - Decode and report `TIT2`, `TPE1`, `TALB`, `TXXX` (ReplayGain), `POPM` (email + byte mapped to MediaMonkey star rating per `@docs/dsf_id3_spec.md` Section 3), `COMM` (`SONGS-DB_*`), and `APIC` (MIME type, picture type, byte size).
   - Cross-check the live virtual `.dsf` header (`total_file_size` and `metadata_offset`) against the sidecar's exact byte length.
3. **Qualification Runbook (`tests/mm_qualify/QUALIFICATION_CHECKLIST.md`):**
   - Step-by-step pass/fail procedure pairing MediaMonkey UI actions (Add/Rescan, Analyze Volume, Edit Properties + star rating + embed cover art, Save image to album folder, attempt Delete from Computer / Auto-Organize to confirm safe rejection, restart service + MediaMonkey) with exact `mm_db_check.exe` and `verify_id3_sidecars.exe` assertions at each checkpoint.

### Verification Gate
- Build `mm_db_check.exe` and `verify_id3_sidecars.exe` cleanly in `x64-release`.
- Add unit tests in `tests/test_mm_db_check.cpp` using an in-memory mock `MM5.DB` SQLite schema to verify signed-32-bit `SerialNumber` conversion (including high-bit values like `0xBCBBF905` -> `-1128531707`), dead-link detection, and `POPM` / `TXXX` / `APIC` parsing.
- Run `ctest --preset x64-release --output-on-failure`.
