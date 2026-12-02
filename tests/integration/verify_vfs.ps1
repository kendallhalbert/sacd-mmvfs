# Mounts sacd-mmvfs twice and checks the volume serial, mutation guards, artwork, and ISO notifications.
# Run from an elevated PowerShell window:
#   powershell -ExecutionPolicy Bypass -File tests\integration\verify_vfs.ps1

param(
    [string]$ExePath,
    [string]$DriveLetter
)

$ErrorActionPreference = "Stop"

function Fail([string]$Message) {
    Write-Error $Message
    exit 1
}

$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Fail "Run tests\integration\verify_vfs.ps1 from an elevated PowerShell window."
}

if (-not $ExePath) {
    $ExePath = Join-Path $PSScriptRoot "..\..\out\build\x64-release\sacd-mmvfs.exe"
}
$ExePath = [IO.Path]::GetFullPath($ExePath)
if (-not (Test-Path -LiteralPath $ExePath)) {
    Fail "sacd-mmvfs.exe was not found at $ExePath"
}

function New-StereoIso([string]$Path) {
    $image = New-Object byte[] (524 * 2048)
    $putBytes = {
        param([uint64]$Offset, [byte[]]$Bytes)
        [Array]::Copy($Bytes, 0, $image, [int64]$Offset, $Bytes.Length)
    }
    $put8 = { param([uint64]$Offset, [byte]$Value) $image[$Offset] = $Value }
    $putBe16 = {
        param([uint64]$Offset, [uint16]$Value)
        $image[$Offset] = [byte](($Value -shr 8) -band 0xFF)
        $image[$Offset + 1] = [byte]($Value -band 0xFF)
    }
    $putBe32 = {
        param([uint64]$Offset, [uint32]$Value)
        $image[$Offset] = [byte](($Value -shr 24) -band 0xFF)
        $image[$Offset + 1] = [byte](($Value -shr 16) -band 0xFF)
        $image[$Offset + 2] = [byte](($Value -shr 8) -band 0xFF)
        $image[$Offset + 3] = [byte]($Value -band 0xFF)
    }

    $master = [uint64](510 * 2048)
    . $putBytes $master ([Text.Encoding]::ASCII.GetBytes("SACDMTOC"))
    . $putBe16 ($master + 0x010) 1
    . $putBe16 ($master + 0x012) 1
    . $putBe32 ($master + 0x040) 520
    . $putBe16 ($master + 0x054) 4
    . $putBe16 ($master + 0x078) 2020
    . $put8 ($master + 0x080) 1
    . $putBytes ($master + 0x088) ([Text.Encoding]::ASCII.GetBytes("en"))
    . $put8 ($master + 0x08A) 2

    $text = [uint64](511 * 2048)
    . $putBytes $text ([Text.Encoding]::ASCII.GetBytes("SACDText"))
    . $putBe16 ($text + 0x010) 0x030
    . $putBytes ($text + 0x030) ([Text.Encoding]::ASCII.GetBytes("Sync Album"))

    $area = [uint64](520 * 2048)
    . $putBytes $area ([Text.Encoding]::ASCII.GetBytes("TWOCHTOC"))
    . $putBe16 ($area + 0x00A) 4
    . $put8 ($area + 0x014) 0x04
    . $put8 ($area + 0x015) 2
    . $put8 ($area + 0x020) 2
    . $put8 ($area + 0x045) 1
    . $putBe32 ($area + 0x048) 1000
    . $putBe32 ($area + 0x04C) 1014
    . $putBytes ($area + 0x058) ([Text.Encoding]::ASCII.GetBytes("en"))
    . $put8 ($area + 0x05A) 2

    $trl1 = [uint64](521 * 2048)
    . $putBytes $trl1 ([Text.Encoding]::ASCII.GetBytes("SACDTRL1"))
    . $putBe32 ($trl1 + 0x008) 1000
    . $putBe32 ($trl1 + 0x404) 14

    $trl2 = [uint64](522 * 2048)
    . $putBytes $trl2 ([Text.Encoding]::ASCII.GetBytes("SACDTRL2"))
    . $put8 ($trl2 + 0x406) 1

    $titles = [uint64](523 * 2048)
    . $putBytes $titles ([Text.Encoding]::ASCII.GetBytes("SACDTTxt"))
    . $putBe16 ($titles + 8) 16
    . $put8 ($titles + 16) 1
    . $put8 ($titles + 20) 0x01
    . $put8 ($titles + 21) 0x20
    . $putBytes ($titles + 22) ([Text.Encoding]::ASCII.GetBytes("Opening"))
    [IO.File]::WriteAllBytes($Path, $image)
}

