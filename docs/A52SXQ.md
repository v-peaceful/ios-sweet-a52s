# Galaxy A52s 5G (SM-A528B, `a52sxq`) port

iOS 16.7.16, the unmodified iPhone X userland, on the Samsung Galaxy A52s 5G
(Snapdragon 778G, SM7325). This branch (`a52sxq`) is [ios-sweet][1] with the
changes the A52s needs. The kernel, the iOS system and most drivers are the
ones of the parent project; see its README for how it all works.

**Status: in progress.** The boot manager runs on the phone; the kernel has
not yet been booted on it. Nothing here is a usable phone system yet.

[1]: https://github.com/dipa-studio/ios-sweet

## What is different from ios-sweet

ios-sweet boots on the Redmi Note 10 Pro (`sweet`, SM7150) through the
Xiaomi bootloader with `fastboot boot`. The A52s differs in the ways below.
Everything else in the patch series is unchanged.

| Area | Redmi Note 10 Pro | Galaxy A52s 5G | Where |
| --- | --- | --- | --- |
| Boot | shim as a boot image, `fastboot boot` | a UEFI firmware in the BOOT partition, with a boot manager that loads the same payload | `bootmgr/` |
| Framebuffer | `0x9c000000`, 23 MiB | `0xe1000000`, 35 MiB (`splash_region`), not 32 MiB aligned | patches 0010, 0012; `tools/mkadt.py` |
| Virtual timer interrupt | INTID 19 (a Qualcomm quirk of SM7150) | INTID 27 (the ARM-standard PPI 11) | patch 0004; `tools/mkadt.py` |
| Kernel RAM | upper bank, 3.95 GiB | upper bank `0x100000000`, 3.75 GiB; the top 256 MiB stay free for the firmware | `tools/mkadt.py` |
| iOS root | start of `userdata` | 1 GiB into `userdata`, past the boot manager's volume | patch 0082 (`ufsoffset=`) |
| Cores | 6 × A55 (+ 2 × A76) | 4 × A55 (0–3) + 4 × A78 (4–7), boot core is an A55 | `tools/mkadt.py` |
| Touch | Goodix on GENI SE7 | ST FTS5CU56A on another controller: **not ported** | — |
| Storage | UFS 2.2 | UFS 3.1, same host controller address and interrupt | patch 0028 (unchanged) |

The values come from the phone's own device tree (`/sys/firmware/fdt`,
read in recovery) and from Linux's `/proc/interrupts`; they are listed
with their sources in the port workspace's notes.

## How it boots

```
Samsung bootloader -> BOOT partition: stock boot image header whose "kernel"
  is a loader that copies the UEFI firmware (Project-Silicium/Mu-Silicium,
  Platforms/Samsung/a52sxqPkg) into memory and jumps to it
    -> UEFI -> boot manager (bootmgr/): a menu on the screen
      -> the "ios-sweet" entry: SWEETXNU payload from the FAT volume in
         userdata -> XNU + Apple Device Tree + boot arguments
           -> XNU -> the iOS volume, 1 GiB into userdata -> launchd -> iOS
```

The boot manager's menu has three entries: the stock Android image, iOS and
the recovery image. Its README (`bootmgr/README.md`) explains how it is
built and installed.

## Building the kernel

The kernel is built by the workflow of the parent project, `.github/workflows/
xnu.yml`, on a GitHub macOS runner. With the GitHub CLI signed in, one script
checks the patch series, pushes this branch to your fork and downloads the
kernel:

```powershell
python plan\tools\patch-counts.py     # every patch header matches its hunk
bash plan/tools/check-series.sh ~/a52s/xnu   # (WSL) the series applies to xnu-8796.141.3
plan\tools\ci-kernel.ps1
```

`check-series.sh` applies the series the way the build script does, but
stops at the first patch that fails. The build script itself only warns and
goes on without such a patch, so a green build does not prove that every
patch was used.

## Layout of `userdata`

| Offset | Size | Content |
| --- | --- | --- |
| `0x00000000` | 4 KiB | SWEETESP header |
| `0x00100000` | 384 MiB | the boot manager's FAT volume (the application, the configuration, the payload) |
| `0x20000000` | 1 MiB | the boot manager's log |
| `0x40000000` | — | the iOS root volume (kernel boot argument `ufsoffset=0x40000000`) |
| last 4 MiB + 4 KiB | | the kernel's console log ring |

## Tools for this phone

`tools/a52s.py` is the command line for everything between the PC and the
phone (it needs the recovery, TWRP): `status`, `flash-boot`, `push-esp`,
`xnu` (build the payload from a kernel and install it), `root` (write the
iOS volume), `bmlog` and `logs` (read the two logs), `reboot`.
`python tools/a52s.py help` lists them.

## Safety

Unlocking the bootloader trips Samsung's Knox permanently. Installing the
iOS volume replaces Android's user data. Back up `persist`, `efs`,
`modemst1`, `modemst2`, `fsg`, `fsc`, `boot`, `dtbo` and `vbmeta` first, and
keep them out of any repository: they contain calibration data and the
phone's identity.
