#!/usr/bin/env python3
"""Find references to an address or string in the decoded ALICE image.

Methods (static, no disassembly needed for the raw scans):
  adr       Thumb `add rX, pc, #imm8*4`   (how this firmware addresses strings)
  ldrlit    Thumb `ldr rX, [pc, #imm]` whose literal word points at the target
  ldrlit.w  Thumb-2 `ldr.w rX, [pc, #imm12]`
  ptr       a 4-byte word equal to target (or target-4 .. target+2) anywhere
  bl        BL/BLX whose decoded target is the target
  movw/movt MOVW/MOVT immediate pair building the target

Targets: a VA, `off=0x...` file offset, or a literal string ("..." search).

Usage:
  python tools/reverse/xrefs.py "MRE VERSION"
  python tools/reverse/xrefs.py 0x1027c958
  python tools/reverse/xrefs.py off=0x16d9b1 --len 3
"""
from __future__ import annotations

import argparse
import struct
import sys

import alice
from alice import ALICE_BASE, ALICE_END, ALICE_SIZE, Image, decode_bl, resolve_va


def scan(img: alice.Image, lo: int, hi: int):
    """Return list of (method, site_va, value, extra)."""
    res = []
    data = img.data
    n = len(data)
    base = ALICE_BASE
    for off in range(0, n - 4, 2):
        va = base + off
        h = img.u16(off)
        # ADR: ADD Rd, PC, #imm8*4
        if (h & 0xF800) == 0xA000:
            t = ((va + 4) & ~3) + (h & 0xFF) * 4
            if lo <= t < hi:
                res.append(("adr", va, t, ""))
        # 16-bit LDR literal
        elif (h & 0xF800) == 0x4800:
            t = ((va + 4) & ~3) + (h & 0xFF) * 4
            if 0 <= t - base <= n - 4:
                w = struct.unpack_from("<I", data, t - base)[0]
                if lo <= w < hi:
                    res.append(("ldrlit", va, w, f"lit@{t:#x}"))
        # BL / BLX
        if 0xF000 <= h < 0xF800:
            r = decode_bl(img, off)
            if r:
                kind, tgt = r
                reg, real = resolve_va(tgt)
                if lo <= real < hi or lo <= tgt < hi:
                    res.append((kind, va, real, f"decoded={tgt:#x}"))
        # 32-bit LDR.W literal: F8DF/F85F
        if h in (0xF8DF, 0xF85F):
            h2 = img.u16(off + 2)
            if (h2 & 0xF000) == 0xF000:
                t = ((va + 4) & ~3) + (h2 & 0xFFF)
                if 0 <= t - base <= n - 4:
                    w = struct.unpack_from("<I", data, t - base)[0]
                    if lo <= w < hi:
                        res.append(("ldrlit.w", va, w, f"lit@{t:#x}"))
        # MOVW/MOVT immediate: 0xF240.. / 0xF2C0.. (MOVW), 0xF2C0.. (MOVT)
        if (h & 0xFBF0) == 0xF240:  # MOVW: 11110 i 100100 imm4 | 0 imm3 Rd imm8
            h2 = img.u16(off + 2)
            imm4 = h & 0xF
            i = (h >> 10) & 1
            imm3 = (h2 >> 12) & 7
            rd = (h2 >> 8) & 0xF
            imm8 = h2 & 0xFF
            v = (imm4 << 12) | (i << 11) | (imm3 << 8) | imm8
            if lo <= v < hi:
                res.append(("movw", va, v, f"r{rd}"))
    # raw pointer table scan (4-byte aligned words)
    for off in range(0, n - 4, 4):
        w = struct.unpack_from("<I", data, off)[0]
        if lo <= w < hi:
            res.append(("ptr", base + off, w, ""))
    return res


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("target", help='VA, off=0x..., or literal string')
    ap.add_argument("--len", type=lambda s: int(s, 0), default=0, help="length of the target range (default: len(string) or 1)")
    ap.add_argument("--image", default=None)
    a = ap.parse_args(argv)
    img = Image(a.image)
    if a.target.startswith("off="):
        lo = ALICE_BASE + int(a.target[4:], 0)
        hi = lo + (a.len or 1)
        label = f"offset {lo - ALICE_BASE:#x}"
    elif a.target.startswith("0x") or a.target.startswith("0X"):
        lo = int(a.target, 16)
        hi = lo + (a.len or 1)
        label = f"VA {lo:#x}"
    else:
        pat = a.target.encode("latin-1")
        hits = []
        i = img.data.find(pat)
        while i >= 0:
            hits.append(i)
            i = img.data.find(pat, i + 1)
        print(f'string "{a.target}": {len(hits)} occurrence(s)')
        for h in hits[:20]:
            print(f"  @VA {ALICE_BASE + h:#010x} (off {h:#x})")
        res_all = []
        for h in hits[:5]:
            res_all += scan(img, ALICE_BASE + h, ALICE_BASE + h + len(pat))
        res = res_all
        label = f'"{a.target}"'
        _print(res)
        return 0
    print(f"xrefs to {label} (range {lo:#x}..{hi:#x})")
    res = scan(img, lo, hi)
    _print(res)
    return 0


def _print(res):
    order = {"adr": 0, "ldrlit": 1, "ldrlit.w": 2, "movw": 3, "bl": 4, "blx": 4, "ptr": 5}
    res = sorted(res, key=lambda r: (order.get(r[0], 9), r[1]))
    for method, site, val, extra in res:
        s_extra = f"  [{extra}]" if extra else ""
        print(f"  {method:<8} site {site:#010x} (off {site - ALICE_BASE:#07x}) -> {val:#010x}{s_extra}")
    if not res:
        print("  (none)")


if __name__ == "__main__":
    sys.exit(main())