function Get-FreeDrive([string]$Preferred) {
    if ($Preferred -and -not (Test-Path -LiteralPath ($Preferred + ":\"))) {
        return $Preferred.TrimEnd(":").Substring(0, 1)
    }
    foreach ($letter in @("S", "R", "Q", "P", "O", "N", "M", "L", "K", "J", "I", "H", "G", "F", "E", "D")) {
        if (-not (Test-Path -LiteralPath ($letter + ":\"))) {
            return $letter
        }
    }
    Fail "No free drive letter is available for the test mount."
}

function Wait-For([scriptblock]$Probe, [int]$Seconds, [string]$Description) {
    $deadline = (Get-Date).AddSeconds($Seconds)
    do {
        if (& $Probe) { return }
        Start-Sleep -Milliseconds 200
    } while ((Get-Date) -lt $deadline)
    Fail $Description
}

$root = Join-Path ([IO.Path]::GetTempPath()) ("sacd-mmvfs-vfs-" + $PID)
$isoRoot = Join-Path $root "isos"
$dataDir = Join-Path $root "data"
New-Item -ItemType Directory -Path $isoRoot, $dataDir | Out-Null
$letter = Get-FreeDrive $DriveLetter
# PowerShell 5.1 parses this hex literal as a negative Int32, which JSON would reject.
$serialValue = [Convert]::ToUInt32("A1B2C3D4", 16)
$expectedSerial = "{0:X8}" -f $serialValue
$process = $null

try {
    $artistDir = Join-Path $isoRoot "Artist"
    New-Item -ItemType Directory -Path $artistDir | Out-Null
    $isoPath = Join-Path $artistDir "album.iso"
    New-StereoIso $isoPath
    $configPath = Join-Path $root "config.json"
    @"
{
  "schema_version": 1,
  "iso_roots": ["$($isoRoot.Replace('\', '\\'))"],
  "mount_point": "$letter`:",
  "data_dir": "$($dataDir.Replace('\', '\\'))",
  "volume_serial": $serialValue,
  "volume_creation_time": 132537600000000000,
  "area_mode": "Both",
  "mch_album_suffix": "[5.1]",
  "final_block_pad_byte": 0,
  "honor_mm_timestamp_reset": true,
  "smb_poll_interval_sec": 15
}
"@ | Set-Content -LiteralPath $configPath -Encoding utf8

    function Start-Host {
        $start = Start-Process -FilePath $ExePath -ArgumentList @("--console", "--config", $configPath) -PassThru -WindowStyle Hidden
        return $start
    }
    function Stop-Host($proc) {
        if ($null -eq $proc -or $proc.HasExited) { return }
        Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue
        $proc.WaitForExit(10000) | Out-Null
    }
    function Read-Serial {
        $disk = Get-CimInstance Win32_LogicalDisk -Filter "DeviceID='$letter`:'"
        if ($null -eq $disk) { return $null }
        return ([string]$disk.VolumeSerialNumber).ToUpperInvariant()
    }

    $process = Start-Host
    $track = "$letter`:\Artist\album\Stereo\01 - Opening.dsf"
    Wait-For { Test-Path -LiteralPath $track } 30 "The virtual DSF did not appear. See $dataDir\logs\sacd-mmvfs.log"
    $firstSerial = Read-Serial
    if ($firstSerial -ne $expectedSerial) {
        Fail "Volume serial was '$firstSerial', expected $expectedSerial"
    }

    Stop-Host $process
    Wait-For { -not (Test-Path -LiteralPath "$letter`:\") } 20 "The mount did not release $letter`:"
    $process = Start-Host
    Wait-For { (Read-Serial) -eq $expectedSerial } 30 "The volume serial changed across restarts."

    $denied = $false
    try {
        Remove-Item -LiteralPath $track -ErrorAction Stop
    } catch {
        $denied = $_.Exception.Message -match "denied|access"
    }
    if (-not $denied) { Fail "Remove-Item on a virtual DSF was not access-denied." }

    $denied = $false
    try {
        Rename-Item -LiteralPath $track -NewName "renamed.dsf" -ErrorAction Stop
    } catch {
        $denied = $_.Exception.Message -match "denied|access"
    }
    if (-not $denied) { Fail "Rename-Item on a virtual DSF was not access-denied." }

    $cover = "$letter`:\Artist\album\Stereo\folder.jpg"
    $jpeg = [byte[]](0xFF, 0xD8, 0xFF, 0xD9)
    [IO.File]::WriteAllBytes($cover, $jpeg)
    $utf8 = New-Object Text.UTF8Encoding $false
    $sha = [Security.Cryptography.SHA256]::Create()
    $prefix = -join ($sha.ComputeHash($utf8.GetBytes([IO.Path]::GetFullPath($isoPath)))[0..7] | ForEach-Object { $_.ToString("x2") })
    $sidecarCover = Join-Path $dataDir "sidecars\$prefix\artwork\2ch\folder.jpg"
    Wait-For { Test-Path -LiteralPath $sidecarCover } 10 "folder.jpg was not stored in the sidecar artwork directory."
    $stored = [IO.File]::ReadAllBytes($sidecarCover)
    if ($stored.Length -ne $jpeg.Length) { Fail "Sidecar artwork length did not match the bytes written to the mount." }

    $watcher = New-Object IO.FileSystemWatcher
    $watcher.Path = "$letter`:\"
    $watcher.IncludeSubdirectories = $true
    $watcher.EnableRaisingEvents = $true
    $global:SacdVfsCreated = $false
    $registration = Register-ObjectEvent -InputObject $watcher -EventName Created -Action { $global:SacdVfsCreated = $true }
    New-StereoIso (Join-Path $isoRoot "album-2.iso")
    Wait-For { $global:SacdVfsCreated } 30 "Dropping a new ISO did not raise a FileSystemWatcher Created event."
    Unregister-Event -SourceIdentifier $registration.Name
    Write-Output "verify_vfs passed on ${letter}: (serial $expectedSerial)"
}
finally {
    if ($null -ne $process) { Stop-Host $process }
    Start-Sleep -Seconds 1
    if (Test-Path -LiteralPath $root) {
        Remove-Item -LiteralPath $root -Recurse -Force -ErrorAction SilentlyContinue
    }
}
