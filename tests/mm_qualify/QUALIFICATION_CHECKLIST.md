# MediaMonkey 2024 qualification

Run these steps against a mounted `sacd-mmvfs` volume. Each checkpoint is pass/fail. `mm_db_check.exe` copies `MM5.DB` (and its `-wal`/`-shm` sidecars, when present) to a temp file and opens only the copy, so MediaMonkey never hits a SQLite lock.

Build the tools first:

```powershell
cmake --build --preset x64-release --target mm_db_check verify_id3_sidecars
```

The binaries are `out\build\x64-release\mm_db_check.exe` and `out\build\x64-release\verify_id3_sidecars.exe`.

Use the volume serial from `config.json`. MediaMonkey stores it as a signed 32-bit integer (`0xBCBBF905` is `-1128531707`). Pass the unsigned value; the checker converts it.

```powershell
$serial = "0xA1B2C3D4"   # config volume_serial
$drive = "S:"
$song = "${drive}\Artist\Album\Stereo\01 - Opening.dsf"
$sidecar = "$env:ProgramData\sacd-mmvfs\sidecars\<prefix>\2ch_track01.id3"
```

The album folder is the ISO path under `iso_roots`, without `.iso`. `\\nas\music\sacd\Artist\Album.iso` is `S:\Artist\Album\...`. Substitute the real path for `$song`. `<prefix>` is the 16-hex path hash under `data_dir\sidecars`.

## 1. Add / Rescan

In MediaMonkey, add or rescan the virtual drive.

```powershell
powershell -ExecutionPolicy Bypass -File tests\mm_qualify\inspect_mmdb.ps1 -Serial $serial -Drive $drive -AreaMode Both -MinDsf 1
```

Pass when the last line is `PASS` and `dsf-count` is the number of virtual `.dsf` tracks. This asserts:

- `Medias.SerialNumber` equals `static_cast<int32_t>(volume_serial)`
- indexed `.dsf` paths are unique
- `DeadLink`, `IsDead`, and `Unavailable` are zero when those columns exist
- with `-AreaMode Both`, albums under `\Stereo\` and `\Multichannel\` do not share a name (`Album` versus `Album [5.1]`)

## 2. Analyze Volume

In MediaMonkey, run Analyze Volume on the virtual album, then wait until it finishes.

```powershell
powershell -ExecutionPolicy Bypass -File tests\mm_qualify\inspect_mmdb.ps1 -Serial $serial -Drive $drive -AreaMode Both -RequireReplayGain -GainSidecar @($song, $sidecar)
```

Pass when `Songs.TrackGain` or `Songs.NormalizeTrack`, and `Songs.AlbumGain` or `Songs.NormalizeAlbum`, are filled and within 0.02 dB of `TXXX:REPLAYGAIN_TRACK_GAIN` and `TXXX:REPLAYGAIN_ALBUM_GAIN` (description match is case-insensitive).

```powershell
.\out\build\x64-release\verify_id3_sidecars.exe --sidecar $sidecar --dsf $song --expect-txxx REPLAYGAIN_TRACK_GAIN "-6.50 dB"
```

Replace the gain text with the value MediaMonkey wrote. Pass when the report lists the `TXXX` frames and the DSF line says `match=yes`: `metadata_offset + sidecar byte length = total_file_size`.

## 3. Edit properties, rating, and embedded art

In MediaMonkey, edit the track title and artist, set a star rating, and embed cover art. Save.

`POPM` rating bytes and `Songs.Rating`:

| Stars | `Songs.Rating` | `POPM` byte |
| --- | ---: | ---: |
| Bomb | 0 | 0 |
| 0.5 | 10 | 13 |
| 1.0 | 20 | 1 |
| 1.5 | 30 | 54 |
| 2.0 | 40 | 64 |
| 2.5 | 50 | 118 |
| 3.0 | 60 | 128 |
| 3.5 | 70 | 186 |
| 4.0 | 80 | 196 |
| 4.5 | 90 | 242 |
| 5.0 | 100 | 255 |

Unrated leaves `Songs.Rating` at `-1` and writes no `POPM` frame. MediaMonkey's email is `no@email`. Extended fields are `COMM` descriptions `SONGS-DB_CUSTOM1` through `SONGS-DB_CUSTOM5`, plus `SONGS-DB_MOOD`, `SONGS-DB_OCCASION`, `SONGS-DB_TEMPO`, and `SONGS-DB_QUALITY`.

```powershell
.\out\build\x64-release\mm_db_check.exe --db "$env:APPDATA\MediaMonkey5\MM5.DB" --serial $serial --drive $drive --area-mode Both `
  --expect-title $song "New Title" --expect-artist $song "New Artist" --expect-rating $song 100 --expect-custom $song Custom1 Hall --expect-apic $song

.\out\build\x64-release\verify_id3_sidecars.exe --sidecar $sidecar --dsf $song `
  --expect-title "New Title" --expect-artist "New Artist" --expect-rating 100 --expect-popm-byte 255 `
  --expect-comm SONGS-DB_CUSTOM1 Hall --expect-apic
```

Pass when both programs print `PASS`. The sidecar tool must show `APIC mime=image/jpeg type=3` (or the MIME MediaMonkey wrote) and `match=yes` for the DSF header.

## 4. Save image to the album folder

In MediaMonkey, use Save image to album folder and write `folder.jpg` next to the `.dsf` (the `Stereo` or `Multichannel` folder when `area_mode` is Both).

Pass when the virtual file opens and its length matches the sidecar at:

`data_dir\sidecars\<prefix>\artwork\2ch\folder.jpg`

or `artwork\mch\` for a multichannel folder. Deleting or renaming the virtual `.dsf` must be refused.

## 5. Delete and Auto-Organize stay refused

In MediaMonkey, try Delete from Computer and Auto-Organize on a virtual `.dsf` and on the album folder.

Pass when both actions fail with access denied and a second `mm_db_check.exe --min-dsf` run still reports the same `dsf-count` and no `dead link` lines.

## 6. Restart the service and MediaMonkey

Stop `sacd-mmvfs`, start it again with the same config, then restart MediaMonkey and rescan.

```powershell
powershell -ExecutionPolicy Bypass -File tests\mm_qualify\inspect_mmdb.ps1 -Serial $serial -Drive $drive -AreaMode Both -MinDsf 1 -ExtraArgs @(
  "--expect-title", $song, "New Title",
  "--expect-artist", $song, "New Artist",
  "--expect-rating", $song, "100",
  "--expect-custom", $song, "Custom1", "Hall",
  "--expect-apic", $song
)
.\out\build\x64-release\verify_id3_sidecars.exe --sidecar $sidecar --dsf $song --expect-title "New Title" --expect-rating 100 --expect-apic
```

Pass when the serial, edited tags, rating, custom field, embedded cover, and DSF `metadata_offset` still match after both restarts.
