#!/usr/bin/env python3
"""fdt-dump.py — read a flattened device tree (DTB) and print it.

  fdt-dump.py FILE.dtb                 print the whole tree
  fdt-dump.py FILE.dtb --prop NAME     print only nodes having this property
  fdt-dump.py FILE.dtb --node PATH     print one node's properties
  fdt-dump.py FILE.dtb --values        decode reg/size/interrupts/flags values

The DTB is big-endian. `reg` and `size` are cell arrays whose meaning depends
on the parent's #address-cells / #size-cells, so --values decodes them using
the parent's cell counts.
"""
import struct
import sys

FDT_BEGIN_NODE = 1
FDT_END_NODE = 2
FDT_PROP = 3
FDT_NOP = 4
FDT_END = 9


class Node:
    def __init__(self, name, parent):
        self.name = name
        self.parent = parent
        self.props = {}          # name -> bytes
        self.children = []

    def path(self):
        parts = [self.name]
        n = self.parent
        while n is not None and n.parent is not None:
            parts.append(n.name)
            n = n.parent
        return "/" + "/".join(reversed(parts))

    def cell(self, name, default=1):
        """#address-cells / #size-cells, inherited from ancestors.

        The root of a 64-bit device tree normally declares 2/2, so a child
        node's `reg` is (addr_hi, addr_lo, size_hi, size_lo).
        """
        n = self
        while n is not None:
            if name in n.props:
                v = n.props[name]
                return int.from_bytes(v, "big") if v else 0
            n = n.parent
        return default


def parse(buf):
    magic, totalsize, off_struct, off_strings, off_rsv, version, lastcomp, \
        cpuid, size_strings, size_struct = struct.unpack_from(">10I", buf, 0)
    if magic != 0xD00DFEED:
        raise SystemExit("not a device tree (magic 0x%08x)" % magic)
    strings = buf[off_strings:off_strings + size_strings]

    def name_at(off):
        end = strings.index(b"\0", off)
        return strings[off:end].decode()

    root = Node("", None)
    stack = [root]
    off = off_struct
    end = off_struct + size_struct
    while off < end:
        (tok,) = struct.unpack_from(">I", buf, off)
        off += 4
        if tok == FDT_BEGIN_NODE:
            nul = buf.index(b"\0", off)
            nm = buf[off:nul].decode()
            off = (nul + 4) & ~3
            # The first BEGIN_NODE has an empty name and *is* the root; reuse
            # the synthetic root instead of creating a child with "" as name.
            if nm == "" and len(stack) == 1:
                continue
            node = Node(nm, stack[-1])
            stack[-1].children.append(node)
            stack.append(node)
        elif tok == FDT_END_NODE:
            stack.pop()
        elif tok == FDT_PROP:
            ln, nameoff = struct.unpack_from(">II", buf, off)
            off += 8
            data = buf[off:off + ln]
            off = (off + ln + 3) & ~3
            stack[-1].props[name_at(nameoff)] = data
        elif tok == FDT_NOP:
            continue
        elif tok == FDT_END:
            break
        else:
            raise SystemExit("bad FDT token %d at 0x%x" % (tok, off - 4))
    return root


def cells(data, n):
    return [int.from_bytes(data[i * 4:(i + 1) * 4], "big") for i in range(n)]


def fmt_u32(data):
    return " ".join("0x%08x" % v for v in cells(data, len(data) // 4))


def fmt_u64(data):
    return " ".join("0x%016x" % int.from_bytes(data[i * 8:(i + 1) * 8], "big")
                    for i in range(len(data) // 8))


def show(node, out, want_values, show_all=True):
    for name, data in node.props.items():
        if name in ("#address-cells", "#size-cells"):
            continue
        if not show_all:
            continue
        val = ""
        if want_values:
            if name in ("reg", "ranges", "interrupts", "assigned-addresses") and len(data) % 4 == 0:
                ac = node.cell("#address-cells")
                sc = node.cell("#size-cells")
                if name == "interrupts" or ac == 2:
                    if len(data) % 8 == 0 and ac == 2:
                        val = fmt_u64(data)
                    else:
                        val = fmt_u32(data)
                else:
                    val = fmt_u32(data)
            elif name in ("size", "ranges") and len(data) % 8 == 0:
                val = fmt_u64(data)
            elif len(data) == 4:
                val = fmt_u32(data)
            elif len(data) == 8:
                val = fmt_u64(data)
            elif data and all(32 <= c < 127 for c in data) and b"\0" not in data:
                val = data.decode()
            else:
                val = "<%d bytes>" % len(data)
        print("%s  %s = %s" % (node.path(), name, val), file=out)


def walk(node, out, want_values, depth=0, only=None, prop_filter=None):
    if only is not None and node.path() != only:
        pass
    for name, data in node.props.items():
        if prop_filter and name != prop_filter:
            continue
        if only is not None and node.path() != only:
            continue
        show(node, out, want_values, show_all=(prop_filter is not None or only == node.path()))
    for c in node.children:
        walk(c, out, want_values, depth + 1, only, prop_filter)


def main():
    args = [a for a in sys.argv[1:]]
    want_values = "--values" in args
    args = [a for a in args if a != "--values"]
    if len(args) < 1:
        raise SystemExit(__doc__)
    path = args[0]
    node_filter = None
    prop_filter = None
    if "--node" in args:
        node_filter = args[args.index("--node") + 1]
    if "--prop" in args:
        prop_filter = args[args.index("--prop") + 1]

    with open(path, "rb") as fh:
        buf = fh.read()
    root = parse(buf)

    if node_filter:
        target = None
        stack = [root]
        while stack:
            n = stack.pop()
            if n.path() == node_filter:
                target = n
                break
            stack.extend(n.children)
        if target is None:
            raise SystemExit("node not found: " + node_filter)
        for name, data in target.props.items():
            print("%s = %s" % (name, fmt_u32(data) if len(data) % 4 == 0 and len(data) else repr(data)))
        for c in target.children:
            print("  child: %s" % c.path())
        return

    if prop_filter:
        stack = [root]
        while stack:
            n = stack.pop()
            if prop_filter in n.props:
                print("%s  %s = %s" % (n.path(), prop_filter, fmt_u32(n.props[prop_filter])))
            stack.extend(n.children)
        return

    def dump(node, depth=0):
        pad = "  " * depth
        print("%s%s {" % (pad, node.name or "/"))
        for name, data in node.props.items():
            if name in ("#address-cells", "#size-cells"):
                continue
            if want_values:
                if len(data) == 4:
                    v = fmt_u32(data)
                elif len(data) == 8:
                    v = fmt_u64(data)
                elif data and all(32 <= c < 127 for c in data) and b"\0" not in data:
                    v = data.decode()
                else:
                    v = fmt_u32(data) if len(data) % 4 == 0 else "<%d bytes>" % len(data)
            else:
                v = "<%d bytes>" % len(data)
            print("%s  %s = %s" % (pad, name, v))
        for c in node.children:
            dump(c, depth + 1)
        print("%s};" % pad)

    dump(root)


if __name__ == "__main__":
    main()
