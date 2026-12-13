#!/usr/bin/env python3
"""package-boot.py -- put the built UEFI into the phone's BOOT partition image.

The Galaxy A52s boots the BOOT partition through Samsung's ABL, which expects
an Android boot image. The Mu-Silicium build gives us the UEFI firmware
(SILICIUM_UEFI.fd); the BootShim makes that firmware look like an ARM64 Linux
kernel, and gzipping it makes it the "kernel" of a boot image.

This script keeps the phone's own stock boot image (header version 3, its
ramdisk, its command line) and only replaces the kernel:

  1. read the stock boot.img from the backup
  2. kernel := gzip(BootShim.bin + SILICIUM_UEFI.fd [+ a52sxq.dtb])
  3. write the kernel at offset 0x1000, patch kernel_size in the header
  4. pad with zeros to the partition size (this clears the old AVB footer)
  5. write "SEANDROIDENFORCE" at the very end (Samsung's enforcement kill)

  python package-boot.py --fd  C:\Mu-Silicium\Build\a52sxqPkg\...\SILICIUM_UEFI.fd \
                         --stock backup\a52s-backup\boot.img \
                         --out   build\boot.img

The result is what goes into the zip as boot.img (see make-zip.ps1).
"""
import argparse
import gzip
import os
import struct
import sys

MAGIC = b"ANDROID!"
PAGE = 0x1000
KERNEL_OFF = PAGE
SEANDROIDENFORCE = b"SEANDROIDENFORCE"  # 16 bytes


def die(msg):
    print("error: " + msg, file=sys.stderr)
    sys.exit(1)


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--fd", required=True, help="SILICIUM_UEFI.fd from the EDK2 build")
    ap.add_argument("--shim", default=None,
                    help="BootShim.bin (default: <tree>/BootShim/BootShim.bin)")
    ap.add_argument("--dtb", default=None,
                    help="device tree to append to the kernel (optional)")
    ap.add_argument("--stock", required=True, help="the stock boot.img from the backup")
    ap.add_argument("--out", required=True, help="the boot.img to write")
    ap.add_argument("--size", type=lambda x: int(x, 0), default=96 * 1024 * 1024,
                    help="the BOOT partition size (default 96 MiB = sda19)")
    args = ap.parse_args()

    for path in (args.fd, args.stock):
        if not os.path.exists(path):
            die("no such file: %s" % path)
    if args.shim is None:
        here = os.path.dirname(os.path.abspath(__file__))
        args.shim = os.path.join(here, "..", "..", "..", "..", "..",
                                 "Mu-Silicium", "BootShim", "BootShim.bin")
        args.shim = os.path.normpath(args.shim)
        if not os.path.exists(args.shim):
            args.shim = os.path.join(os.environ.get("MUSILICIUM", "C:\\Mu-Silicium"),
                                     "BootShim", "BootShim.bin")
    if not os.path.exists(args.shim):
        die("no such file: %s (pass --shim)" % args.shim)

    stock = bytearray(open(args.stock, "rb").read())
    if len(stock) < PAGE or stock[:8] != MAGIC:
        die("%s is not an Android boot image" % args.stock)
    kernel_size = struct.unpack_from("<I", stock, 8)[0]
    ramdisk_size = struct.unpack_from("<I", stock, 12)[0]
    header_version = struct.unpack_from("<I", stock, 40)[0]
    ramdisk_off = KERNEL_OFF + ((kernel_size + PAGE - 1) // PAGE) * PAGE
    print("stock boot.img: header v%d, kernel %d bytes at 0x%x, ramdisk %d bytes at 0x%x"
          % (header_version, kernel_size, KERNEL_OFF, ramdisk_size, ramdisk_off))

    shim = open(args.shim, "rb").read()
    fd = open(args.fd, "rb").read()
    print("BootShim %d bytes + FD %d bytes" % (len(shim), len(fd)))

    kernel = gzip.compress(shim + fd, compresslevel=9)
    if args.dtb and os.path.exists(args.dtb):
        kernel += open(args.dtb, "rb").read()
        print("+ dtb %d bytes appended" % os.path.getsize(args.dtb))
    print("kernel (gzip): %d bytes" % len(kernel))

    if KERNEL_OFF + len(kernel) > ramdisk_off:
        die("the new kernel (%d bytes) does not fit before the ramdisk at 0x%x"
            % (len(kernel), ramdisk_off))

    out = bytearray(args.size)
    out[:len(stock)] = stock[:min(len(stock), args.size)]
    struct.pack_into("<I", out, 8, len(kernel))          # kernel_size
    out[KERNEL_OFF:KERNEL_OFF + len(kernel)] = kernel
    out[args.size - len(SEANDROIDENFORCE):] = SEANDROIDENFORCE

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "wb") as fh:
        fh.write(out)
    print("wrote %s (%d bytes, the BOOT partition size)" % (args.out, len(out)))
    print("  header v%d kept, kernel now %d bytes, ramdisk untouched at 0x%x"
          % (header_version, len(kernel), ramdisk_off))


if __name__ == "__main__":
    main()
