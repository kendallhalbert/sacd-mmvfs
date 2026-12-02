# Sprint 5 — WiX v5 Installer, Burn Bootstrapper & Setup Wizard

Implement Sprint 5 (`installer/`): a production Windows Service installer built with WiX Toolset v5 (`sacd-mmvfs.msi` wrapped in a Burn bootstrapper `sacd-mmvfs-setup.exe`) featuring a 7-page setup wizard, C++ validation custom actions, WinFsp prerequisite chaining, and upgrade-safe MediaMonkey state preservation.

### Technical Requirements
1. **C++ Custom Action DLL (`installer/ca/sacd_mmvfs_ca.cpp`, compiled as x64 DLL):**
   Implement immediate (UI validation) and deferred (privileged commit) custom actions:
   - `ValidateIsoRoots`: parse semicolon-delimited `ISO_ROOTS`; reject mapped network drive letters (`GetDriveTypeW` == `DRIVE_REMOTE` on `<letter>:\`) with a clear message explaining Session 0 visibility and resolving/suggesting the UNC path via `WNetGetConnectionW`; set MSI property `HAS_UNC_SOURCES=1` if any root starts with `\\`.
   - `ValidateServiceCredentials`: support both credential kinds. When `CREDENTIAL_KIND=Windows`, validate `SVC_USER` + `SVC_PASS` via `LogonUserW(..., LOGON32_LOGON_NETWORK, ...)` and impersonate briefly to verify directory read access (`FindFirstFileW`) on every UNC path in `ISO_ROOTS`. When `CREDENTIAL_KIND=Nas`, accept `NAS_USER` + `NAS_PASS` without `LogonUserW` (a NAS login is not a Windows account) and require every ISO root to be a UNC path. Never log `SVC_PASS` or `NAS_PASS`.
   - `ValidateMountPoint`: verify selected drive letter is unused (`GetLogicalDrives`), or if NTFS directory mode, confirm parent volume is NTFS (`GetVolumeInformationW`) and target directory is empty or creatable.
   - `EnsureVolumeIdentity`: on fresh install (when Registry `HKLM\SOFTWARE\sacd-mmvfs\VolumeSerial` is absent), generate a cryptographically random non-zero `UINT32` via `BCryptGenRandom` and current `FILETIME` unless valid 8-char hex was supplied in `VOLUME_SERIAL`. On major upgrade or modify, read and preserve existing `VOLUME_SERIAL` and `VOLUME_CREATED`.
   - `WriteConfigAndAcls` (deferred, elevated): serialize `ServiceConfig` (schema v1, matching `src/core/config.hpp`) to `%ProgramData%\sacd-mmvfs\config.json`. Write `area_mode` as `StereoOnly` so only the stereo area is published; do not mention that key, or `mch_album_suffix`, in the wizard, summary, or installer docs. Never write `SVC_PASS` or `NAS_PASS` into `config.json`. When `CREDENTIAL_KIND=Windows`, grant `SeServiceLogonRight` to `SVC_USER` via `LsaAddAccountRights` and run the service as that account. When `CREDENTIAL_KIND=Nas`, leave the service as LocalSystem and store `NAS_USER` and `NAS_PASS` in an LSA secret. Apply NTFS ACLs (`Modify` on `DATA_DIR`, `Read` on local `ISO_ROOTS`).
   - `VerifyMountReadiness` (deferred, post-service-start): poll `GetVolumeInformationW` on `MOUNT_POINT` for up to 5 seconds and confirm returned serial matches `VOLUME_SERIAL`.

2. **WiX v5 MSI Project (`installer/msi/`):**
   - Map all wizard inputs to secure uppercase public MSI properties (`ISO_ROOTS`, `CREDENTIAL_KIND`, `SVC_USER`, `SVC_PASS` marked `Hidden="yes"`, `NAS_USER`, `NAS_PASS` marked `Hidden="yes"`, `MOUNT_POINT`, `DATA_DIR`, `VOLUME_SERIAL`, `VOLUME_CREATED`, `DELETE_DATA_ON_UNINSTALL` default `0`).
   - Do not expose `area_mode` or `mch_album_suffix`. No wizard control, MSI property, summary line, or installer document may name either key. The written config uses `StereoOnly`.
   - Implement the 7 custom wizard dialogs (Prerequisite status, ISO Sources, Credentials [shown when `HAS_UNC_SOURCES=1` or the user opts in; choose a Windows account or a NAS username and password], Mount Point, MediaMonkey Policy, Cache & Sidecars, Advanced Volume Identity) plus a final summary screen showing the exact path to add in MediaMonkey.
   - Service registration (`ServiceInstall` + `ServiceControl` + `util:ServiceConfig`):
     - Always depend on `WinFsp.Launcher`. Run as LocalSystem unless `CREDENTIAL_KIND=Windows`.
     - Conditionally add `LanmanWorkstation` and `Dnscache` dependencies and set `DelayedAutoStart="yes"` when `HAS_UNC_SOURCES=1`.
     - Configure failure recovery: restart service after 5 seconds on 1st and 2nd failure.
   - Service startup (`src/service`): when an LSA NAS secret exists, call `WNetAddConnection2` for each UNC `iso_roots` entry before the catalog scan, and cancel those connections on stop. Do not log the password. A Windows service account uses its own logon instead of that secret.
   - Lifecycle semantics:
     - Major upgrade: stop service cleanly before file replacement, preserve `config.json`, `VOLUME_SERIAL`, `catalog.db`, and all `.id3` sidecars, then restart service.
     - Uninstall: stop and remove service and binaries; show unchecked-by-default checkbox for `DELETE_DATA_ON_UNINSTALL`; leave `DATA_DIR` untouched unless explicitly checked.
   - Persist `DataDir`, `VolumeSerial`, and `VolumeCreated` under `HKLM\SOFTWARE\sacd-mmvfs` for upgrade/reconfigure discovery.

3. **WiX v5 Burn Bootstrapper (`installer/bundle/Bundle.wxs`):**
   - Detect installed WinFsp x64 (`winfsp-x64.dll` version check via registry/file search).
   - Embed the official WinFsp MSI in `sacd-mmvfs-setup.exe` and chain it before `sacd-mmvfs.msi`. Install it silently with the Core feature only (`msiexec /i … /qn /norestart`, no `INSTALLLEVEL=1000`). Do not download WinFsp during setup.
   - Output `sacd-mmvfs-setup.exe`.

4. **Automated Installer Verification (`tests/installer/verify_msi.ps1`):**
   - Test silent CLI install:
     `msiexec /i sacd-mmvfs.msi /qn /l*v install.log ISO_ROOTS="C:\TestISOs" MOUNT_POINT="S:" VOLUME_SERIAL="A1B2C3D4"`
   - Assert exit code `0`, service state `Running`, `Win32_LogicalDisk.VolumeSerialNumber -eq "A1B2C3D4"`, `config.json` contains `"StereoOnly"`, and neither `SVC_PASS` nor `NAS_PASS` appears in `install.log` or `config.json`.
   - Test major upgrade preservation (seed a dummy `.id3` sidecar, run upgraded MSI, assert sidecar and `VolumeSerialNumber` survive).
   - Test default uninstall preservation (uninstall with `/qn`, assert service removed, mount gone, and `%ProgramData%\sacd-mmvfs\` sidecars still present).

### Verification Gate
- Build the C++ custom action DLL, `sacd-mmvfs.msi`, and `sacd-mmvfs-setup.exe` cleanly via CMake/WiX v5.
- Run Catch2 unit tests for `ValidateIsoRoots`, `ValidateMountPoint`, and `EnsureVolumeIdentity` helper logic.
- Provide the exact VM/Windows Sandbox commands to run `tests/installer/verify_msi.ps1`.
