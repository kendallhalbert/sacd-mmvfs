# Copies MM5.DB to a temp file and runs mm_db_check.exe against the copy.
# MediaMonkey keeps the original database open, so the checker never locks it.
#
#   powershell -ExecutionPolicy Bypass -File tests\mm_qualify\inspect_mmdb.ps1 -Serial 0xA1B2C3D4 -Drive S: -AreaMode Both -MinDsf 1

param(
    [string]$DbPath,
    [string]$ExePath,
    [Parameter(Mandatory = $true)]
    [string]$Serial,
    [string]$Drive = "S:",
    [string]$AreaMode = "Both",
    [int]$MinDsf = 0,
    [switch]$RequireReplayGain,
    [string[]]$GainSidecar = @(),
    [string[]]$ExtraArgs = @()
)

$ErrorActionPreference = "Stop"

if (-not $DbPath) {
    $DbPath = Join-Path $env:APPDATA "MediaMonkey5\MM5.DB"
}
if (-not (Test-Path -LiteralPath $DbPath)) {
    Write-Error "MM5.DB was not found at $DbPath"
    exit 1
}
if (-not $ExePath) {
    $ExePath = Join-Path $PSScriptRoot "..\..\out\build\x64-release\mm_db_check.exe"
}
$ExePath = [IO.Path]::GetFullPath($ExePath)
if (-not (Test-Path -LiteralPath $ExePath)) {
    Write-Error "mm_db_check.exe was not found at $ExePath"
    exit 1
}

$temp = Join-Path ([IO.Path]::GetTempPath()) ("mm5-" + [guid]::NewGuid().ToString("N") + ".db")
try {
    Copy-Item -LiteralPath $DbPath -Destination $temp
    foreach ($suffix in @("-wal", "-shm")) {
        $side = $DbPath + $suffix
        if (Test-Path -LiteralPath $side) {
            Copy-Item -LiteralPath $side -Destination ($temp + $suffix)
        }
    }
    $arguments = @(
        "--db", $temp,
        "--serial", $Serial,
        "--drive", $Drive,
        "--area-mode", $AreaMode
    )
    if ($MinDsf -gt 0) {
        $arguments += @("--min-dsf", "$MinDsf")
    }
    if ($RequireReplayGain) {
        $arguments += "--require-replaygain"
    }
    for ($index = 0; $index + 1 -lt $GainSidecar.Count; $index += 2) {
        $arguments += @("--gain-sidecar", $GainSidecar[$index], $GainSidecar[$index + 1])
    }
    $arguments += $ExtraArgs
    & $ExePath @arguments
    exit $LASTEXITCODE
}
finally {
    Remove-Item -LiteralPath $temp, ($temp + "-wal"), ($temp + "-shm") -Force -ErrorAction SilentlyContinue
}
