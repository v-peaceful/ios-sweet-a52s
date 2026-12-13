#!/usr/bin/env python3
"""Check the hunk line counts of unified-diff patch files.

  patch-counts.py FILE.patch [MORE.patch ...]     (default: xnu/patches/*.patch)

`git apply` refuses a whole patch when one hunk header says a different
number of lines than the hunk really has ("corrupt patch at line N"), and
editing a patch by hand -- adding a comment, changing a line -- is exactly
how that happens. This reads every hunk and says which header is wrong and
what it must say.
"""
import glob
import os
import re
import sys

HDR = re.compile(r'^@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@')


def check(path):
    bad = []
    with open(path, 'rb') as fh:
        raw = fh.read()
    lines = raw.split(b'\n')
    if lines and lines[-1] == b'':
        lines.pop()
    i = 0
    nhunks = 0
    while i < len(lines):
        m = HDR.match(lines[i].decode('latin-1'))
        if not m:
            i += 1
            continue
        nhunks += 1
        want_old = int(m.group(2)) if m.group(2) is not None else 1
        want_new = int(m.group(4)) if m.group(4) is not None else 1
        start = i
        i += 1
        old = new = 0
        # Consume lines until the header's counts are met. A completely empty
        # line inside a hunk is a context line whose leading space was dropped.
        while (old < want_old or new < want_new) and i < len(lines):
            line = lines[i]
            c = line[:1]
            if line == b'' or c == b' ':
                old += 1
                new += 1
            elif c == b'+':
                new += 1
            elif c == b'-':
                old += 1
            elif c == b'\\':          # "\ No newline at end of file"
                pass
            else:
                break
            i += 1
        # A hunk ends with its counts. If more diff lines follow before the
        # next header, the header under-reports them. ("--- a/x" and "+++ b/x"
        # start the next file; they are not diff lines.)
        def is_file_header(k):
            return lines[k].startswith(b'--- ') and k + 1 < len(lines) and \
                lines[k + 1].startswith(b'+++ ')
        if i < len(lines) and lines[i][:1] in (b' ', b'+', b'-', b'\\') and \
                not HDR.match(lines[i].decode('latin-1')) and not is_file_header(i):
            while i < len(lines) and lines[i][:1] in (b' ', b'+', b'-', b'\\'):
                line = lines[i]
                if line[:1] in (b' ', b'-'):
                    old += 1
                if line[:1] in (b' ', b'+'):
                    new += 1
                i += 1
        text = lines[start].decode('latin-1').rstrip('\r')
        show = []
        if old != want_old:
            show.append('old says %d, hunk has %d' % (want_old, old))
        if new != want_new:
            show.append('new says %d, hunk has %d' % (want_new, new))
        if show:
            bad.append('  line %d: %s\n    %s\n    -> @@ -%s,%d +%s,%d @@'
                       % (start + 1, text, '; '.join(show),
                          m.group(1), old, m.group(3), new))
    return nhunks, bad


def main(argv):
    here = os.path.dirname(os.path.abspath(__file__))
    files = argv[1:] or sorted(glob.glob(os.path.join(here, '..', 'xnu', 'patches', '*.patch')))
    bad_total = 0
    for f in files:
        try:
            nhunks, bad = check(f)
        except OSError as e:
            print('%s: %s' % (f, e))
            bad_total += 1
            continue
        name = os.path.basename(f)
        if bad:
            bad_total += len(bad)
            print('%s: %d wrong hunk header(s)' % (name, len(bad)))
            for b in bad:
                print(b)
        elif len(argv) > 1:
            print('%s: %d hunks, all counts right' % (name, nhunks))
    print('%d wrong hunk header(s)' % bad_total)
    return 1 if bad_total else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
