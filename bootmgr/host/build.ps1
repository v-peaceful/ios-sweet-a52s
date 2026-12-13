# build.ps1 — build and run the boot manager's host test.
#
# The boot manager's portable core (configuration parser, menu renderer, XNU
# hand-off arithmetic) does not depend on UEFI, so it can be checked on the
# PC. This script builds it with the host compiler and runs the checks.
#
#   .\build.ps1
#
# On the phone the same sources are compiled into the UEFI application; see
# ../README.md.

$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$out = Join-Path $here "build"

if (-not (Test-Path $out)) { New-Item -ItemType Directory -Force -Path $out | Out-Null }

$gcc = Get-Command gcc -ErrorAction SilentlyContinue
if (-not $gcc) {
    Write-Error "gcc not found. Install MSYS2/mingw-w64 or build in WSL."
    exit 1
}

$lib = Join-Path $here "..\BootMgrPkg\BootMgrLib"
$sources = @(
    (Join-Path $here "host_test.c"),
    (Join-Path $lib "bm_config.c"),
    (Join-Path $lib "bm_menu.c"),
    (Join-Path $lib "bm_payload.c"),
    (Join-Path $lib "bm_fdt.c"),
    (Join-Path $lib "bm_format.c"),
    (Join-Path $lib "bm_android.c")
)

# A crashed run can keep its output file locked on Windows, so every build
# gets a fresh name.
$exe = Join-Path $out ("bm-core-test-{0}.exe" -f (Get-Date -Format "HHmmss"))
Write-Output "building $exe"
& gcc -std=c11 -O1 -Wall -Wextra -Wno-unused-parameter -o $exe @sources
if ($LASTEXITCODE -ne 0) { Write-Error "compile failed"; exit 1 }

Push-Location $out
& $exe
$rc = $LASTEXITCODE
Pop-Location

if ($rc -ne 0) { Write-Error "host test failed"; exit $rc }
Write-Output "OK"
