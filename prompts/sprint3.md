# Sprint 3 — WinFsp Service, Tag-Write State Machine & Notification Bridge

Implement Sprint 3 (`src/vfs/` and `src/service/`): the 64-bit WinFsp Native C API filesystem host, in-place DSF tag-write shadow state machine, backing folder watcher, and Windows Service executable (`sacd-mmvfs.exe`).

Use `@docs/dsf_id3_spec.md` Sections 1 and 4 for DSF header shadow validation and ID3v2.3/v2.4 commit rules.

### Technical Requirements
1. **WinFsp Volume & Host (`src/vfs/winfsp_host.hpp/.cpp`):**
   - Configure `FSP_FSCTL_VOLUME_PARAMS` with:
     - `SectorSize = 4096`, `SectorsPerAllocationUnit = 1`
     - `VolumeCreationTime = config.volume_creation_time`
     - `VolumeSerialNumber = config.volume_serial` (fixed non-zero `UINT32`)
     - `FileInfoTimeout = 1000`, `CaseSensitiveSearch = 0`, `CasePreservedNames = 1`, `UnicodeOnDisk = 1`, `PersistentAcls = 0`
     - `PostCleanupWhenModifiedOnly = 1`, `FlushAndPurgeOnCleanup = 1`, `UmFileContextIsUserContext2 = 1`
   - Support mounting to either a drive letter (`S:`) or an empty NTFS directory (`C:\Music\SACD`).
   - Virtual directory layout:
     - `area_mode == Both`: `\<Album>\Stereo\01 - Title.dsf` and `\<Album>\Multichannel\01 - Title.dsf`
     - Single-area mode: `\<Album>\01 - Title.dsf`
   - Per-handle `FileContext`: owns its own `VirtualDsfStream` (so FFmpeg DST decoders are never shared across concurrent handles) plus tag-write staging state.

2. **In-Place Tag-Write Shadow State Machine (`src/vfs/tag_write_session.hpp/.cpp`):**
   - On `Write(Offset, Buffer, Length)` to a virtual `.dsf`:
     - `Offset 0..27`: copy into 28-byte header shadow buffer (initialized from current DSF header on first write).
     - `Offset 28..91`: allow only if incoming bytes match the immutable `fmt ` / `data` header bytes identically; otherwise return `STATUS_ACCESS_DENIED`.
     - `Offset 92..92+AudioBytes-1`: return `STATUS_ACCESS_DENIED` (audio payload is strictly immutable).
     - `Offset >= 92+AudioBytes`: stage into `std::vector<uint8_t> staged_id3` (initialized from current active ID3v2 on first write), growing as needed.
   - On `SetFileSize(NewSize)`:
     - If `NewSize < 92 + AudioBytes`, return `STATUS_ACCESS_DENIED`.
     - Otherwise resize `staged_id3` to `NewSize - (92 + AudioBytes)` and mark dirty.
   - On `Flush` / `Cleanup` when dirty, enforce every check in `@docs/dsf_id3_spec.md` Section 4:
     - Verify header shadow `DSD ` magic, `chunk_size == 28`, `total_file_size == 92 + AudioBytes + staged_id3.size()`, and `metadata_offset == (staged_id3.empty() ? 0 : 92 + AudioBytes)`.
     - If `staged_id3` is non-empty, accept both ID3v2.3 and ID3v2.4 headers, validate synchsafe size, reject truncated payloads, and allow trailing `0x00` padding only.
     - If `staged_id3` is empty, atomically write a 0-byte `.id3` sidecar so cleared tags stay empty instead of reverting to synthesized defaults.
     - Commit via `SidecarStore`, update `CatalogStore` (`has_sidecar = 1`, `sidecar_size`, `sidecar_mtime_ft`), update cached node metadata, and emit `FspFileSystemNotify` (`FILE_ACTION_MODIFIED`).
   - On `SetBasicInfo`: if `LastWriteTime` is explicitly set on a dirty handle and `config.honor_mm_timestamp_reset` is true, apply that timestamp to the `.id3` sidecar file and catalog record.

3. **Mutation Guards & Sidecar Artwork Pass-Through:**
   - Virtual `.dsf` and virtual album folders: `Create`, `CanDelete`, `Rename` return `STATUS_ACCESS_DENIED`.
   - Whitelisted image filenames (`.jpg`, `.jpeg`, `.png`, `.webp`) inside virtual album folders: pass through `Create`, `Open`, `Read`, `Write`, `SetFileSize`, `CanDelete`, `Rename`, and `ReadDirectory` listing to the corresponding sidecar artwork folder.

4. **Backing Watcher & WinFsp Notifications (`src/vfs/iso_watcher.hpp/.cpp`):**
   - Watch local `iso_roots` using `ReadDirectoryChangesW` (debounced 1,500 ms so partially copied `.iso` files finish writing before parsing).
   - Watch UNC `iso_roots` using a configurable polling timer (`config.smb_poll_interval_sec`).
   - Translate added/removed ISOs into `FspFileSystemNotifyBegin` / `FspFileSystemNotify` / `FspFileSystemNotifyEnd` calls.

5. **Windows Service Host (`src/service/main.cpp`):**
   - Use `FspServiceRun` so `sacd-mmvfs.exe` runs both as a Windows Service under SCM and interactively via `--console --config <path>` for debugging and integration tests.
   - Implement structured rotating file logging under `data_dir\logs\sacd-mmvfs.log`.
   - Load cached tree from `catalog.db` and mount immediately; trigger async background `SyncIsoRoots()` after mount.

6. **Automated Tests:**
   - `tests/test_tag_write_sm.cpp`: Unit tests for the tag-write state machine (valid ID3v2.3 & ID3v2.4 tail grow/shrink, header-first vs. tail-first write order, explicit 0-byte tag stripping, immutable audio rejection, no-op `0..91` rewrite acceptance, truncated/corrupt ID3 rejection, trailing zero-padding acceptance, timestamp preservation).
   - `tests/integration/verify_vfs.ps1`: Integration script that launches `sacd-mmvfs.exe --console` against a temp test directory, verifies `Get-CimInstance Win32_LogicalDisk` returns the exact configured hex `VolumeSerialNumber` across two consecutive restarts, confirms `Remove-Item` and `Rename-Item` on a virtual `.dsf` fail with access denied, confirms writing `folder.jpg` succeeds and persists in sidecars, and confirms dropping a new `.iso` triggers a `FileSystemWatcher` created event on the mount.

### Verification Gate
- Build `x64-release` cleanly.
- Pass all Catch2 unit tests (`ctest`).
- Provide the exact command to run `tests/integration/verify_vfs.ps1` in an elevated PowerShell window.
