# The boot manager

A UEFI application that boots the Galaxy A52s 5G into **iOS** or **Android**,
and lets you choose from a menu on the phone.

It runs inside the Mu-Silicium UEFI firmware for this phone
(`Project-Silicium/Mu-Silicium` → `Platforms/Samsung/a52sxqPkg`), so the
firmware is the boot manager: it comes up, shows the entries, and boots the
one you pick. Stock Android stays reachable, because the stock boot image is
kept on the FAT volume next to the iOS payload.

```
Samsung bootloader
  └─ BOOT partition (Mu-Silicium UEFI, flashed once)
       └─ BootMgrDxe  at ReadyToBoot, starts the application
            └─ BootMgrApp  the menu
                 ├─ xnu-payload       → XNU          (bm_payload.c)
                 ├─ android-boot-img  → Android     (bm_android.c)
                 └─ efi-app           → any .efi    (not done yet)
```

## What is finished, and what is not

| Part | State |
| --- | --- |
| Configuration parser (`bm_config.c`) | done, tested |
| Menu model and renderer (`bm_menu.c`) | done, tested, **rendered and looked at** |
| XNU hand-off (`bm_payload.c`, `BmEnter.S`) | done, tested against the real payload format |
| Device tree patcher (`bm_fdt.c`) | done, tested **against the phone's own `a52s.dtb`** |
| Android boot image loader (`bm_android.c`) | done, tested **against the phone's own `boot.img`** |
| UEFI application (`BootMgrApp.c`, `bm_uefi.c`) | written, **not yet compiled by EDK2** |
| The driver that publishes the FAT volume (`BootMgrEsp.c`) | written, not compiled |
| The driver that starts the menu (`BootMgrDxe.c`) | written, not compiled |
| The FAT volume itself (the ESP) | **not made yet** — see `make-esp.ps1` |
| `efi-app` entries | not done |

The portable core has no UEFI dependency, so it is checked on the PC:

```powershell
cd host
.\build.ps1
```

That builds `bm-core-test-*.exe` and runs it. It checks the formatter against
the C library's, the configuration parser, the entry loader (against the
files in `esp/`, read from disk), what the countdown boots, the menu (and
writes `bootmgr-menu.ppm`, which `ppm2png.py` turns into a PNG), the XNU
hand-off arithmetic, the device tree patcher against
`backup/a52s-backup/a52s.dtb`, and the Android hand-off against
`backup/a52s-backup/boot.img` and `backup/a52s-backup/recovery.img`.

All of it passes.

## The configuration

The manager reads `bootmgr/bootmgr.conf` and `bootmgr/entries/*.conf` from its
FAT volume. The format is `key = value` lines; `#` and `;` start a comment;
unknown keys are ignored so an old manager still reads a new file.

```ini
# ESP:/bootmgr/bootmgr.conf
default = ios-sweet
timeout = 8
```

```ini
# ESP:/bootmgr/entries/ios.conf
id = ios-sweet
name = iOS 16 (ios-sweet)
type = xnu-payload
image = /images/ios-sweet.payload
cmdline = debug=0xc cpus=8 rd=ufsroot0 ufsrw=1 rootrw=1 sweetfb_noconsole=1
```

`default` names the entry the countdown boots. It is matched against the
entry's `id` first, then against the name shown in the menu, ignoring case
in both cases. An entry without an `id` uses its file name without `.conf`
as the id (`android.conf` is `android`). `default = none` boots nothing by
itself and waits at the menu. An entry may also carry `default = true`, but
a `default` in `bootmgr.conf` wins over it.

**As shipped, `default = none`.** Until an entry has been seen booting on
the phone, nothing is started automatically. Change it to `twrp` or
`android` once that entry works.

## The buttons

The firmware's button driver on this phone (Qualcomm's `ButtonsDxe`) reports
presses only through the extended keyboard protocol (`SimpleTextInputEx`). The
plain console (`gST->ConIn`) collects from drivers that offer the plain one,
which here is the serial port, so a menu that polls the console sees no button
at all, which is what happened on the phone on 2026-12-13.

The menu therefore (`bm_uefi.c`):

- looks up every `SimpleTextInputEx` driver once (`bm_uefi_init_keys`), skipping
  the console splitter, which repeats the drivers behind it;
