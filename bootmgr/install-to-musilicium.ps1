# install-to-musilicium.ps1 — put the boot manager into a Mu-Silicium tree.
#
# The boot manager is an EDK2 package. Mu-Silicium builds a UEFI firmware for
# the Galaxy A52s 5G from Platforms/Samsung/a52sxqPkg, so the package has to
# become part of that build:
#
#   1. copy BootMgrPkg/ into the tree
#   2. add the two modules to a52sxqPkg's DXE.inc and a52sxq.fdf
#   3. add the upper DDR bank to the platform's memory map
#
# Point 3 matters: the a52sxq memory map stops below 4 GiB, so UEFI cannot see
# the 4 GiB upper bank at 0x100000000 that XNU is handed. Without it the
# kernel window cannot be allocated.
#
#   .\install-to-musilicium.ps1 -Tree C:\path\to\Mu-Silicium
#
# The script is idempotent: running it twice does not add anything twice.

param (
    [Parameter (Mandatory = $true)] [string] $Tree,
    [switch] $NoMemoryMap
)

$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$pkg = Join-Path $here "BootMgrPkg"

$platform = Join-Path $Tree "Platforms\Samsung\a52sxqPkg"
if (-not (Test-Path $platform)) {
    Write-Error "a52sxqPkg not found under $Tree. Clone Project-Silicium/Mu-Silicium first."
    exit 1
}

Write-Output "1. copying the package"
$target = Join-Path $Tree "BootMgrPkg"
if (Test-Path $target) {
    Remove-Item -Recurse -Force $target
}
Copy-Item -Recurse $pkg $target

function Add-Lines {
    param ([string] $File, [string[]] $Lines)
    $text = Get-Content -Raw $File
    $changed = $false
    foreach ($line in $Lines) {
        if ($text -notlike "*$line*") {
            $text = $text.TrimEnd() + "`r`n" + $line + "`r`n"
            $changed = $true
            Write-Output "   + $line"
        }
    }
    if ($changed) {
        Set-Content -Path $File -Value $text -NoNewline
    }
}

Write-Output "2. the modules in the platform's build"
# The DXE drivers go into DXE.inc (which the .fdf !includes inside [FV.FvMain]).
Add-Lines (Join-Path $platform "Include\DXE.inc") @(
    "  INF BootMgrPkg/BootMgrDxe/BootMgrDxe.inf"
    "  INF BootMgrPkg/BootMgrEsp/BootMgrEsp.inf"
)
# The application must be listed inside the [FV.FvMain] section of the .fdf
# itself — appending at the end of the file lands outside every section and
# breaks the FDF parser. Anchor on the SmBios driver line.
$fdf = Join-Path $platform "a52sxq.fdf"
$text = Get-Content -Raw $fdf
if ($text -notlike "*INF BootMgrPkg/BootMgrApp/BootMgrApp.inf*") {
    $text = $text -replace "(  INF MdeModulePkg/Universal/SmbiosDxe/SmbiosDxe\.inf\r?\n)", "`$1`r`n  # ios-sweet boot manager (the menu application)`r`n  INF BootMgrPkg/BootMgrApp/BootMgrApp.inf`r`n"
    Set-Content -Path $fdf -Value $text -NoNewline
    Write-Output "   + INF BootMgrPkg/BootMgrApp/BootMgrApp.inf (in [FV.FvMain])"
}
# The modules must also be listed in the DSC's [Components].
$dsc = Join-Path $platform "a52sxq.dsc"
$text = Get-Content -Raw $dsc
if ($text -notlike "*BootMgrPkg*") {
    $text = $text.TrimEnd() + "`r`n`r`n  # ios-sweet boot manager`r`n  BootMgrPkg/BootMgrApp/BootMgrApp.inf`r`n  BootMgrPkg/BootMgrDxe/BootMgrDxe.inf`r`n  BootMgrPkg/BootMgrEsp/BootMgrEsp.inf`r`n"
    Set-Content -Path $dsc -Value $text -NoNewline
    Write-Output "   + the three modules in a52sxq.dsc [Components]"
}

if (-not $NoMemoryMap) {
    Write-Output "3. the upper DDR bank in the memory map"
    $memmap = Join-Path $platform "Library\MemoryMapLib\MemoryMapLib.c"
    $text = Get-Content -Raw $memmap
    if ($text -notmatch "DRAM Upper") {
        $entry = @'
  {"DRAM Upper",        0x100000000, 0x100000000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK_XN},

'@
        # Put it right after the opening of the descriptor array.
        $text = $text -replace "(gMemoryDescriptor\[\] = \{\r?\n)", "`$1$entry"
        Set-Content -Path $memmap -Value $text -NoNewline
        Write-Output "   + the 4 GiB upper bank at 0x100000000"
    } else {
        Write-Output "   (already there)"
    }
}

Write-Output ""
Write-Output "The boot manager is in the tree. Build with:"
Write-Output "   cd $Tree && python build_uefi.py -d a52sxq"
Write-Output ""
Write-Output "The application has to reach the phone on the FAT volume inside userdata:"
Write-Output "   ESP:/EFI/BOOTMGR/BootMgrApp.efi"
Write-Output "See ..\README.md and make-esp.ps1 for how that volume is made."
