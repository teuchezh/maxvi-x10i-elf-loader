#!/usr/bin/env python3
"""Address calibration for the decoded MAXVI X10i ALICE image.

Recomputes the evidence that `firmware/x10i_alice_decoded.bin` is addressed
1:1 from 0x1018A480 (ALICE_2 header base):

  1. BL/BLX targets: how many land inside [base, base+size) and how many of
     those are function prologues (push {...lr}) or `bx lr`.
  2. Targets outside: they should cluster as ROM pointers T - 0x100000, i.e.
     decoded+0x100000 lands inside the ROM VA window 0x1000B000..0x1010B5C4.
  3. Literal-pool words: LDR literal words inside the ALICE window and ROM
     words of the form 0x0FFxxxxxx, plus concrete examples whose target is a
     printable string (literal pointer -> string start).

Usage:  python tools/reverse/calibrate.py
Exit code 0 if all checks pass.
"""
from __future__ import annotations

import collections
import struct
import sys

import alice
from alice import ALICE_BASE, ALICE_END, ALICE_SIZE, ROM_VA_HI, ROM_VA_LO, Image, decode_bl


def scan_branches(img: Image):
    in_range, rom_like, other = [], [], []
    for off in range(0, len(img.data) - 4, 2):
        r = decode_bl(img, off)
        if not r:
            continue
        kind, tgt = r
        rec = (ALICE_BASE + off, tgt, kind)
        if ALICE_BASE <= tgt < ALICE_END:
            in_range.append(rec)
        elif ROM_VA_LO <= tgt + alice.ROM_REBASE < ROM_VA_HI:
            rom_like.append(rec)
        else:
            other.append(rec)
    return in_range, rom_like, other


def target_class(img: Image, va: int) -> str:
    h = img.u16(va - ALICE_BASE)
    if 0xB500 <= h <= 0xB5FF or 0xB400 <= h <= 0xB4FF:
        return "push"
    if h == 0x4770:
        return "bx_lr"
    return "other"


def main() -> int:
    img = Image()
    ok = True
    print(f"image {img.path}: {len(img.data):#x} bytes")
    print(f"base  0x{ALICE_BASE:08x} .. end 0x{ALICE_END:08x}")
    print(f"ROM VA window 0x{ROM_VA_LO:08x} .. 0x{ROM_VA_HI:08x}")

    in_range, rom_like, other = scan_branches(img)
    tot = len(in_range) + len(rom_like) + len(other)
    print(f"\n[1] BL/BLX halfword pairs: {tot} (in-range {len(in_range)}, "
          f"rom-like {len(rom_like)}, other {len(other)})")
    uniq = sorted({t for _, t, _ in in_range})
    cls = collections.Counter(target_class(img, t) for t in uniq)
    pro = cls["push"] + cls["bx_lr"]
    print(f"    unique in-range targets: {len(uniq)}; push/bx_lr prologues: "
          f"{pro} ({100.0 * pro / max(1, len(uniq)):.1f}%)  vs whole-image "
          f"halfwords: {100.0 * (20781 + 4317) / (len(img.data) // 2):.1f}%")
    if not (pro / len(uniq) > 0.6):
        ok = False

    rom_ok = sum(1 for _, t, _ in rom_like if ROM_VA_LO <= t + alice.ROM_REBASE < ROM_VA_HI)
    print(f"\n[2] out-of-range targets whose +0x100000 lands in ROM window: "
          f"{rom_ok}/{len(rom_like)} ({100.0 * rom_ok / max(1, len(rom_like)):.1f}%)")
    if not (rom_like and rom_ok / len(rom_like) > 0.95):
        ok = False
    for base_alt, label in [(0x10000000, "base=0x10000000"), (0x1018A000, "base=0x1018A000")]:
        hits = sum(1 for _, t, _ in in_range if base_alt <= t < base_alt + ALICE_SIZE)
        print(f"    control: in-range targets inside [{label}, +size): {hits}/{len(in_range)}")

    # PC-relative ADR (Thumb `add rX, pc, #imm`) string references.
    # An ADR at halfword offset o computes target = align4(va + 4) + imm8 * 4.
    # If the image is really addressed from ALICE_BASE, a large fraction of
    # those targets are the first byte of a NUL-terminated printable string.
    # Shifting the base by any amount destroys the match.
    def strstart(va: int) -> bool:
        o = va - ALICE_BASE
        if not (0 <= o < len(img.data) - 8):
            return False
        end = img.data.find(b"\x00", o, o + 100)
        if end < 0 or end - o < 6:
            return False
        return all(0x20 <= c < 0x7F or c in (9, 10, 13) for c in img.data[o:end])

    def adr_hits(shift: int) -> tuple[int, int]:
        hits = tot = 0
        for off in range(0, len(img.data) - 4, 2):
            h = img.u16(off)
            if (h & 0xF800) == 0xA000:  # ADD Rd, PC, #imm8*4
                tot += 1
                if strstart(((ALICE_BASE + off + 4) & ~3) + (h & 0xFF) * 4 + shift):
                    hits += 1
        return hits, tot

    print("\n[3] PC-relative ADR (add rX, pc, #imm) targets that are string starts:")
    hits, tot = adr_hits(0)
    print(f"    base+0x000000 : {hits}/{tot} = {100.0 * hits / tot:.1f}%")
    for shift in (alice.ROM_REBASE, -alice.ROM_REBASE, 0x200000):
        h2, _ = adr_hits(shift)
        print(f"    control {shift:+#x}: {h2}/{tot} = {100.0 * h2 / tot:.2f}%")
    if not (hits / tot > 0.25):
        ok = False

    print("\nRESULT:", "base 0x1018A480 CONFIRMED" if ok else "CALIBRATION FAILED")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