- registers a notification with each for the keys a phone can have (volume up
  is `SCAN_UP`, as the firmware's own menu assumes);
- reads each driver with `ReadKeyStrokeEx` as well, which also reports keys
  nobody predicted;
- still reads the plain console.

Every key is written to the status line with its scan code and character
(`key 0001/0000 (notify) -> up`) and to the persistent log, so a photo of the
panel says what each button sends.

Confirming an entry needs a key that means "yes". If the phone has no such
button, **pressing both volume keys together confirms** (`bm_menu_keys_together`):
the other of the two keys within 0.4 s of the first. The same key twice in a
row is never a confirmation, so scrolling quickly is safe.

Two mistakes to avoid, both of which have cost a flashing cycle:

- `default = android` used to match nothing, because it was compared with
  the menu name (`Android (stock)`) only. The countdown then fell back to
  whichever entry carried `default = true` -- the iOS entry, with no payload
  on the volume.
- Every string the portable core formats goes through `bm_snprintf`
  (`bm_format.c`), never through `snprintf`: in the firmware `snprintf` is
  EDK2's formatter, where `%s` means a *Unicode* string. That printed the
  menu title with every second character and turned the entry file paths
  into garbage, while every test on the PC passed. In the UEFI layer
  (`bm_uefi.c`, `BootMgrApp.c`), which does use EDK2's formatter, a narrow
  string is `%a`, never `%s`.

The entry types:

| Type | What it does |
| --- | --- |
| `xnu-payload` | Reads the ios-sweet `SWEETXNU` payload, lays the kernel out in the upper DDR bank, places the Apple Device Tree behind it, builds the boot arguments and jumps to XNU. |
| `android-boot-img` | Reads a stock Android boot image, loads its kernel and ramdisk, patches the live device tree's `/chosen/linux,initrd-start` to point at the ramdisk and jumps to the kernel. |
| `efi-app` | Chain-loads an `.efi` from the volume via `LoadImage`/`StartImage` (e.g. the UEFI shell at `/efi/shell/shell.efi`). If it returns, the menu comes back. |

## The XNU hand-off

This is the same thing the bare-metal shim does (`uefi-selector/shim/loader.c`),
ported to UEFI. The payload format, the arithmetic and the boot arguments are
identical; only the way memory is obtained and the way the kernel is entered
differ.

The **boot arguments are the iOS 16 ones**: 736 bytes, a 608-byte command line,
`Video = {0xE1000000, 1, 4320, 1080, 2400, 32}`. Do not use Darwin 23's
layout (0x480 bytes, a 1024-byte command line) — that is iOS 17 and a different
ABI. `bm_payload.h` has the field-by-field list.

The kernel is entered with the MMU off, the caches clean and `x0` holding the
physical address of the boot arguments, following the sequence the working
SM7325 XNU port uses (`UniXNU/DarwinBoot`): mask the interrupts, write back
the data cache lines of what was just written, invalidate the instruction
cache, clear the MMU bits in `SCTLR_EL1`, invalidate the TLB, branch.

The kernel window is `0x100000000` + `0xf0000000` (3.75 GiB) — the upper DDR
bank, which the device tree's `memory` node describes and which **no**
`reserved-memory` region touches. That window has to be in the UEFI memory
map as well, or UEFI cannot allocate it; `install-to-musilicium.ps1` adds all
4 GiB of the bank.

The top 256 MiB of the bank are left to the firmware on purpose. UEFI hands
memory out from the top of RAM downwards (`MdeModulePkg/Core/Dxe/Mem/Page.c`,
`CoreFindFreePagesI`), so everything the firmware, its drivers and the boot
manager have allocated sits there, directly above the window. The window can
only be claimed while that leaves room. The hand-off says in its log how much
room there is: `window 0x100000000 + 0xf0000000 allocated; N MiB free above
it`. If the window is refused, the log names how much is in use inside it,
from which address, and of which type. After the allocation it also writes
and reads back the first and the last page of the window (`window RAM check
ok`), because nothing else has ever used the upper bank on this phone.

## The Android entry

Android 13 and later keep the device trees in `dtbo` and `vendor_boot`, not in
the boot image, so a chain-loader has to supply the tree itself. We use the
**live tree captured from the running phone** (`backup/a52s-backup/a52s.dtb`):
it is the exact tree the device booted with, overlays applied, so there is
nothing to reconstruct.

The tree is patched in place, copied to memory the firmware hands out, and
`/chosen/linux,initrd-start` and `/chosen/linux,initrd-end` are overwritten
with the address and end of the ramdisk we loaded. Both are already 64-bit
cells in that tree, so nothing has to be rebuilt or re-signed.

Two kinds of image load: the stock boot image (header version 3) and the
recovery image (header version 2, which is what TWRP is). The kernel goes
`text_offset` bytes past a 2 MiB boundary, as its own Image header asks, and
the memory for the kernel, the ramdisk and the tree comes from the firmware.
It used to be requested at fixed addresses (`0x08000000`, `0x09000000`) that
are not RAM on this phone, whose memory starts at `0x80000000`, so the
request could never succeed. The host test runs the whole hand-off against
the phone's own `boot.img`, `recovery.img` and `a52s.dtb`.

**The two entries are not in the same state.**

- **TWRP (recovery)** boots the backed-up recovery image with the tree that
  was captured *while TWRP was running*. That is what the bootloader gives
  TWRP: the tree's ramdisk is exactly the recovery image's ramdisk
  (25 554 591 bytes, the same in both), so this entry has a real chance of
  working. It has not been tried on the phone yet.
- **Android (stock)** is incomplete. The stock boot image carries only the
  generic ramdisk; the rest comes from the `vendor_boot` partition, which
  this loader does not read. The tree it uses is also TWRP's, whose kernel
  command line says `androidboot.boot_recovery=1`. Expect this entry not to
  boot the system until both are addressed.

## The FAT volume

`BootMgrEsp.c` publishes a slice of the `userdata` partition as a block device
of its own, so the FAT driver mounts it like any other volume. The slice is
found through a small header at the start of `userdata`:

```
offset  size  field
0       8     magic "SWEETESP"
8       4     version (1)
12      4     reserved
16      8     offset of the FAT volume from the start of userdata
24      8     size of the FAT volume in bytes
```

The FAT volume's own label must be `SWEETESP` as well, so a header that points
at the wrong place is caught rather than mounted.

The slice is **read only**: the manager never writes to the phone.

## Putting it in the firmware

```powershell
.\install-to-musilicium.ps1 -Tree C:\path\to\Mu-Silicium
```

That copies the package into the tree, adds the modules to the a52sxq
platform's `DXE.inc` and `a52sxq.fdf`, and adds the upper DDR bank to the
platform's memory map. Then:

```
cd C:\path\to\Mu-Silicium
python build_uefi.py -d a52sxq
```

The application has to reach the phone at `EFI/BOOTMGR/BootMgrApp.efi` on the
FAT volume.

## The TWRP zip and the PC tool

Everything is driven from the PC; nothing needs Odin or heimdall:

```powershell
# 1. install the package into the firmware tree (once)
.\install-to-musilicium.ps1 -Tree C:\Mu-Silicium

# 2. build the firmware (WSL)
wsl -u root -e bash -lc 'cd /mnt/c/Mu-Silicium && . .venv/bin/activate && python3 build_uefi.py -d a52sxq'

# 3. package the built UEFI into the phone's BOOT partition image
python package-boot.py --fd  C:\Mu-Silicium\Build\a52sxqPkg\RELEASE_CLANGPDB\FV\SILICIUM_UEFI.fd `
                       --stock ..\..\backup\a52s-backup\boot.img --out build\boot.img

# 4. build the zip (volume + UEFI + recipe)
.\make-zip.ps1 -BootImg build\boot.img -StockBoot ..\..\backup\a52s-backup\boot.img `
               -Dtb ..\..\backup\a52s-backup\a52s.dtb
```

Flash the zip from TWRP (Install → pick it → swipe). TWRP stays in the
`recovery` partition; the zip writes `boot.img` to `boot` and the volume into
`userdata`. See `updater-script` for the exact recipe.

To change an iOS build later, from the PC with the phone in TWRP:

```
python plan\tools\a52s.py payload path\to\ios-sweet.payload --reboot
```

That rebuilds the volume with the new payload and pushes it — no reflashing
of the firmware, no Odin. `a52s.py xnu --kernel <kernel.development.sweet>`
does the same straight from a kernel: it builds this phone's device tree and
the payload first.

The volume holds the payload as `/images/ios-sweet.payload`, and the iOS
entry (`esp/entries/ios.conf`) names it and carries the kernel's boot
arguments.

## Still to do

1. Boot the kernel on the phone and read its log (`a52s.py logs`, the last
   blocks of userdata; `a52s.py bmlog` for the hand-off's own steps).
2. The iOS root volume (`a52s.py root`), then launchd and the iOS picture.
3. The menu's buttons: on this phone the volume keys reach the firmware as
   `SimpleTextInputEx` keys but the menu has not yet seen one.
4. The phone-driven control channel (the menu over USB), as
   `UEFI_BOOTMANAGER.MD` describes.
