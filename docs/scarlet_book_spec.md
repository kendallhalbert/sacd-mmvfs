# Scarlet Book (SACD ISO) Binary Format Reference

Target implementation guide for `sacd-mmvfs` Sprint 1 (`src/core/`). All multi-byte integers in Scarlet Book structures are **Big-Endian** (`be16`, `be32`). All multi-byte integers in Sony DSF output headers are **Little-Endian** (`le16`, `le32`, `le64`).

> **MSVC Safety Rule:** Do **not** map C/C++ bitfields onto packed wire structs. Decode every flag byte and 16-bit packet word using explicit shifts and masks on big-endian values as shown below.

---

## 1. Disc Geometry & Sector Auto-Detection

| Constant | Value | Notes |
| :--- | :--- | :--- |
| `SACD_LSN_SIZE` | `2048` bytes | Standard logical sector (`sacd_extract` default ISO). |
| `SACD_PSN_SIZE` | `2064` bytes | Raw physical sector: `12`-byte header + `2048`-byte payload + `4`-byte EDC. |
| `START_OF_MASTER_TOC` | LSN `510` | Master TOC sector. |
| `MASTER_TOC_LEN` | `10` sectors | LSN `510` (`SACDMTOC`), LSN `511..518` (up to 8 `SACDText`), LSN `519` (`SACD_Man`). |
| `SACD_SAMPLE_RATE` | `2,822,400` Hz | 64 × 44,100 Hz (DSD64). |
| `SACD_FRAME_RATE` | `75` fps | 1 SACD frame = `37,632` DSD samples/ch = `4,704` bytes/ch. |

### Sector Size Detection
1. Read 8 bytes at file offset `510 * 2048`. If equal to `"SACDMTOC"`, use `sector_size = 2048`, `sector_offset = 0`.
2. Else read 8 bytes at file offset `510 * 2064 + 12`. If equal to `"SACDMTOC"`, use `sector_size = 2064`, `sector_offset = 12`.
3. Otherwise reject as non-SACD image.
4. For any logical sector `lsn`, the 2,048-byte logical payload starts at file offset `uint64_t(lsn) * sector_size + sector_offset`.

---

## 2. Shared Primitives

| Type | Size | Layout |
| :--- | :--- | :--- |
| `version_t` | `2` B | `uint8_t major; uint8_t minor;` (e.g., `0x01, 0x14` = v1.20) |
| `genre_table_t` | `4` B | `uint8_t category; uint16_t reserved; uint8_t genre;` |
| `locale_table_t` | `4` B | `char language_code[2]; uint8_t character_set; uint8_t reserved;` |
| `isrc_t` | `12` B | `char country[2]; char owner[3]; char year[2]; char designation[5];` |
| `sacd_time_t` | `3` B | `uint8_t minutes; uint8_t seconds; uint8_t frames;` (0..74) |

### Character Set Codes (`locale_table_t.character_set`)
All Scarlet Book strings are single-byte `0x00`-terminated (no UTF-16). Convert to UTF-8 via `MultiByteToWideChar` + `WideCharToMultiByte`:

| Code | Encoding | Windows Code Page |
| :--- | :--- | :--- |
| `0` | Default / Unknown | `CP_ACP` or `28591` (ISO-8859-1) |
| `1` | ISO 646 (ASCII) | `20127` |
| `2` | ISO 8859-1 (Latin-1) | `28591` |
| `3` | Shift-JIS (`MusicShiftJIS`) | `932` |
| `4` | KSC 5601-1987 (Korean) | `949` |
| `5` | GB 2312-80 (Simplified Chinese) | `936` |
| `6` | Big5 (Traditional Chinese) | `950` |
| `7` | ISO 8859-1 | `28591` |

---

## 3. Master TOC (`SACDMTOC` — LSN 510)

