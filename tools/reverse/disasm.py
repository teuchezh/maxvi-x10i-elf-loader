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
import struct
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
    if v < 0x1000000:  # treat small numbers as ALICE file offsets
        v += ALICE_BASE
    return v


def disasm_rom(rom: bytes, va: int, count: int) -> None:
    """Plaintext ROM disassembly (first 0x54000 bytes), adr/literal resolved."""
    from capstone import Cs, CS_ARCH_ARM, CS_MODE_THUMB
    from alice import ROM_VA_LO
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    o = va - ROM_VA_LO
    if not (0 <= o < 0x54000):
        print(f"VA {va:#x} is not in the plaintext ROM code region "
              f"(0x{ROM_VA_LO:x}..0x{ROM_VA_LO + 0x54000:x})", file=sys.stderr)
        return
    print(f"; ROM plaintext VA {va:#010x}  ROM file offset {o:#x}")

    def rom_s(off):
        e = rom.find(b"\x00", off, off + 80)
        if e < 0 or e == off:
            return None
        t = rom[off:e]
        return t.decode("ascii") if all(0x20 <= c < 0x7F for c in t) else None

    n = 0
    for ins in md.disasm(rom[o:o + count * 4 + 8], va):
        line = f"{ins.address:08x}  {ins.bytes.hex():<8}  {ins.mnemonic:<8} {ins.op_str}"
        h = struct.unpack_from("<H", rom, ins.address - ROM_VA_LO)[0] if 0 <= ins.address - ROM_VA_LO < len(rom) - 2 else 0
        note = ""
        if (h & 0xF800) == 0xA000 and ins.mnemonic in ("adr", "add"):
            t = ((ins.address + 4) & ~3) + (h & 0xFF) * 4
            note = f"adr -> {t:#010x}"
            s = rom_s(t - ROM_VA_LO) if ROM_VA_LO <= t < ROM_VA_LO + len(rom) else None
            if s:
                note += f' "{s[:60]}"'
        elif (h & 0xF800) == 0x4800 and ins.mnemonic == "ldr":
            t = ((ins.address + 4) & ~3) + (h & 0xFF) * 4
            if 0 <= t - ROM_VA_LO <= len(rom) - 4:
                w = struct.unpack_from("<I", rom, t - ROM_VA_LO)[0]
                note = f"lit@{t:#010x} = {w:#010x}"
                s = rom_s(w - ROM_VA_LO) if ROM_VA_LO <= w < ROM_VA_LO + len(rom) else None
                if s:
                    note += f' "{s[:50]}"'
        if note:
            line += f"    ; {note}"
        print(line)
        n += 1
        if n >= count:
            break


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("addr", help="VA (0x103c43a0), file offset (off=0x239f20) or small offset")
    ap.add_argument("-n", "--count", type=int, default=80)
    ap.add_argument("--func", action="store_true", help="stop at function end (pop pc / bx)")
    ap.add_argument("--all", action="store_true", help="ignore function end markers, print -n insns")
    ap.add_argument("--image", default=None)
    ap.add_argument("--rom", action="store_true", help="disassemble plaintext ROM region (0x1000B000..)")
    a = ap.parse_args(argv)
    img = Image(a.image)
    va = parse_addr(a.addr)
    if a.rom:
        import rom_xrefs
        disasm_rom(rom_xrefs.load_rom(), va, a.count)
        return 0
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
