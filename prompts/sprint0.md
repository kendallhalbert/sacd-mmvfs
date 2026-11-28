# Sprint 0 — Repo Bootstrap, Build System & Shared Contracts

Initialize the `sacd-mmvfs` repository from scratch with a clean CMake + vcpkg C++20 workspace and all shared interface contracts. Refer to `@docs/scarlet_book_spec.md` and `@docs/dsf_id3_spec.md` for all wire constants and domain types.

### Scope & Files to Create
1. Root build files:
   - `vcpkg.json` declaring `sqlite3`, `ffmpeg` (with DST decoding enabled), `nlohmann-json`, and `catch2`.
   - `CMakeLists.txt` and `CMakePresets.json` (`x64-debug`, `x64-release`) using Ninja + MSVC, `/W4` with `/external:W0` for third-party headers, and a `FindWinFsp.cmake` module locating WinFsp SDK headers/libs from `C:\Program Files (x86)\WinFsp\inc` and `lib`.
   - `.gitignore` excluding `build/`, `out/`, `testdata/`, and local `.iso`/`.dsf` artifacts.
2. Directory layout:
   - `docs/` (already holds `scarlet_book_spec.md` and `dsf_id3_spec.md`)
   - `src/core/` (Scarlet Book parser, DSF byte-mapper, DST decoder)
   - `src/catalog/` (SQLite catalog, ID3v2.3 synthesizer, sidecar store)
   - `src/vfs/` (WinFsp callbacks, tag-write state machine, backing watcher)
   - `src/service/` (`sacd-mmvfs.exe` entry point, SCM host, logging)
   - `installer/` (WiX v5 project placeholder for Sprint 5)
   - `tests/` (Catch2 unit tests, integration scripts, qualification tools)
3. Shared config module (`src/core/config.hpp`, `src/core/config.cpp`):
   - Define `ServiceConfig` with schema version `1`, JSON serialization/deserialization, and strict validation:
     - `iso_roots`: `std::vector<std::wstring>` (reject empty list; helper to distinguish local paths, UNC paths, and invalid mapped drive letters)
     - `mount_point`: `std::wstring` (drive letter like `S:` or absolute NTFS folder path)
     - `data_dir`: `std::wstring` (default `%ProgramData%\sacd-mmvfs`)
     - `volume_serial`: `uint32_t` (must be non-zero)
     - `volume_creation_time`: `uint64_t` (Windows FILETIME, must be non-zero)
     - `area_mode`: enum (`StereoOnly`, `MultichannelOnly`, `Both`)
     - `mch_album_suffix`: `std::string` (default `"[5.1]"`; must be non-empty when `area_mode == Both`)
     - `final_block_pad_byte`: `uint8_t` (default `0x00`; allow `0x00` or `0x69` for parity with different `sacd_extract` builds)
     - `honor_mm_timestamp_reset`: `bool` (default `true`)
     - `smb_poll_interval_sec`: `uint32_t` (default `15`)
4. Pure C++20 header interfaces (no implementation yet beyond stubs needed to compile headers):
   - `src/core/sacd_model.hpp` (Disc, Area, Track, Text, ISRC metadata structs aligned with `docs/scarlet_book_spec.md`)
   - `src/core/virtual_dsf_stream.hpp`
   - `src/catalog/catalog_store.hpp`
   - `src/catalog/sidecar_store.hpp`
   - `src/vfs/winfsp_host.hpp`
5. Unit tests in `tests/test_config.cpp` covering valid config round-trip, zero `volume_serial` rejection, empty `mch_album_suffix` rejection when `area_mode == Both`, invalid `final_block_pad_byte` rejection, and schema version mismatch errors.

### Verification Gate
- Configure and build with `cmake --preset x64-release && cmake --build --preset x64-release`.
- Run `ctest --preset x64-release --output-on-failure` and confirm all config tests pass with zero warnings.
