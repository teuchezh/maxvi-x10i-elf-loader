#!/usr/bin/env python3
"""Analyse the non-plaintext ("closed") parts of the MAXVI X10i ROM image.

Official `ROM` file = flash 0xB000..0x10B5C4, VA 0x1000B000..0x1010B5C4.
Only part of it is plaintext code (ARM *and* Thumb, not just Thumb: the reset
vector at 0x1000B5B0 is ARM, and e.g. 0x1005E62C is ARM).  Large regions have
entropy ~7.95 and are NOT executable in place; nevertheless 19 963 of the
BL/BLX calls in the decoded ALICE image target this ROM window, and they land
*inside* those high-entropy regions (e.g. 0x100DA4BE is a heap allocator that
returns a zeroed struct; 1 689 call sites).  This script quantifies that:

  1. entropy map per 4 KiB (P >= 7.7, M 7.0..7.7, C 5..7, L < 5);
  2. histogram of resolved ALICE -> ROM call targets, top targets;
  3. Thumb validity of the bytes at the hot target addresses: whether the
     call targets look like functions in the file (they do not) -> the ROM
     bytes at those VAs are packed/encrypted and must be unpacked at run time
     (or mapped from RAM), see docs/reverse/catd-and-integration.md.

Usage:
  python tools/reverse/rom_closed.py            # full report
  python tools/reverse/rom_closed.py --top 50
"""
from __future__ import annotations

import argparse
import collections
import math
import os
import struct
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, _HERE)
import alice  # noqa: E402
from alice import ALICE_BASE, ROM_VA_HI, ROM_VA_LO  # noqa: E402
from rom_xrefs import load_rom  # noqa: E402


def entropy(x: bytes) -> float:
    if not x:
        return 0.0
    c = collections.Counter(x)
    n = len(x)
    return -sum(v / n * math.log2(v / n) for v in c.values())


def cls(h: float) -> str:
    if h >= 7.7:
        return "P"
    if h >= 7.0:
        return "M"
    if h >= 5.0:
        return "C"
    return "L"


def entropy_runs(rom: bytes, w: int = 0x1000, min_run: int = 2):
    hs = [entropy(rom[i:i + w]) for i in range(0, len(rom), w)]
    s = "".join(cls(h) for h in hs)
    runs = []
    i = 0
    while i < len(s):
        j = i
        while j < len(s) and s[j] == s[i]:
            j += 1
        if j - i >= min_run or s[i] == "P":
            runs.append((i * w, j * w, s[i], j - i, sum(hs[i:j]) / (j - i)))
        i = j
    return hs, runs


def resolve_rom_targets(img: alice.Image):
    data = img.data
    targets = collections.Counter()
    sites = collections.defaultdict(list)
    for off in range(0, len(data) - 4, 2):
        h = struct.unpack_from("<H", data, off)[0]
        if 0xF000 <= h < 0xF800:
            r = alice.decode_bl(img, off)
            if not r:
                continue
            kind, tgt = r
            reg, real = alice.resolve_va(tgt)
            if reg == "rom":
                targets[real] += 1
                if len(sites[real]) < 4:
                    sites[real].append((ALICE_BASE + off, kind))
    return targets, sites


