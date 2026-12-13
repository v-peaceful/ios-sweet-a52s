#!/usr/bin/env python3
"""fdt-memmap.py — decode a device tree's memory and reserved-memory maps.

Prints the physical DRAM map and every reserved region as absolute
physical address + size, sorted, and reports which regions fall in the
upper DDR bank (>= 4 GiB). This is what decides the XNU highmem window.

  fdt-memmap.py FILE.dtb
"""
import importlib.util
import os
import sys


def load(path):
    here = os.path.dirname(os.path.abspath(__file__))
    spec = importlib.util.spec_from_file_location(
        "fdtdump", os.path.join(here, "fdt-dump.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def main():
    mod = load(sys.argv[0])
    with open(sys.argv[1], "rb") as fh:
        buf = fh.read()
    root = mod.parse(buf)

    def find(path):
        stack = [root]
        while stack:
            n = stack.pop()
            if n.path() == path:
                return n
            stack.extend(n.children)
        return None

    def cells(data):
        return [int.from_bytes(data[i * 4:(i + 1) * 4], "big")
                for i in range(len(data) // 4)]

    def reg_pairs(node):
        if "reg" not in node.props:
            return []
        v = cells(node.props["reg"])
        ac = node.cell("#address-cells")
        sc = node.cell("#size-cells")
        out = []
        for i in range(0, len(v) - ac - sc + 1, ac + sc):
            addr = 0
            for c in v[i:i + ac]:
                addr = (addr << 32) | c
            size = 0
            for c in v[i + ac:i + ac + sc]:
                size = (size << 32) | c
            out.append((addr, size))
        return out

    mem = find("/memory")
    regions = []
    if mem:
        print("=== DRAM (%s) ===" % mem.path())
        for a, s in reg_pairs(mem):
            print("  0x%012x .. 0x%012x  (0x%08x = %8.1f MiB)"
                  % (a, a + s, s, s / 1048576.0))
            regions.append(("DRAM", a, s))
        total = sum(s for _, _, s in regions)
        print("  TOTAL: %d MiB (%.2f GiB)" % (total / 1048576, total / (1 << 30)))
        print()

    rm = find("/reserved-memory")
    res = []
    if rm:
        print("=== reserved-memory ===")
        for c in rm.children:
            for a, s in reg_pairs(c):
                print("  0x%012x .. 0x%012x  %8.1f MiB   %s"
                      % (a, a + s, s / 1048576.0, c.name))
                res.append((c.name, a, s))
        print()

    print("=== upper bank (>= 0x100000000) ===")
    up = [r for r in res if r[1] >= (1 << 32)]
    if not up:
        print("  (no reserved regions above 4 GiB)")
    for name, a, s in sorted(up, key=lambda r: r[1]):
        print("  0x%012x .. 0x%012x  %8.1f MiB   %s"
              % (a, a + s, s / 1048576.0, name))

    print()
    print("=== carving out the upper bank ===")
    if mem:
        dram = [(a, s) for _, a, s in regions]
        blocks = []
        for a, s in dram:
            if a >= (1 << 32):
                blocks.append([a, a + s])
        for _, a, s in sorted(res, key=lambda r: r[1]):
            if a < (1 << 32):
                continue
            for b in blocks:
                lo, hi = max(b[0], a), min(b[1], a + s)
                if lo < hi:
                    print("  reserved %-28s 0x%012x .. 0x%012x" % (name, lo, hi))
                    b[0] = hi
        free = []
        for b in blocks:
            if b[0] < b[1]:
                free.append((b[0], b[1]))
        for lo, hi in free:
            print("  FREE  0x%012x .. 0x%012x  (0x%08x = %.2f GiB)"
                  % (lo, hi, hi - lo, (hi - lo) / (1 << 30)))


if __name__ == "__main__":
    main()
