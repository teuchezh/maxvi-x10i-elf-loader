#!/usr/bin/env python3
"""List printable strings in the decoded ALICE image with VA / file offset.

  python tools/reverse/scan_strings.py                 # all strings, len>=6
  python tools/reverse/scan_strings.py -m "vxp|mre"    # regex filter (+ -i)
  python tools/reverse/scan_strings.py -m "menu" -i -C 2   # show 2 lines of context
"""
from __future__ import annotations

import argparse
import re
import sys

from alice import ALICE_BASE, Image


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-m", "--match", default=None, help="regex (ASCII) to filter strings")
    ap.add_argument("-i", "--ignore-case", action="store_true")
    ap.add_argument("-l", "--min-len", type=int, default=6)
    ap.add_argument("-C", "--context", type=int, default=0, help="bytes of context around the string, hex+ascii")
    ap.add_argument("--image", default=None)
    a = ap.parse_args(argv)
    img = Image(a.image)
    rx = re.compile(a.match.encode("latin-1"), re.I if a.ignore_case else 0) if a.match else None
    pat = re.compile(rb"[ -~]{%d,}" % a.min_len)
    for m in pat.finditer(img.data):
        s = m.group()
        if rx and not rx.search(s):
            continue
        off = m.start()
        line = f"{off:#08x}  {ALICE_BASE + off:#010x}  len={len(s):<3} {s.decode('latin-1')[:110]!r}"
        print(line)
        if a.context:
            lo = max(0, off - a.context)
            hi = min(len(img.data), off + len(s) + a.context)
            ctx = img.data[lo:hi]
            print("      ctx:", ctx.hex(" "))
    return 0


if __name__ == "__main__":
    sys.exit(main())
