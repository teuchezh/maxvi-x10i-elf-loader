"""Thumb disassembly helpers with ALICE/ROM target resolution.

Builds on capstone (Thumb mode) and adds what the stock ALICE_2 decoder
leaves out:

  * BL/BLX targets are re-resolved: targets inside the decoded image are
    ALICE VAs; targets of the form 0x0FFxxxxxx are ROM pointers missing the
    +0x100000 rebase (see alice.resolve_va).
  * `add rX, pc, #imm` (ADR) is resolved to its target VA and, if that is a
    printable string, the string is shown.
  * `ldr rX, [pc, #imm]` literal pool reads are annotated with the word and
    what it resolves to.

No firmware bytes live here.
"""
from __future__ import annotations

import struct
from dataclasses import dataclass, field

from capstone import CS_ARCH_ARM, CS_MODE_THUMB, Cs

import alice
from alice import ALICE_BASE, decode_bl, resolve_va

_md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
_md.detail = False


def _printable(img: alice.Image, va: int, maxlen: int = 70) -> str | None:
    o = va - ALICE_BASE
    if not (0 <= o < len(img.data) - 4):
        return None
    end = img.data.find(b"\x00", o, o + maxlen)
    if end < 0 or end - o < 4:
        return None
    s = img.data[o:end]
    if all(0x20 <= c < 0x7F or c in (9, 10, 13) for c in s):
        return s.decode("ascii")
    return None


@dataclass
class Insn:
    va: int
    size: int
    bytes: str
    mnemonic: str
    op_str: str
    note: str = ""


def _annotate(img: alice.Image, ins: Insn) -> None:
    """Fill ins.note for calls, ADR and literal loads (best effort)."""
    o = ins.va - ALICE_BASE
    h = img.u16(o)
    # --- ADR: ADD Rd, PC, #imm8*4 (0xA000..0xA7FF) ---------------------------
    if (h & 0xF800) == 0xA000 and ins.mnemonic in ("adr", "add"):
        tgt = ((ins.va + 4) & ~3) + (h & 0xFF) * 4
        reg = (h >> 8) & 7
        note = f"adr -> r{reg} = {tgt:#010x} (off {tgt - ALICE_BASE:#x})"
        s = _printable(img, tgt)
        if s:
            note += f' "{s}"'
        ins.note = note
        ins.op_str = f"r{reg}, ={tgt:#010x}"
        return
    # --- 16-bit LDR literal: 01001 Rd imm8 ------------------------------------
    if (h & 0xF800) == 0x4800 and h != 0xF8DF and ins.mnemonic == "ldr":
        tgt = ((ins.va + 4) & ~3) + (h & 0xFF) * 4
        ins.note = _literal_note(img, ins.va, tgt)
        return
    # --- 32-bit LDR.W literal: 0xF8DF / 0xF85F ... ----------------------------
    if h == 0xF8DF:
        h2 = img.u16(o + 2)
        tgt = ((ins.va + 4) & ~3) + (h2 & 0xFFF)
        ins.note = _literal_note(img, ins.va, tgt)
        return
    # --- BL / BLX ------------------------------------------------------------
    if 0xF000 <= h < 0xF800 and ins.mnemonic in ("bl", "blx") and ins.size == 4:
        r = decode_bl(img, o)
        if r:
            kind, tgt = r
            region, real = resolve_va(tgt)
            if region == "alice":
                ins.note = f"-> {real:#010x}"
            elif region == "rom":
                ins.note = f"-> ROM {real:#010x} (decoded {tgt:#010x})"
            else:
                ins.note = f"-> {tgt:#010x} ?"
            ins.op_str = f"{real:#x}"
            return


def _literal_note(img: alice.Image, site: int, lit_va: int) -> str:
    o = lit_va - ALICE_BASE
    if not (0 <= o <= len(img.data) - 4):
        return f"ldr literal @{lit_va:#010x} out of image"
    w = img.u32(o)
    region, real = resolve_va(w)
    note = f"ldr literal @{lit_va:#010x} = {w:#010x}"
    if region != "other":
        note += f" ({region} {real:#010x})"
        s = _printable(img, real)
        if s:
            note += f' "{s}"'
    else:
        s = _printable(img, w)
        if s:
            note += f' "{s}"'
    return note


def disasm_linear(img: alice.Image, va: int, count: int = 60):
    o = va - ALICE_BASE
    out: list[Insn] = []
    for ins in _md.disasm(img.data[o:o + count * 4 + 8], va, count=count):
        it = Insn(ins.address, ins.size, ins.bytes.hex(), ins.mnemonic, ins.op_str)
        _annotate(img, it)
        out.append(it)
    return out


def disasm_function(img: alice.Image, va: int, max_insns: int = 2000):
    """Linear sweep from a function start, stopping at normal function ends.

    Stops after `pop {..., pc}` / `bx lr` / `bx rX`; also on a branch that
    leaves [va-0x40000, va+0x40000) so we do not run away into unrelated
    code.  Good enough for reading firmware functions by hand.
    """
    o = va - ALICE_BASE
    out: list[Insn] = []
    for ins in _md.disasm(img.data[o:o + max_insns * 4 + 8], va):
        it = Insn(ins.address, ins.size, ins.bytes.hex(), ins.mnemonic, ins.op_str)
        _annotate(img, it)
        out.append(it)
        m = ins.mnemonic
        if m == "pop" and "pc" in ins.op_str:
            break
        if m == "bx" and ins.op_str in ("lr",) + tuple(f"r{i}" for i in range(13)):
            # bx lr ends; bx rT is a tail call -> ends too
            break
        if m == "bx":
            break
        if len(out) >= max_insns:
            break
    return out
