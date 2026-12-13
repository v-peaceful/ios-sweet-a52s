# make-zip.ps1 -- build the TWRP-installable zip.
#
# The zip holds everything the phone needs to come up with a boot manager:
#
#   boot.img          the UEFI firmware with the boot manager inside it
#   esp.img           the boot manager's FAT volume
#   esp-header.bin    the SWEETESP header that points at the volume
#   updater-script    the recipe TWRP runs
#
# Flash it from TWRP (Install -> pick the zip) and the phone reboots into the
# boot manager.
#
#   .\make-zip.ps1 -BootImg C:\Mu-Silicium\Build\a52sxqPkg\...\boot.img
#
# The UEFI image is built separately by build_uefi.py; see README.md.

param (
    [Parameter (Mandatory = $true)] [string] $BootImg,
    [string] $Output = "..\..\backup\a52sx-bootmgr.zip",
    [string] $AppEfi = "",
    [string] $Payload = "",
    [string] $StockBoot = "",
    [string] $Dtb = "",
    [int]    $EspSizeMiB = 384,
    [int]    $FatOffset = 0x100000,
    [switch] $NoVolume
)

$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path

if (-not (Test-Path $BootImg)) {
    Write-Error "no UEFI image at $BootImg."
    Write-Error "Build it first: cd <Mu-Silicium> && python build_uefi.py -d a52sxq"
    Write-Error "then package it (see uefi-selector/bootmgr/README.md)."
    exit 1
}

$stage = Join-Path $here "build\zip"
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force -Path $stage | Out-Null

Write-Output "1. the UEFI image"
$bootImgDest = Join-Path $stage "boot.img"
Copy-Item -Force $BootImg $bootImgDest
Write-Output ("   boot.img ({0:N0} bytes)" -f (Get-Item $bootImgDest).Length)

$espImg = Join-Path $stage "esp.img"
$espHeader = Join-Path $stage "esp-header.bin"

if (-not $NoVolume) {
    Write-Output "2. the boot manager's volume"
    & (Join-Path $here "make-esp.ps1") -SizeMiB $EspSizeMiB -Output $espImg `
        -AppEfi $AppEfi -Payload $Payload -BootImg $StockBoot -Dtb $Dtb `
        -FatOffset $FatOffset
    if ($LASTEXITCODE -ne 0) { Write-Error "the volume failed to build"; exit 1 }
    Copy-Item -Force "$espImg.header" $espHeader
    Remove-Item -Force "$espImg.header"
} else {
    Write-Output "2. no volume (--NoVolume: the menu will find nothing)"
}

Write-Output "3. the recipe"
$script = Get-Content -Raw (Join-Path $here "updater-script")
$script = $script -replace "ESP_HEADER_SEEK", [string](0)
$script = $script -replace "ESP_SEEK", [string]($FatOffset / 4096)
# TWRP only runs META-INF/com/google/android/updater-script; a script at the zip
# root is rejected with "invalid zip file format".
$scriptDir = Join-Path $stage "META-INF\com\google\android"
New-Item -ItemType Directory -Force -Path $scriptDir | Out-Null
Set-Content -Path (Join-Path $scriptDir "updater-script") -Value $script -NoNewline
Write-Output ("   the volume goes to userdata block {0} (0x{1:X})" -f ($FatOffset / 4096), $FatOffset)

Write-Output "4. the zip"
# Resolve $Output against the script's own directory: pwsh's [IO.Path]::GetFullPath
# uses the process CWD, not the PS location, so a relative -Output would land in the
# launch directory instead of next to this script.
if (-not [System.IO.Path]::IsPathRooted($Output)) { $Output = Join-Path $here $Output }
$outDir = Split-Path -Parent ([System.IO.Path]::GetFullPath($Output))
New-Item -ItemType Directory -Force -Path $outDir -ErrorAction SilentlyContinue | Out-Null
if (Test-Path $Output) { Remove-Item -Force $Output }

# zip from WSL so the archive is a plain zip (TWRP wants a zip, not a jar).
function To-WslPath([string] $Path) {
    $p = [System.IO.Path]::GetFullPath($Path) -replace "\\", "/"
    $drive = ($p -replace "^([A-Za-z]):.*", '$1').ToLower()
    return "/mnt/$drive" + ($p -replace "^[A-Za-z]:", "")
}
$wslStage = To-WslPath $stage
$wslOut = To-WslPath $Output
wsl -e bash -lc "cd '$wslStage' && rm -f '$wslOut' && zip -r -q -X '$wslOut' . && echo '--- the zip ---' && unzip -l '$wslOut' | tail -20"
if ($LASTEXITCODE -ne 0) { Write-Error "could not build the zip"; exit 1 }

Write-Output ""
Write-Output ("zip: {0} ({1:N1} MiB)" -f $Output, ((Get-Item $Output).Length / 1MB))
Write-Output ""
Write-Output "Install it from TWRP: Install -> pick the zip -> Swipe to flash."
Write-Output "The phone reboots into the boot manager."
