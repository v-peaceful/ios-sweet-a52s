# make-esp.ps1 -- build the boot manager's FAT volume and its header.
#
# The volume lives inside the phone's userdata partition:
#
#   userdata + 0x000000  the SWEETESP header (4 KiB, then padding)
#   userdata + 0x100000  the FAT32 volume itself
#
# The header tells the UEFI where the volume is; the volume's own label must
# be SWEETESP as well. See BootMgrEsp.c.
#
#   .\make-esp.ps1 -SizeMiB 64 -Output ..\..\backup\esp.img
#
# The tools (mkfs.vfat, mcopy) come from WSL's Ubuntu.
#
# The files that go into the volume:
#   -AppEfi      the boot manager application  -> /EFI/BOOTMGR/BootMgrApp.efi
#   -Payload     the iOS SWEETXNU payload     -> /images/ios-sweet.payload
#   -BootImg     the stock Android boot image -> /images/boot-stock.img
#   -RecoveryImg the TWRP recovery image      -> /images/recovery.img
#   -Dtb         the live device tree         -> /images/a52s.dtb
#
# The configuration (bootmgr.conf and the entries) always comes from esp\.

param (
    # 384 MiB: the stock boot image is 96 MiB, the recovery image 78 MiB,
    # the iOS payload adds ~80 MiB, and the app/dtb/config take a few MiB more.
    [int]    $SizeMiB = 384,
    [string] $Output = "..\..\backup\esp.img",
    [string] $AppEfi = "",
    [string] $Payload = "",
    [string] $BootImg = "",
    [string] $Dtb = "",
    [string] $RecoveryImg = "",
    [string] $Default = "",
    [int]    $FatOffset = 0x100000
)

$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$esp = Join-Path $here "esp"
$tmp = Join-Path $here "build\esp"

function To-Wsl([string] $Path) {
    $p = (Resolve-Path -ErrorAction SilentlyContinue $Path)
    if ($p) { $p = $p.Path } else { $p = [System.IO.Path]::GetFullPath($Path) }
    $drive = ($p -replace "\\", "/") -replace "^([A-Za-z]):.*", '$1'
    return "/mnt/" + $drive.ToLower() + ($p -replace "\\", "/" -replace "^[A-Za-z]:", "")
}

Write-Output "1. the volume's contents"
New-Item -ItemType Directory -Force -Path $tmp | Out-Null
if (Test-Path $tmp) { Remove-Item -Recurse -Force (Join-Path $tmp "*") -ErrorAction SilentlyContinue }
New-Item -ItemType Directory -Force -Path $tmp | Out-Null

# The volume layout: /bootmgr/bootmgr.conf and /bootmgr/entries/*.conf
New-Item -ItemType Directory -Force -Path (Join-Path $tmp "bootmgr") | Out-Null
Copy-Item -Recurse -Force (Join-Path $esp "*") (Join-Path $tmp "bootmgr")

# The default entry (what the countdown boots) can be overridden.
if ($Default) {
    $conf = Join-Path $tmp "bootmgr\bootmgr.conf"
    $text = Get-Content -Raw $conf
    $text = $text -replace "(?m)^default\s*=\s*.*$", "default = $Default"
    Set-Content -Path $conf -Value $text -NoNewline
    Write-Output "   the default entry is '$Default'"
}

if ($AppEfi) {
    New-Item -ItemType Directory -Force -Path (Join-Path $tmp "EFI\BOOTMGR") | Out-Null
    Copy-Item -Force $AppEfi (Join-Path $tmp "EFI\BOOTMGR\BootMgrApp.efi")
    Write-Output "   + EFI/BOOTMGR/BootMgrApp.efi"
} else {
    Write-Output "   (no application given)"
}

New-Item -ItemType Directory -Force -Path (Join-Path $tmp "images") | Out-Null
if ($Payload) { Copy-Item -Force $Payload (Join-Path $tmp "images\ios-sweet.payload"); Write-Output "   + images/ios-sweet.payload" }
if ($BootImg)     { Copy-Item -Force $BootImg     (Join-Path $tmp "images\boot-stock.img"); Write-Output "   + images/boot-stock.img" }
if ($RecoveryImg) { Copy-Item -Force $RecoveryImg (Join-Path $tmp "images\recovery.img");   Write-Output "   + images/recovery.img" }
if ($Dtb)         { Copy-Item -Force $Dtb         (Join-Path $tmp "images\a52s.dtb");        Write-Output "   + images/a52s.dtb" }

Write-Output "2. the FAT32 image"
$wslTmp = To-Wsl $tmp
$wslOut = To-Wsl $Output
$outParent = Split-Path -Parent ([System.IO.Path]::GetFullPath($Output))
New-Item -ItemType Directory -Force -Path $outParent | Out-Null

$script = @(
    "set -e",
    "rm -f '$wslOut'",
    "dd if=/dev/zero of='$wslOut' bs=1M count=$SizeMiB status=none",
    "mkfs.vfat -F 32 -n SWEETESP '$wslOut' >/dev/null",
    "mcopy -s -i '$wslOut' '$wslTmp'/* ::",
    "echo '--- the volume ---'",
    "mdir -i '$wslOut' ::/ | head -20"
) -join "`n"
wsl -e bash -lc $script
if ($LASTEXITCODE -ne 0) {
    Write-Error "could not build the volume (is WSL's Ubuntu installed?)"
    exit 1
}

Write-Output "3. the SWEETESP header"
$header = "$Output.header"
$headerBytes = [byte[]]::new(4096)
$magic = [System.Text.Encoding]::ASCII.GetBytes("SWEETESP")
[Array]::Copy($magic, 0, $headerBytes, 0, 8)
[Array]::Copy([BitConverter]::GetBytes([uint32]1), 0, $headerBytes, 8, 4)
[Array]::Copy([BitConverter]::GetBytes([uint64]$FatOffset), 0, $headerBytes, 16, 8)
[Array]::Copy([BitConverter]::GetBytes([uint64]($SizeMiB * 1024 * 1024)), 0, $headerBytes, 24, 8)
[IO.File]::WriteAllBytes($header, $headerBytes)
Write-Output ("   header: {0} (the FAT is at 0x{1:X} of userdata)" -f $header, $FatOffset)

Write-Output ""
Write-Output ("volume : {0} ({1} MiB)" -f $Output, $SizeMiB)
Write-Output ("header : {0}" -f $header)
