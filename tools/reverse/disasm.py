#!/usr/bin/env python3
"""Disassemble MAXVI X10i ALICE code (Thumb) with resolved call/literal targets.

Usage:
  python tools/reverse/disasm.py 0x103c43a0 [-n 80]        # by VA
  python tools/reverse/disasm.py off=0x239f20 [-n 80]      # by file offset
  python tools/reverse/disasm.py 0x103c43a0 --func         # stop at function end
  python tools/reverse/disasm.py 0x103c43a0 --all          # no stop, n insns
"""
from __future__ import annotations

import argparse
import sys

import alice
from alice import ALICE_BASE, Image
from thumb import disasm_function, disasm_linear


def parse_addr(s: str) -> int:
    if s.startswith("off="):
        return ALICE_BASE + int(s[4:], 0)
    if s.startswith("0x") or s.startswith("0X"):
        v = int(s, 16)
    else:
        v = int(s, 0)
    if v < ALICE_BASE:  # treat small numbers as file offsets
        v += ALICE_BASE
    return v


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("addr", help="VA (0x103c43a0), file offset (off=0x239f20) or small offset")
    ap.add_argument("-n", "--count", type=int, default=80)
    ap.add_argument("--func", action="store_true", help="stop at function end (pop pc / bx)")
    ap.add_argument("--all", action="store_true", help="ignore function end markers, print -n insns")
    ap.add_argument("--image", default=None)
    a = ap.parse_args(argv)
    img = Image(a.image)
    va = parse_addr(a.addr)
    if not img.in_alice(va):
        print(f"VA {va:#x} is outside the decoded ALICE image", file=sys.stderr)
        return 2
    insns = disasm_linear(img, va, a.count) if a.all else disasm_function(img, va, a.count if a.count != 80 else 2000)
    if a.all and not a.func:
        pass
    if not a.all and a.count != 80:
        insns = insns[:a.count]
    print(f"; VA {va:#010x}  file offset {va - ALICE_BASE:#x}  (image {img.path})")
    for it in insns:
        line = f"{it.va:08x}  {it.bytes:<8}  {it.mnemonic:<8} {it.op_str}"
        if it.note:
            line += f"    ; {it.note}"
        print(line)
    return 0


if __name__ == "__main__":
    sys.exit(main())
