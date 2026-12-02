# Run from an elevated Windows Sandbox or a disposable VM. This installs, upgrades, and removes the service.
#   powershell -ExecutionPolicy Bypass -File tests\installer\verify_msi.ps1 -Msi out\build\x64-release\installer\sacd-mmvfs.msi
param(
    [string] $Msi = (Join-Path $PSScriptRoot "..\..\out\build\x64-release\installer\sacd-mmvfs.msi")
)

$ErrorActionPreference = "Stop"
if (-not ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw "Run this script from an elevated PowerShell window."
}
if (-not (Test-Path -LiteralPath $Msi)) {
    throw "MSI not found: $Msi"
}

$msiPath = (Resolve-Path -LiteralPath $Msi).Path
$log = Join-Path $env:TEMP "sacd-mmvfs-install.log"
$upgradeLog = Join-Path $env:TEMP "sacd-mmvfs-upgrade.log"
$removeLog = Join-Path $env:TEMP "sacd-mmvfs-remove.log"
$data = "C:\ProgramData\sacd-mmvfs"
$arguments = "/i `"$msiPath`" /qn /l*v `"$log`" ISO_ROOTS=`"C:\TestISOs`" MOUNT_POINT=`"S:`" VOLUME_SERIAL=`"A1B2C3D4`""

function Assert-CleanLog([string] $Path) {
    $text = Get-Content -LiteralPath $Path -Raw
    if ($text -match "SVC_PASS" -or $text -match "NAS_PASS") {
        throw "A password property name was written to $Path"
    }
}

Write-Host "Installing $msiPath"
$install = Start-Process -FilePath msiexec.exe -ArgumentList $arguments -Wait -PassThru
if ($install.ExitCode -ne 0) { throw "Install exit code $($install.ExitCode)" }
$service = Get-Service -Name sacd-mmvfs
if ($service.Status -ne "Running") { throw "sacd-mmvfs service is $($service.Status)" }
$disk = Get-CimInstance Win32_LogicalDisk | Where-Object { $_.DeviceID -eq "S:" }
if ($disk.VolumeSerialNumber -ne "A1B2C3D4") { throw "Volume serial is $($disk.VolumeSerialNumber)" }
$configPath = Join-Path $data "config.json"
$config = Get-Content -LiteralPath $configPath -Raw
if ($config -notmatch '"StereoOnly"') { throw "config.json does not publish stereo only" }
if ($config -match "SVC_PASS" -or $config -match "NAS_PASS") { throw "config.json contains a password field" }
Assert-CleanLog $log

$sidecarDir = Join-Path $data "sidecars\upgrade"
New-Item -ItemType Directory -Force -Path $sidecarDir | Out-Null
$sidecar = Join-Path $sidecarDir "2ch_track01.id3"
Set-Content -LiteralPath $sidecar -Value "keep" -NoNewline
Write-Host "Upgrading"
$upgrade = Start-Process -FilePath msiexec.exe -ArgumentList "/i `"$msiPath`" /qn /l*v `"$upgradeLog`" ISO_ROOTS=`"C:\TestISOs`" MOUNT_POINT=`"S:`" VOLUME_SERIAL=`"00ABCDEF`"" -Wait -PassThru
if ($upgrade.ExitCode -ne 0) { throw "Upgrade exit code $($upgrade.ExitCode)" }
if ((Get-Content -LiteralPath $sidecar -Raw) -ne "keep") { throw "Sidecar was not preserved" }
$disk = Get-CimInstance Win32_LogicalDisk | Where-Object { $_.DeviceID -eq "S:" }
if ($disk.VolumeSerialNumber -ne "A1B2C3D4") { throw "Upgrade changed the volume serial to $($disk.VolumeSerialNumber)" }

Write-Host "Removing"
$remove = Start-Process -FilePath msiexec.exe -ArgumentList "/x `"$msiPath`" /qn /l*v `"$removeLog`"" -Wait -PassThru
if ($remove.ExitCode -ne 0) { throw "Uninstall exit code $($remove.ExitCode)" }
if (Get-Service -Name sacd-mmvfs -ErrorAction SilentlyContinue) { throw "Service is still installed" }
if (Get-CimInstance Win32_LogicalDisk | Where-Object { $_.DeviceID -eq "S:" }) { throw "S: is still mounted" }
if (-not (Test-Path -LiteralPath $sidecar)) { throw "Default uninstall deleted the sidecar" }
Write-Host "verify_msi passed"
