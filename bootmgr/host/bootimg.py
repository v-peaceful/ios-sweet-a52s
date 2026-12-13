#!/usr/bin/env python3
"""bootimg.py — inspect an Android boot image.

Prints the header fields (the layout depends on header_version), the page
size, where the kernel / ramdisk / dtb live, and whether a device tree is
appended to the kernel.

  bootimg.py FILE
"""
import struct
import sys

MAGIC = b"ANDROID!"


def u32(b, off):
    return struct.unpack_from("<I", b, off)[0]


def main():
    with open(sys.argv[1], "rb") as fh:
        data = fh.read(1 << 20)          # the header is at the front

    if data[:8] != MAGIC:
        raise SystemExit("not an Android boot image")

    print("magic            %s" % data[:8].decode())

    # Version 0 and 1: the header is followed by the kernel, then the
    # ramdisk, then second and third; version 2 adds addresses; version 3
    # drops the addresses and uses a separate dtb; version 4 adds a signature.
    v2 = {
        8:  ("kernel_size", "kernel_addr", "ramdisk_size", "ramdisk_addr",
             "second_size", "second_addr", "third_size", "third_addr"),
    }

    print("--- fields read at the classic offsets ---")
    for off in (8, 12, 16, 20, 24, 28, 32, 36, 40):
        print("  +%-3d = %d (0x%x)" % (off, u32(data, off), u32(data, off)))

    page_size = u32(data, 36)
    header_version = u32(data, 40)
    print()
    print("page_size        %d" % page_size)
    print("header_version   %d" % header_version)

    name = data[44:60].split(b"\0")[0].decode(errors="replace")
    cmdline = data[60:60 + 512].split(b"\0")[0].decode(errors="replace")
    print("name             %r" % name)
    print("cmdline          %r" % cmdline[:200])

    # Where does the kernel start?
    page = page_size if page_size else 4096
    if header_version >= 3:
        kernel_size = u32(data, 8)
        ramdisk_size = u32(data, 12)
        second_size = u32(data, 16)
        third_size = u32(data, 20)
        recovery_size = u32(data, 24)
        dtb_size = u32(data, 28)
        kernel_off = page
        ramdisk_off = kernel_off + ((kernel_size + page - 1) // page) * page
        second_off = ramdisk_off + ((ramdisk_size + page - 1) // page) * page
        third_off = second_off + ((second_size + page - 1) // page) * page
        print()
        print("kernel_size      %d (0x%x)" % (kernel_size, kernel_size))
        print("ramdisk_size     %d" % ramdisk_size)
        print("second_size      %d" % second_size)
        print("third_size       %d" % third_size)
        print("recovery_size    %d" % recovery_size)
        print("dtb_size         %d" % dtb_size)
        print("kernel offset    0x%x" % kernel_off)
        print("ramdisk offset   0x%x" % ramdisk_off)
    else:
        kernel_size = u32(data, 8)
        ramdisk_size = u32(data, 16)
        kernel_off = page
        ramdisk_off = kernel_off + ((kernel_size + page - 1) // page) * page
        print()
        print("kernel_size      %d (0x%x)" % (kernel_size, kernel_size))
        print("ramdisk_size     %d" % ramdisk_size)
        print("kernel offset    0x%x" % kernel_off)
        print("ramdisk offset   0x%x" % ramdisk_off)

    # The ARM64 Linux Image header lives at the start of the kernel.
    print()
    print("--- kernel header ---")
    off = kernel_off
    magic = data[off:off + 4]
    print("  magic      %r" % magic)
    if magic == b"ARM\x64":
        print("  ARM64 Image header, entry at +0x38 = 0x%x" % u32(data, off + 0x38))
        print("  image size at +0x04 = 0x%x" % u32(data, off + 0x04))

    # A device tree appended to the kernel: magic 0xd00dfeed.
    print()
    print("--- searching for an appended device tree ---")
    found = []
    limit = min(len(data) - 4, 1 << 20)
    pos = 0
    while True:
        pos = data.find(b"\xd0\x0d\xfe\xed", pos, limit)
        if pos < 0:
            break
        found.append(pos)
        pos += 4
    print("  FDT magic found at: %s" % ([hex(p) for p in found] or "none"))
    for p in found:
        totalsize = struct.unpack_from(">I", data, p + 4)[0]
        print("    at 0x%x, totalsize %d" % (p, totalsize))


if __name__ == "__main__":
    main()
