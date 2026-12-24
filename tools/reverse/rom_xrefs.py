#!/usr/bin/env python3
"""Xrefs inside the *plaintext* part of the ROM container (official `ROM` file).

The official `ROM` file (flash 0xB000..0x10B5C4, VA 0x1000B000..0x1010B5C4)
is an MTK MMM container.  Only its first ~0x54000 bytes are plain Thumb code
(drivers / L1 / low-level GDI: LCD ST7789V, EMI, RTC, UART, SD, FAT...).
From ~0x54000 it holds tables/strings (MIME registry, path table, trace
module names) and from ~0xCC000..0xEC000 high-entropy data.  The rest of the
ROM code is compressed/encrypted and is NOT decoded by this script.

Usage:
  python tools/reverse/rom_xrefs.py "LCD_EnterSleep_ST7789V"
  python tools/reverse/rom_xrefs.py 0x10100695            # "vxp"
  python tools/reverse/rom_xrefs.py --strings "ST7789"
"""
from __future__ import annotations

import argparse
import os
import re
import struct
import sys

import alice
from alice import ALICE_BASE, ROM_FLASH_OFF, ROM_LEN, ROM_VA_HI, ROM_VA_LO

PLAINTEXT_END = 0x54000   # ROM file offsets >= this are not plaintext code


def rom_path() -> str:
    d = os.path.join(alice.REPO, "firmware", "x10i_v1.0")
    for s in os.listdir(d):
        p = os.path.join(d, s)
        if os.path.isdir(p) and os.path.exists(os.path.join(p, "ROM")):
            return os.path.join(p, "ROM")
    raise FileNotFoundError("official ROM file not found under firmware/x10i_v1.0")


def load_rom() -> bytes:
    with open(rom_path(), "rb") as f:
        b = f.read()
    assert len(b) == ROM_LEN, (len(b), ROM_LEN)
    return b


def xrefs(rom: bytes, lo: int, hi: int, code_end: int = PLAINTEXT_END):
    res = []
    for off in range(0, min(code_end, len(rom)) - 4, 2):
        va = ROM_VA_LO + off
        h = struct.unpack_from("<H", rom, off)[0]
        if (h & 0xF800) == 0xA000:  # adr rX, =...
            t = ((va + 4) & ~3) + (h & 0xFF) * 4
            if lo <= t < hi:
                res.append(("adr", va, t))
        if (h & 0xF800) == 0x4800:  # ldr rX, [pc, #imm]
            t = ((va + 4) & ~3) + (h & 0xFF) * 4
            if 0 <= t - ROM_VA_LO <= len(rom) - 4:
                w = struct.unpack_from("<I", rom, t - ROM_VA_LO)[0]
                if lo <= w < hi:
                    res.append(("ldrlit", va, w))
        if h == 0xF8DF:  # ldr.w literal
            h2 = struct.unpack_from("<H", rom, off + 2)[0]
            if (h2 & 0xF000) == 0xF000:
                t = ((va + 4) & ~3) + (h2 & 0xFFF)
                if 0 <= t - ROM_VA_LO <= len(rom) - 4:
                    w = struct.unpack_from("<I", rom, t - ROM_VA_LO)[0]
                    if lo <= w < hi:
                        res.append(("ldrlit.w", va, w))
    return res


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("target", nargs="?", help='literal string or VA (0x...)')
    ap.add_argument("--strings", default=None, help="regex: list ROM strings (all regions)")
    ap.add_argument("--len", type=int, default=0)
    a = ap.parse_args(argv)
    rom = load_rom()
    if a.strings:
        rx = re.compile(a.strings.encode("latin-1"), re.I)
        for m in re.finditer(rb"[ -~]{4,}", rom):
            if rx.search(m.group()):
                print(f"{m.start():#08x}  {ROM_VA_LO + m.start():#010x}  {m.group().decode('latin-1')[:110]!r}")
        return 0
    if not a.target:
        ap.error("need target or --strings")
    if a.target.startswith("0x"):
        lo = int(a.target, 16)
        hi = lo + (a.len or 1)
        label = f"VA {lo:#x}"
    else:
        hits = [m.start() for m in re.finditer(re.escape(a.target.encode("latin-1")), rom)]
        print(f'"{a.target}": {len(hits)} occurrence(s): ' + ", ".join(f"{ROM_VA_LO + h:#010x}" for h in hits[:8]))
        lo = ROM_VA_LO + hits[0] if hits else 0
        hi = lo + len(a.target)
        label = f'"{a.target}"'
    print(f"plaintext-ROVA xrefs to {label}:")
    res = xrefs(rom, lo, hi)
    for m, site, val in res:
        print(f"  {m:<8} site {site:#010x} (flash {site - alice.XIP_BASE:#x}, ROM off {site - ROM_VA_LO:#x}) -> {val:#010x}")
    if not res:
        print("  (none)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