def thumb_pattern_rate(x: bytes) -> float:
    """Density of the three most characteristic Thumb function markers per
    16-bit word: push {..,lr} (0xB5xx), pop {..,pc} (0xBDxx), bx lr (0x4770).
    Measured: decoded ALICE 0.042, plaintext ROM code 0.039, ARM-only region
    0.004, packed ROM blocks 0.005..0.008 (see docs)."""
    n = len(x) // 2
    if not n:
        return 0.0
    c = 0
    for i in range(0, n * 2, 2):
        h = x[i] | (x[i + 1] << 8)
        if (h & 0xFF00) in (0xB500, 0xBD00) or h == 0x4770:
            c += 1
    return c / n


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--top", type=int, default=25)
    ap.add_argument("--image", default=None)
    a = ap.parse_args(argv)

    rom = load_rom()
    img = alice.Image(a.image)
    print(f"ROM {len(rom)} bytes, VA {ROM_VA_LO:#x}..{ROM_VA_LO + len(rom):#x}")
    hs, runs = entropy_runs(rom)
    print("\n[1] entropy map per 4 KiB  (P>=7.7 packed, M 7.0-7.7, C 5-7, L<5)")
    for lo, hi, c, cnt, avgh in runs:
        print(f"  {lo:06x}..{hi:06x}  va {ROM_VA_LO + lo:#010x}..{ROM_VA_LO + hi:#010x}  {c} x{cnt:<3d} avgH={avgh:.2f}")
    cnt = collections.Counter(cls(h) for h in hs)
    tot = len(rom)
    print("  bytes by class: " + ", ".join(f"{k}={v * 0x1000}" for k, v in sorted(cnt.items())))

    targets, sites = resolve_rom_targets(img)
    total = sum(targets.values())
    print(f"\n[2] ALICE BL/BLX targets resolving into ROM: {total} calls, {len(targets)} unique")
    by_region = [("plaintext 0x1000B000..0x10062000", 0x1000B000, 0x10062000),
                 ("0x10062000..0x100A6000", 0x10062000, 0x100A6000),
                 ("0x100A6000..0x100C8000", 0x100A6000, 0x100C8000),
                 ("0x100C8000..0x100D8000", 0x100C8000, 0x100D8000),
                 ("0x100D8000..0x100F5000", 0x100D8000, 0x100F5000),
                 ("tables >=0x100F5000", 0x100F5000, 0x1010C000)]
    for name, lo, hi in by_region:
        n = sum(v for k, v in targets.items() if lo <= k < hi)
        u = sum(1 for k in targets if lo <= k < hi)
        print(f"  {name:34s} calls={n:5d} unique={u:4d}")
    print(f"  most-called targets (top {a.top}):")
    for va, n in targets.most_common(a.top):
        o = va - ROM_VA_LO
        b16 = rom[o:o + 8].hex(" ")
        print(f"    {va:#010x} calls={n:5d} file_off={o:#07x} blockH={hs[min(len(hs)-1, o//0x1000)]:.2f} first={b16}")

    print("\n[3] are the hot targets code in the ROM file? (Thumb marker density)")
    print("    metric = density of push{..,lr}/pop{..,pc}/bx lr per 16-bit word")
    print(f"    reference: ALICE Thumb code {thumb_pattern_rate(img.data):.4f}, "
          f"plaintext ROM Thumb code {thumb_pattern_rate(rom[:0x54000]):.4f}, "
          f"ARM-only ROM block 0x5E000..0x60000 {thumb_pattern_rate(rom[0x5E000:0x60000]):.4f}")
    for label, sel_lo, sel_hi, min_calls in [
        ("hot targets in packed 0x100D8000..0x100F5000", 0x100D8000, 0x100F5000, 3),
        ("targets in 0x100C8000..0x100D8000", 0x100C8000, 0x100D8000, 3),
        ("targets in 0x100A6000..0x100C8000", 0x100A6000, 0x100C8000, 1),
    ]:
        sel = [(va, n) for va, n in targets.items() if sel_lo <= va < sel_hi and n >= min_calls]
        if not sel:
            continue
        wins = [rom[va - ROM_VA_LO:va - ROM_VA_LO + 64] for va, _ in sel]
        pro = sum(1 for va, _ in sel
                  if (rom[va - ROM_VA_LO + 1] in (0xB5, 0xBD))
                  or rom[va - ROM_VA_LO:va - ROM_VA_LO + 2] == b"\x70\x47")
        print(f"    {label}: n={len(sel)} density={thumb_pattern_rate(b''.join(wins)):.4f} "
              f"prologue_start={pro}/{len(sel)}")
    print("    -> targets are NOT Thumb code in the file; the ROM bytes at those VAs are packed.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