| Offset | Size | Field | Type / Decoding |
| :--- | :--- | :--- | :--- |
| `0x000` | `8` | `id` | `"SACDMTOC"` |
| `0x008` | `2` | `version` | `version_t` |
| `0x00A` | `6` | `reserved01` | — |
| `0x010` | `2` | `album_set_size` | `be16` (total discs in set) |
| `0x012` | `2` | `album_sequence_number` | `be16` (1-based disc number) |
| `0x014` | `4` | `reserved02` | — |
| `0x018` | `16` | `album_catalog_number` | ASCII (`0x00` if empty, else space-padded) |
| `0x028` | `16` | `album_genre[4]` | `4 × genre_table_t` |
| `0x038` | `8` | `reserved03` | — |
| `0x040` | `4` | `area_1_toc_1_start` | `be32` LSN (`0` if Area 1 absent; typically 2CH) |
| `0x044` | `4` | `area_1_toc_2_start` | `be32` LSN (backup Area 1 TOC) |
| `0x048` | `4` | `area_2_toc_1_start` | `be32` LSN (`0` if Area 2 absent; typically MCH) |
| `0x04C` | `4` | `area_2_toc_2_start` | `be32` LSN (backup Area 2 TOC) |
| `0x050` | `1` | `disc_flags` | `disc_type_hybrid = (b >> 7) & 0x01` |
| `0x051` | `3` | `reserved04` | — |
| `0x054` | `2` | `area_1_toc_size` | `be16` (sectors) |
| `0x056` | `2` | `area_2_toc_size` | `be16` (sectors) |
| `0x058` | `16` | `disc_catalog_number` | ASCII (`0x00` if empty, else space-padded) |
| `0x068` | `16` | `disc_genre[4]` | `4 × genre_table_t` |
| `0x078` | `2` | `disc_date_year` | `be16` |
| `0x07A` | `1` | `disc_date_month` | `uint8_t` |
| `0x07B` | `1` | `disc_date_day` | `uint8_t` |
| `0x07C` | `4` | `reserved05` | — |
| `0x080` | `1` | `text_area_count` | `uint8_t` (`0..8`) |
| `0x081` | `7` | `reserved06` | — |
| `0x088` | `32` | `locales[8]` | `8 × locale_table_t` |

---

## 4. Master Text (`SACDText` — LSN `511 + i`, `0 <= i < text_area_count`)

Select channel `i` matching `"en"` if present, otherwise channel `0`. All `*_position` fields are `be16` byte offsets from byte `0` of that `SACDText` sector (`0` = absent).

| Offset | Size | Field |
| :--- | :--- | :--- |
| `0x000` | `8` | `id` (`"SACDText"`) |
| `0x008` | `8` | `reserved` |
| `0x010` | `2` | `album_title_position` |
| `0x012` | `2` | `album_artist_position` |
| `0x014` | `2` | `album_publisher_position` |
| `0x016` | `2` | `album_copyright_position` |
| `0x018` | `2` | `album_title_phonetic_position` |
| `0x01A` | `2` | `album_artist_phonetic_position` |
| `0x01C` | `2` | `album_publisher_phonetic_position` |
| `0x01E` | `2` | `album_copyright_phonetic_position` |
| `0x020` | `2` | `disc_title_position` |
| `0x022` | `2` | `disc_artist_position` |
| `0x024` | `2` | `disc_publisher_position` |
| `0x026` | `2` | `disc_copyright_position` |
| `0x028` | `2` | `disc_title_phonetic_position` |
| `0x02A` | `2` | `disc_artist_phonetic_position` |
| `0x02C` | `2` | `disc_publisher_phonetic_position` |
| `0x02E` | `2` | `disc_copyright_phonetic_position` |
| `0x030..0x7FF` | `2000` | Null-terminated string pool (`locales[i].character_set`) |

---

## 5. Area TOC (`TWOCHTOC` / `MULCHTOC` — Sector 0 of Area TOC)

Read `area_X_toc_size` contiguous sectors starting at `area_X_toc_1_start` (fall back to `area_X_toc_2_start` if signature fails).

