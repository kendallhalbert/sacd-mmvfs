# Sony DSF v1.01 & ID3v2.3 / MediaMonkey Metadata Reference

Target implementation guide for `sacd-mmvfs` Sprints 1–4.
- **DSF header integers:** Little-Endian (`le32`, `le64`).
- **ID3v2 integers:** Big-Endian (`be32`) for ID3v2.3 frame sizes; 28-bit Big-Endian **synchsafe** for the 10-byte ID3v2 header size (and ID3v2.4 frame sizes).

---

## 1. Sony DSF v1.01 Fixed 92-Byte Header (`0x00 .. 0x5B`)

Every virtual `.dsf` begins with three contiguous chunks totaling exactly **92 bytes (`0x5C`)**, followed by `AudioBytes` of planar 4,096-byte channel blocks, followed by `Id3Bytes` of trailing ID3v2 metadata.

### 1.1 `DSD ` Chunk (`0x00 .. 0x1B` — 28 Bytes, Mutable on Tag Write)
| Offset | Size | Field | Type | Value / Rule |
| :--- | :--- | :--- | :--- | :--- |
| `0x00` | `4` | `chunk_id` | ASCII | `"DSD "` (`44 53 44 20`) |
| `0x04` | `8` | `chunk_size` | `le64` | `28` |
| `0x0C` | `8` | `total_file_size` | `le64` | `92 + AudioBytes + Id3Bytes` |
| `0x14` | `8` | `metadata_offset` | `le64` | `0` if `Id3Bytes == 0`, else `92 + AudioBytes` |

### 1.2 `fmt ` Chunk (`0x1C .. 0x4F` — 52 Bytes, Strictly Immutable)
| Offset | Size | Field | Type | Value / Rule |
| :--- | :--- | :--- | :--- | :--- |
| `0x1C` | `4` | `chunk_id` | ASCII | `"fmt "` (`66 6D 74 20`) |
| `0x20` | `8` | `chunk_size` | `le64` | `52` |
| `0x28` | `4` | `format_version` | `le32` | `1` |
| `0x2C` | `4` | `format_id` | `le32` | `0` (DSD Raw) |
| `0x30` | `4` | `channel_type` | `le32` | `2` (Stereo), `6` (5.0), `7` (5.1) |
| `0x34` | `4` | `channel_num` | `le32` | `2`, `5`, or `6` |
| `0x38` | `4` | `sample_frequency` | `le32` | `2822400` (DSD64) |
| `0x3C` | `4` | `bits_per_sample` | `le32` | `1` (LSB-first; mandatory for MediaMonkey `f_dsd.dll`) |
| `0x40` | `8` | `sample_count` | `le64` | `sacd_frames * 37632` (per channel) |
| `0x48` | `4` | `block_size_per_channel` | `le32` | `4096` |
| `0x4C` | `4` | `reserved` | `le32` | `0` |

### 1.3 `data` Chunk Header (`0x50 .. 0x5B` — 12 Bytes, Strictly Immutable)
| Offset | Size | Field | Type | Value / Rule |
| :--- | :--- | :--- | :--- | :--- |
| `0x50` | `4` | `chunk_id` | ASCII | `"data"` (`64 61 74 61`) |
| `0x54` | `8` | `chunk_size` | `le64` | `12 + AudioBytes` |

---

## 2. ID3v2.3 Synthesis Rules (`src/catalog/id3_synthesizer`)

Synthesize **ID3v2.3.0** (`0x03 0x00`) because Windows shell handlers and MediaMonkey's `f_dsd.dll` default to ID3v2.3.

### 2.1 10-Byte Tag Header
| Offset | Size | Field | Value |
| :--- | :--- | :--- | :--- |
| `0x00` | `3` | `id` | `"ID3"` (`49 44 33`) |
| `0x03` | `1` | `version_major` | `0x03` |
| `0x04` | `1` | `version_revision` | `0x00` |
| `0x05` | `1` | `flags` | `0x00` |
| `0x06` | `4` | `tag_size` | **28-bit synchsafe** total byte length of all frames (excludes the 10-byte header) |

