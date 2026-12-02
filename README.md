# sacd-mmvfs

A 64-bit Windows service that mounts SACD ISO images as a virtual drive of Sony DSF files. MediaMonkey plays the tracks and saves tags. The ISO files stay read-only.

Version 0.1.0. [Download sacd-mmvfs-setup.exe](https://github.com/kendallhalbert/sacd-mmvfs/releases/latest/download/sacd-mmvfs-setup.exe) for 64-bit Windows. The [0.1.0 release](https://github.com/kendallhalbert/sacd-mmvfs/releases/tag/v0.1.0) includes the WinFsp runtime.

## What you get

The service watches one or more folders of `.iso` files and publishes them through [WinFsp](https://winfsp.dev/). Each album is a folder named from the ISO path. Each track is a `.dsf` file: DSD64 at 2.8224 MHz, 1-bit, in the layout MediaMonkey plays.

- Uncompressed DSD and DST-compressed audio are both served. DST frames are decoded in the service.
- The disc text becomes the track and album tags. Tag edits from MediaMonkey are stored as ID3 sidecars next to the library, not inside the ISO.
- JPEG, PNG, and WebP cover art placed beside an album is visible on the drive.
- The drive keeps a fixed identity, so MediaMonkey still recognizes the library after a restart.
- A local folder or a UNC path can be the source. A mapped drive letter cannot, because the service does not run in an interactive logon session.

The setup publishes the stereo area of each disc. The multichannel area can be added later by editing the configuration.

## Install

Download [sacd-mmvfs-setup.exe](https://github.com/kendallhalbert/sacd-mmvfs/releases/latest/download/sacd-mmvfs-setup.exe) and run it from an elevated session. The setup installs the WinFsp runtime when it is not already present, then installs the `sacd-mmvfs` service.

1. Enter the folders that contain the ISO files, separated by semicolons. For a network share, enter the UNC path (`\\server\share`).
2. When a source is a network path, choose a Windows account or a NAS username and password. The password is not written to the configuration file or the setup log.
3. Choose the drive letter. The default is `S:`. A letter that is already in use is rejected.
4. Finish. The service starts and the drive appears.

The program files are in `C:\Program Files\sacd-mmvfs`. Library data is in `C:\ProgramData\sacd-mmvfs`: the configuration, the catalog, the tag sidecars, and the logs. Uninstall leaves that folder in place unless you check **Delete library data** on the remove page.

To point the drive at a different folder or letter after setup, edit `C:\ProgramData\sacd-mmvfs\config.json` and restart the `sacd-mmvfs` service. Leave `volume_serial` and `volume_creation_time` as the setup wrote them. Replacing either value makes MediaMonkey treat the library as a new drive.

`area_mode` accepts `StereoOnly`, `MultichannelOnly`, or `Both`. `Both` also requires a non-empty `mch_album_suffix` (the setup writes `[5.1]`).

## Build

The source build targets x64 Windows with MSVC, CMake 3.24 or newer, Ninja, and vcpkg in manifest mode. Set `VCPKG_ROOT` if Visual Studio’s bundled vcpkg is not the one you want. WinFsp’s headers are required to compile the service.

```text
cmake --preset x64-release
cmake --build --preset x64-release
ctest --preset x64-release --output-on-failure
```

`x64-debug` is the matching debug preset. The service binary is `out\build\x64-release\sacd-mmvfs.exe`.

Building the setup program also requires the .NET SDK and the official WinFsp MSI. CMake picks up `SACD_WINFSP_MSI`, or the newest `winfsp-*.msi` in the temp directory. The outputs are:

```text
out\build\x64-release\installer\sacd-mmvfs.msi
out\build\x64-release\installer\sacd-mmvfs-setup.exe
```

## Repository layout

| Path | Contents |
| :--- | :--- |
| `src/core` | SACD image parser, DSF writer, DST decoder |
| `src/catalog` | SQLite catalog of albums and tracks |
| `src/vfs` | WinFsp volume |
| `src/service` | Service process |
| `installer` | WiX setup and the custom action that writes the configuration |
| `docs` | Scarlet Book and Sony DSF notes used by the implementation |
| `tests` | Catch2 tests and the `dsf_parity_check` comparison tool |

## License

sacd-mmvfs is released under the [MIT License](LICENSE).

FFmpeg, SQLite, and WinFsp remain under their own licenses. The setup embeds the official WinFsp installer and installs its Core feature only.