| Offset | Size | Field | Type / Decoding |
| :--- | :--- | :--- | :--- |
| `0x000` | `8` | `id` | `"TWOCHTOC"` (2CH) or `"MULCHTOC"` (MCH) |
| `0x008` | `2` | `version` | `version_t` |
| `0x00A` | `2` | `size` | `be16` (total Area TOC length in sectors) |
| `0x00C` | `4` | `reserved01` | — |
| `0x010` | `4` | `max_byte_rate` | `be32` |
| `0x014` | `1` | `sample_frequency` | `0x04` = 2,822,400 Hz |
| `0x015` | `1` | `format_byte` | `frame_format = b & 0x0F` (`0`=DST, `2`=DSD 3-in-14, `3`=DSD 3-in-16) |
| `0x016` | `10` | `reserved03` | — |
| `0x020` | `1` | `channel_count` | `uint8_t` (`2`, `5`, `6`) |
| `0x021` | `1` | `speaker_byte` | `loudspeaker_config = (b >> 3) & 0x1F`; `extra_settings = b & 0x07` |
| `0x022` | `1` | `max_available_channels` | `uint8_t` |
| `0x023` | `1` | `area_mute_flags` | `uint8_t` |
| `0x024` | `12` | `reserved04` | — |
| `0x030` | `1` | `attr_byte` | `track_attribute = b & 0x0F` |
| `0x031` | `15` | `reserved06` | — |
| `0x040` | `3` | `total_playtime` | `sacd_time_t` (`minutes`, `seconds`, `frames`) |
| `0x043` | `1` | `reserved07` | — |
| `0x044` | `1` | `track_offset` | `uint8_t` |
| `0x045` | `1` | `track_count` | `uint8_t` (`1..255`) |
| `0x046` | `2` | `reserved08` | — |
| `0x048` | `4` | `track_start` | `be32` LSN (start of area audio data) |
| `0x04C` | `4` | `track_end` | `be32` LSN (end of area audio data) |
| `0x050` | `1` | `text_area_count` | `uint8_t` |
| `0x051` | `7` | `reserved09` | — |
| `0x058` | `40` | `languages[10]` | `10 × locale_table_t` |
| `0x080` | `2` | `track_text_offset` | `be16` (sector offset relative to Area TOC start; `0` if none) |
| `0x082` | `2` | `index_list_offset` | `be16` (sector offset) |
| `0x084` | `2` | `access_list_offset` | `be16` (sector offset; `0` if none) |
| `0x086` | `10` | `reserved10` | — |
| `0x090` | `2` | `area_description_offset` | `be16` (byte offset in this sector) |
| `0x092` | `2` | `copyright_offset` | `be16` |
| `0x094` | `2` | `area_description_phonetic_offset` | `be16` |
| `0x096` | `2` | `copyright_phonetic_offset` | `be16` |

### Channel Count to Sony DSF `fmt ` Mapping
Standard SACD channel order matches DSF 1:1 (no channel permutation required):
* `channel_count == 2` → DSF `channel_type = 2` (`L, R`)
* `channel_count == 5` → DSF `channel_type = 6` (`L, R, C, Ls, Rs`)
* `channel_count == 6` → DSF `channel_type = 7` (`L, R, C, LFE, Ls, Rs`)

---

## 6. Area TOC Sub-Tables (Sectors `1 .. area_toc.size - 1`)

**Never hardcode sector indices.** Walk sectors `1 .. size - 1` of the Area TOC buffer and dispatch by the 8-byte ASCII signature at offset `0x000` of each sector:

### 6.1 Track Sector Offsets (`SACDTRL1` — 1 sector / 2,048 B)
| Offset | Size | Field |
| :--- | :--- | :--- |
| `0x000` | `8` | `id` (`"SACDTRL1"`) |
| `0x008` | `1020` | `uint32_t track_start_lsn[255]` (`be32`, absolute LSN) |
| `0x404` | `1020` | `uint32_t track_length_lsn[255]` (`be32`, sector count) |

### 6.2 Track Times (`SACDTRL2` — 1 sector / 2,048 B)
| Offset | Size | Field |
| :--- | :--- | :--- |
| `0x000` | `8` | `id` (`"SACDTRL2"`) |
| `0x008` | `1020` | `start[255]`: `{ uint8_t min, sec, frm, extra_use; }` (`4` B each) |
| `0x404` | `1020` | `duration[255]`: `{ uint8_t min, sec, frm, track_flags; }` (`4` B each) |

Compute frame count for track `t`:
```cpp
uint32_t track_frames = (duration[t].min * 60u + duration[t].sec) * 75u + duration[t].frm;
uint32_t start_frame  = (start[t].min * 60u + start[t].sec) * 75u + start[t].frm;
```

### 6.3 ISRC & Genre List (`SACD_IGL` — 2 sectors / 4,096 B)
| Offset | Size | Field |
| :--- | :--- | :--- |
| `0x000` | `8` | `id` (`"SACD_IGL"`) |
| `0x008` | `3060` | `isrc_t isrc[255]` (`12` B each; all spaces/`0x00` if absent) |
| `0xBFC` | `4` | `reserved` |
| `0xC00` | `1020` | `genre_table_t track_genre[255]` (`4` B each) |

### 6.4 Track Text (`SACDTTxt`)

One area TOC normally contains a single `SACDTTxt` block. Its pointer table is channel-major, then track, and the text body begins at byte 4096. Pointer words live before that boundary. A zero pointer means that channel has no text for the track; later tracks are not shifted into the hole. The first real item is at byte 4096.

| Offset | Size | Field |
| :--- | :--- | :--- |
| `0x000` | `8` | `id` (`"SACDTTxt"`) |
| `0x008` | `2 × channels × track_count` | `uint16_t text_position[channel][track]` (`be16`, byte offset from `"SACDTTxt"`, `0` if none). Index is `channel * track_count + track`. Words at offset `>= 4096` are not pointers. |