```cpp
inline void EncodeSynchsafe32(uint32_t value, uint8_t out[4]) {
    out[0] = static_cast<uint8_t>((value >> 21) & 0x7F);
    out[1] = static_cast<uint8_t>((value >> 14) & 0x7F);
    out[2] = static_cast<uint8_t>((value >>  7) & 0x7F);
    out[3] = static_cast<uint8_t>( value        & 0x7F);
}

inline bool DecodeSynchsafe32(const uint8_t in[4], uint32_t& out) {
    if ((in[0] | in[1] | in[2] | in[3]) & 0x80) return false;
    out = (uint32_t(in[0]) << 21) | (uint32_t(in[1]) << 14) |
          (uint32_t(in[2]) <<  7) |  uint32_t(in[3]);
    return true;
}
```

### 2.2 10-Byte Frame Header (ID3v2.3)
> **Critical ID3v2.3 vs ID3v2.4 Trap:** In **ID3v2.3**, `frame_size` is a **standard big-endian `uint32_t` (`be32`)**, NOT synchsafe. In **ID3v2.4**, `frame_size` IS synchsafe. Never confuse the two when synthesizing (v2.3) or parsing/verifying (v2.3 and v2.4).

| Offset | Size | Field | Value |
| :--- | :--- | :--- | :--- |
| `0x00` | `4` | `frame_id` | 4 ASCII uppercase/digit chars (e.g., `"TIT2"`) |
| `0x04` | `4` | `frame_size` | `be32` payload byte count (excludes this 10-byte header) |
| `0x08` | `2` | `flags` | `0x00 0x00` |

### 2.3 Text Frame Encoding (ID3v2.3)
* Do **not** use encoding `0x03` (UTF-8)—that is ID3v2.4-only and breaks strict ID3v2.3 readers.
* Always encode synthesized text frames (`TIT2`, `TPE1`, `TPE2`, `TALB`, `TRCK`, `TPOS`, `TYER`, `TCOM`, `TSRC`, `TPUB`) with encoding byte `0x01` (**UTF-16LE with BOM**):
  * Payload = `[0x01] [0xFF 0xFE] [UTF-16LE code units]`.
  * Emit no trailing null bytes on standard `T*` frames (required only between description and value in `TXXX`/`COMM`).
* **Hybrid disc disambiguation:** When `config.area_mode == Both` and the track is Multichannel, synthesize `TALB` as `<album_title> + " " + config.mch_album_suffix` (e.g., `"The Dark Side of the Moon [5.1]"`).

---

## 3. MediaMonkey-Specific ID3v2 Frames (Pass-Through & Verification)

Because `SidecarStore` saves raw ID3v2 bytes verbatim, MediaMonkey frames round-trip with zero loss. Sprint 4's `verify_id3_sidecars.exe` must recognize these layouts:

| Frame ID | Purpose in MediaMonkey | Payload Binary Structure |
| :--- | :--- | :--- |
| **`TXXX`** | ReplayGain (`REPLAYGAIN_TRACK_GAIN`, `REPLAYGAIN_ALBUM_GAIN`, `REPLAYGAIN_TRACK_PEAK`, `REPLAYGAIN_ALBUM_PEAK` — match description case-insensitively) | `[enc (1 B)] [desc] [term] [value]` (`term` = `0x00` if `enc==0x00/0x03`, `0x00 0x00` if `enc==0x01/0x02`) |
| **`POPM`** | Star ratings (0.5–5.0 stars) & play counter | `[email (Latin-1, 0x00-terminated; MM writes "no@email\0")] [rating (1 B)] [optional counter (4+ B be)]` |
| **`APIC`** | Embedded cover art | `[enc (1 B)] [mime (Latin-1, 0x00-terminated, e.g., "image/jpeg\0")] [pic_type (1 B; 0x03 = Front Cover)] [desc (encoded, null-terminated)] [image bytes]` |
| **`COMM`** | Comments & MediaMonkey extended fields (`SONGS-DB_CUSTOM1..5`, `SONGS-DB_MOOD`, `SONGS-DB_OCCASION`, `SONGS-DB_TEMPO`, `SONGS-DB_QUALITY`) | `[enc (1 B)] [lang (3 ASCII B, e.g., "eng" or "XXX")] [short_desc (encoded, null-terminated)] [text]` |

