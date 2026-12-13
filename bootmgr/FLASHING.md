# Flashing the boot manager on the Galaxy A52s 5G

Everything below assumes the zip was built on the PC. Full chain: build the UEFI in
WSL (`cd /mnt/c/Mu-Silicium && . .venv/bin/activate && python3 build_uefi.py -d a52sxq`),
then `python package-boot.py --fd ...\RELEASE_CLANGPDB\FV\SILICIUM_UEFI.fd --stock
..\..\backup\a52s-backup\boot.img --dtb ..\..\backup\a52s-backup\a52s.dtb --out
build\boot.img`, then the zip below. Note the EDK2 output is `AARCH64`, not `X64`.
After a rebuild, verify the fix is in: `strings ...\AARCH64\BootMgrApp.efi`
must contain "retrying" (the never-return menu fix) and "entries loaded" (the
entry loader fix of 2026-12-13). Both the `boot` partition and the volume
have to be updated: `BootMgrDxe` prefers the application it finds on the
volume over the one inside the firmware, so a new `boot.img` alone changes
nothing.

```powershell
cd uefi-selector\bootmgr
.\make-zip.ps1 -BootImg build\boot.img `
               -AppEfi  C:\Mu-Silicium\Build\a52sxqPkg\RELEASE_CLANGPDB\AARCH64\BootMgrApp.efi `
               -StockBoot ..\..\backup\a52s-backup\boot.img `
               -Dtb ..\..\backup\a52s-backup\a52s.dtb
# -> build\a52sx-bootmgr.zip
```

## Before touching the phone

1. The backups exist and verify:
   ```powershell
   python plan\tools\a52s.py verify        # expect: 65 files verified, 0 problems
   ```
2. The phone is OEM unlocked (it is) and TWRP is installed (it is).
3. Copy the zip to the phone:
   ```powershell
   python plan\tools\a52s.py reboot recovery
   # then, with the phone in TWRP:
   adb push uefi-selector\bootmgr\build\a52sx-bootmgr.zip /sdcard/
   ```

## Flash

In TWRP: **Install** → pick `a52sx-bootmgr.zip` → **Swipe to flash**.

The zip's updater-script then:
1. writes `boot.img` (the UEFI firmware + boot manager) to the **boot** partition
2. unmounts /data and writes the `SWEETESP` header at userdata + 0 and the
   FAT volume at userdata + 0x100000 (256 × 4 KiB)

It does **not** touch `recovery` (TWRP stays), `vbmeta`, or any modem/efs
partition. The stock boot image is preserved on the FAT volume
(`/images/boot-stock.img`) and in `backup\a52s-backup\boot.img`.

Then **Reboot → System**.

## What you should see

The Samsung bootloader loads the new BOOT partition → BootShim copies the UEFI
firmware to `0x9FD00000` and jumps to it → the firmware starts the boot
manager, which shows a menu on the AMOLED panel:

- **iOS 16 (ios-sweet)** — boots the XNU payload from `/images/ios-sweet.payload`
  (present once `a52s.py payload <file>` has been run)
- **Android (stock)** — chain-loads `/images/boot-stock.img` with the live
  `a52s.dtb`; **incomplete**, see "The Android entry" in `README.md`
- **TWRP (recovery)** — boots `/images/recovery.img` (the backed-up recovery
  image)
- the menu **waits for you**: as shipped `default = none`, so nothing is
  started until an entry has been seen booting. `bootmgr.conf` on the volume
  sets the default.

If the screen stays black: the firmware didn't start. Pull the log and check
the boot path (see below).

## Symptom: "No Operating System Found!" + reboot loop (2026-11-25)

If the phone prints that message and reboots forever, the UEFI firmware and
BootShim **did** boot — the message comes from the firmware's own BDS
(`SiliciumPkg/Library/BootManagerLib/BootManager.c: PlatformBootManagerUnableToBoot`),
which runs when no boot option could be started. In our chain that means
`BootMgrApp` returned to BdsDxe. The original app returned on every failure
(no volume, missing image, failed entry), so BdsDxe found no boot option,
printed the message, shut down and the phone looped.

Fixed 2026-11-25: `BootMgrApp` now never returns — every failure lands back
in the menu with the reason in the status line — and `BootMgrDxe` restarts
the app if it ever exits. Rebuild and reflash the zip to get the fix.

## If something is wrong

- **Back to TWRP:** reboot to recovery (`python plan\tools\a52s.py reboot
  recovery`) — TWRP is untouched, and from there the stock boot image can be
  restored: `python plan\tools\a52s.py flash-boot --image
  backup\a52s-backup\boot.img`
- **Logs:** the kernel log ring is the last 4 MiB of userdata:
  `python plan\tools\a52s.py logs --name attempt1` (needs TWRP), or the USB
  live log (`touch/tools/sweet-usbnet.sh`, phone at 192.168.7.2).
- **The menu shows but an entry fails:** the entry's error line is on the
  screen; the volume can be rebuilt on the PC (`make-esp.ps1`) and re-pushed
  (`a52s.py push-esp`) without reflashing the firmware.

## Changing an iOS build later (no reflash, no Odin)

```powershell
python plan\tools\a52s.py reboot recovery
python plan\tools\a52s.py payload path\to\ios-sweet.payload --reboot
```

This rebuilds the FAT volume with the new payload and `dd`s it into userdata
from TWRP. Reboot, pick the iOS entry, done.