`channels` is the number of locales in the area TOC. Prefer the first locale whose code is `en`. When that pointer is `0`, use the first non-zero pointer in channel order. Decode with that channel's `character_set`.

An area that repeats the `SACDTTxt` signature once per language is the older per-sector form. Each sector has one pointer per track at byte `8 + track * 2`. Prefer the English sector, otherwise the first sector, and decode with that locale's `character_set`.

At each non-zero pointer the entry is a 4-byte header followed by items. Byte 0 is the item count; bytes 1–3 are skipped. Each item is `type`, a `0x20` pad, then a null-terminated string. Extra `0x00` bytes after the string are skipped.

| `track_type` | Meaning | Phonetic Variant |
| :--- | :--- | :--- |
| `0x01` | Title | `0x81` |
| `0x02` | Performer | `0x82` |
| `0x03` | Songwriter | `0x83` |
| `0x04` | Composer | `0x84` |
| `0x05` | Arranger | `0x85` |
| `0x06` | Message | `0x86` |
| `0x07` | Extra Message | `0x87` |

---

## 7. Audio Sector & DST Frame Packet Framing

Every audio sector (`2,048` bytes) begins with a 1-byte header, followed by `packet_info_count` 2-byte packet descriptors, followed by the frame table, followed immediately by the concatenated packet payloads. The frame table is present whenever `frame_info_count != 0`. Each entry is 4 bytes when `dst_encoded == 1` and 3 bytes (minutes, seconds, frames) when `dst_encoded == 0`.

```text
+---------------+---------------------------+---------------------------+-----------------------+
| Header (1 B)  | PacketInfo[0..P-1] (2*P B)| FrameInfo[0..F-1]         | Packet Payloads ...   |
|               |                           | 4*F bytes if DST, else 3*F| (P sequential slices) |
+---------------+---------------------------+---------------------------+-----------------------+
```

### 7.1 `audio_sector_header_t` (Offset `0x000`, 1 byte `h`)
```cpp
uint8_t packet_info_count = (h >> 5) & 0x07; // bits 7..5 (0..7)
uint8_t frame_info_count  = (h >> 2) & 0x07; // bits 4..2 (0..7)
// bit 1 reserved
bool    dst_encoded       = (h & 0x01) != 0; // bit 0
```

### 7.2 `audio_packet_info_t` (Offset `0x001 + 2*k`, 2 bytes `w = be16(p)`)
```cpp
bool     frame_start   = ((w >> 15) & 0x01) != 0; // bit 15: starts a new audio frame
// bit 14 reserved
uint8_t  data_type     = (w >> 11) & 0x07;        // bits 13..11
uint16_t packet_length = w & 0x07FF;              // bits 10..0 (bytes)
```

| `data_type` | Constant | Action |
| :--- | :--- | :--- |
| `2` | `DATA_TYPE_AUDIO` | Audio payload (raw interleaved DSD if `dst_encoded == 0`; DST bitstream chunk if `dst_encoded == 1`). |
| `3` | `DATA_TYPE_SUPPLEMENTARY` | Advance cursor by `packet_length` bytes; ignore. |
| `7` | `DATA_TYPE_PADDING` | Advance cursor by `packet_length` bytes; ignore. |

### 7.3 `audio_frame_info_t`

Uncompressed (`dst_encoded == 0`, 3 bytes): `minutes`, `seconds`, `frames` (0..74). There is no flags byte.

DST (`dst_encoded == 1`, 4 bytes):
| Offset | Size | Field / Decoding |
| :--- | :--- | :--- |
| `+0` | `1` | `uint8_t minutes` |
| `+1` | `1` | `uint8_t seconds` |
| `+2` | `1` | `uint8_t frames` (0..74) |
| `+3` | `1` | `flags`: `channel_bit_1 = (b >> 7) & 1`; `sector_count = (b >> 2) & 0x1F`; `channel_bit_2 = (b >> 1) & 1`; `channel_bit_3 = b & 1` |

Frame timestamp index: `frame_index = (minutes * 60u + seconds) * 75u + frames`.

---

## 8. Reassembling Frames & Mapping to Sony DSF