### MediaMonkey `POPM` Rating Byte Table (Reference for `verify_id3_sidecars.exe`)
| Rating | MM5.DB `Songs.Rating` | ID3 `POPM` Byte |
| :--- | :--- | :--- |
| Unrated | `-1` | *(absent)* |
| Bomb (0★) | `0` | `0` |
| 0.5★ | `10` | `13` |
| 1.0★ | `20` | `1` |
| 1.5★ | `30` | `54` |
| 2.0★ | `40` | `64` |
| 2.5★ | `50` | `118` |
| 3.0★ | `60` | `128` |
| 3.5★ | `70` | `186` |
| 4.0★ | `80` | `196` |
| 4.5★ | `90` | `242` |
| 5.0★ | `100` | `255` |

---

## 4. Tag-Write Shadow Commit Validation Rules (`src/vfs/tag_write_session`)

When `Flush` or `Cleanup` runs on a dirty virtual `.dsf` handle, validate in this exact order before committing `staged_id3`:

1. **DSF Header Shadow Consistency (28-byte scratch buffer):**
   * Bytes `0x00..0x0B` must remain `"DSD "` + `le64(28)`.
   * `le64(shadow + 0x0C)` (`total_file_size`) must equal `92 + AudioBytes + staged_id3.size()`.
   * `le64(shadow + 0x14)` (`metadata_offset`) must equal `0` if `staged_id3.empty()`, else `92 + AudioBytes`.
2. **ID3 Payload Integrity (when `staged_id3` is non-empty):**
   * Accept both **ID3v2.3** (`major == 3`) and **ID3v2.4** (`major == 4`) so external taggers (Mp3tag, foobar2000) also work cleanly.
   * Require `staged_id3.size() >= 10`, bytes `0..2 == "ID3"`, `major` in `{3, 4}`, `revision == 0`, and valid synchsafe `tag_size` at bytes `6..9`.
   * Compute `declared_total = 10 + tag_size + ((major == 4 && (flags & 0x10)) ? 10 : 0)`.
   * Reject truncated writes (`staged_id3.size() < declared_total`).
   * If `staged_id3.size() > declared_total`, allow **only** if all trailing bytes `[declared_total .. end)` are `0x00` padding; otherwise reject.
3. **Explicit Tag Removal (0-Byte Sidecar Distinction):**
   * **Sidecar file absent on disk** → serve synthesized Scarlet Book `default_id3_blob`.
   * **Sidecar file exists with `0` bytes** → user explicitly stripped all tags; serve empty ID3 (`Id3Bytes = 0`, `metadata_offset = 0`), do **not** fall back to `default_id3_blob`.
4. **Multichannel track 1 text repair.** When the catalog text-parser revision changes, delete a 0-byte `mch_track01.id3` so the synthesized tag is served. If that sidecar is a plain ID3v2.3 or v2.4 tag, copy synthesized text frames (`TIT2`, `TPE1`, `TALB`, and the other synthesized `T*` frames) into it only where the same frame is missing or empty. Leave a text frame that already has characters, and leave `POPM`, `TXXX`, `COMM`, and `APIC`, as stored. A track with no sidecar gets a new last-write time on that pass so MediaMonkey's rescan rereads the tag. The revision is stored only after the visible ISOs were parsed.

---

## 5. Virtual Folders and Folder Art

The album directory is the ISO path relative to its `iso_roots` entry, with `.iso` removed. Directories on the share are kept. `\\nas\music\sacd\Miles Davis\Kind of Blue.iso` is `S:\Miles Davis\Kind of Blue\...`. The disc title is written to `TALB` and is not used as the folder name.

When `area_mode` is `Both`, stereo tracks are under `Stereo` and multichannel tracks under `Multichannel`. In any other mode the tracks sit directly in the album folder.

`folder.jpg`, `folder.jpeg`, `folder.png`, and `folder.webp` saved beside the tracks are stored at `data_dir\sidecars\<prefix>\artwork\2ch\` or `artwork\mch\`. `<prefix>` is the first 16 hex characters of SHA-256 over the UTF-8 absolute ISO path. After a restart the same virtual folder lists those files, and opening one reads the sidecar bytes.