### 8.1 Uncompressed DSD (`dst_encoded == 0`)
* Walk sectors starting at `track_start_lsn[t]`, taking only `DATA_TYPE_AUDIO` packets. Skip the 3-byte timecode table before the payloads.
* A track begins at the `frame_start` packet whose timecode equals the track's `start_frame`. Audio packets before that packet belong to the previous frame and are not part of this track. When the start sector has no timecode table, the track begins at the first audio packet.
* Raw audio bytes are **byte-interleaved across channels** (`Ch0[0], Ch1[0], ..., Ch(C-1)[0], Ch0[1], ...`), **MSB-first**.
* Each SACD frame is exactly `4,704 × C` bytes (`9,408` bytes stereo, `28,224` bytes 6-channel).
* **Fast direct-seek note:** For `FRAME_FORMAT_DSD_3_IN_14` (2CH, 3 frames / 14 sectors) and `FRAME_FORMAT_DSD_3_IN_16`, verify sector packet sizes at open time (standard `3-in-14` carries `2,016` audio bytes/sector with a leading padding packet). Bytes before the track's first frame in that sector are a lead. A seek skips the lead, then jumps `floor(remaining / audio_bytes_per_sector)` sectors ahead.

### 8.2 DST-Compressed (`dst_encoded == 1`)
1. **Frame assembly across sectors:** Maintain a per-handle DST packet accumulator buffer. While iterating `packet[0..packet_info_count-1]` in a sector:
   * Ignore non-`DATA_TYPE_AUDIO` packets.
   * When `packet[k].frame_start == 1`:
     * If the accumulator is non-empty, it now holds one complete DST frame—emit/decode it and clear the accumulator.
     * Tag the new accumulator with the next `audio_frame_info_t` entry from the current sector.
   * Append `packet[k].packet_length` payload bytes to the accumulator.
   * Continue across subsequent sectors until the next `frame_start == 1` (a single DST frame frequently spans multiple sectors; `frame_info.sector_count` gives the sector span for fast skipping).
2. **Track boundary alignment:** Because a DST frame can straddle `track_start_lsn[t]`, match frames against the track's `SACDTRL2` frame range `[start_frame, start_frame + track_frames)` using each frame's `audio_frame_info_t` timecode.
3. **Seeking:** Build a lightweight per-track (or per-handle) sparse frame-index table `(frame_idx -> start_lsn)` on demand or via `sector_count` stepping so random seeks jump straight to the target frame's starting LSN without decoding intermediate frames.
4. **FFmpeg `AV_CODEC_ID_DST` output format:**
   * Pass each complete reassembled DST frame as one `AVPacket` to a **per-handle** `AVCodecContext` (`AV_CODEC_ID_DST`, initialized with `ch_layout` set to `channel_count` channels and `sample_rate = 2822400`).
   * FFmpeg outputs `AV_SAMPLE_FMT_U8` (packed/interleaved in `frame->data[0]`, **not** planar): `4,704 × C` bytes per frame, **MSB-first**, byte-interleaved across channels—identical in layout to uncompressed DSD.

### 8.3 Packing SACD Frames into Sony DSF (`bits_per_sample = 1`)
* **Byte-to-block math:**
  ```cpp
  constexpr uint64_t SACD_FRAME_CH_BYTES = 4704;
  constexpr uint64_t DSF_BLOCK_BYTES     = 4096;

  uint64_t total_ch_bytes   = uint64_t(track_frames) * SACD_FRAME_CH_BYTES;
  uint64_t blocks_per_ch    = (total_ch_bytes + DSF_BLOCK_BYTES - 1) / DSF_BLOCK_BYTES;
  uint64_t audio_bytes      = blocks_per_ch * DSF_BLOCK_BYTES * channel_count;
  uint64_t sample_count     = uint64_t(track_frames) * 37632ULL; // 4704 * 8
  ```
* **Block group `g` (`0 <= g < blocks_per_ch`):**
  * Virtual file offset: `92 + g * (4096 * channel_count)`.
  * Layout: `Ch0[4096]`, `Ch1[4096]`, ..., `Ch(C-1)[4096]` (planar per 4,096-byte block).
  * Channel byte range for block `g`: `[g * 4096, min((g + 1) * 4096, total_ch_bytes))`.
  * Required SACD frames: `f_start = (g * 4096) / 4704`, `f_end = (min((g + 1) * 4096, total_ch_bytes) - 1) / 4704` (always 1 or 2 frames).
* **Bit reversal (mandatory):** Reverse bit order of every audio byte via a `constexpr uint8_t kBitRev[256]` lookup table (MSB-first SACD → LSB-first DSF `bits_per_sample = 1`).
* **Final-block padding:** Fill bytes `[total_ch_bytes % 4096 .. 4095]` of each channel's final block with `0x00` (do not emit bit-reversed garbage or `0x69` unless verifying against a `sacd_extract` build that uses `0x69`—confirm exact tail padding byte with `dsf_parity_check.exe` on your first real ISO).
