"""MAXVI X10i (MAXVI_X10i V1.0, MT6261D) ALICE_2 image helper.

Shared constants and address-translation helpers for the static-reverse
scripts in tools/reverse/.  MIT licensed; no firmware bytes are stored here.

Image geometry (see docs/reverse/x10i-firmware-map.md):

  * `firmware/x10i_alice_decoded.bin` is the ALICE_2 payload of VIVA
    (VIVA offset 0x7EA94, header `ALICE_2`; base = 0x1018A480).
  * The decoded image is 0x261400 bytes and is addressed 1:1 from
    0x1018A480 .. 0x103EB880 (XIP window 0x10000000 + flash offset).
  * The ROM part of the flash (flash 0xB000..0x10B5C4, i.e. the official
    `ROM` file) sits at 0x1000B000 .. 0x1010B5C4.  It is a separate,
    compressed container (MMM); its bytes are NOT part of the decoded
    image.
  * BL/BLX targets and literal pointers that point into ROM were written
    by the ALICE relocator WITHOUT the +0x100000 rebase: a ROM target T
    appears as T - 0x100000 (e.g. a decoded 0x0FFDA4BE is ROM 0x100DA4BE).

Use `resolve_va()` for every pointer/target found in the decoded image
before deciding what it points to.
"""
from __future__ import annotations

import os
import struct
import sys

# --- geometry ---------------------------------------------------------------
ALICE_BASE = 0x1018A480
ALICE_SIZE = 0x261400
ALICE_END = ALICE_BASE + ALICE_SIZE  # 0x103EB880

XIP_BASE = 0x10000000
VIVA_FLASH_OFF = 0x10B9C4          # flash offset of the VIVA file
VIVA_LEN = 0x26AB88
ALICE_IN_VIVA = 0x7EA94            # "ALICE_2" header offset inside VIVA
ALICE_FLASH_OFF = VIVA_FLASH_OFF + ALICE_IN_VIVA  # 0x18A458

ROM_FLASH_OFF = 0xB000
ROM_VA_LO = XIP_BASE + ROM_FLASH_OFF   # 0x1000B000
ROM_LEN = 0x1005C4
ROM_VA_HI = ROM_VA_LO + ROM_LEN        # 0x1010B5C4
ROM_REBASE = 0x100000                  # decoded ROM ptr + this = real ROM VA

# Where the decoded image lives (not tracked by git: .gitignore has *.bin).
_HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(_HERE, "..", ".."))
DEFAULT_IMAGE = os.path.join(REPO, "firmware", "x10i_alice_decoded.bin")
DEFAULT_FLASH = os.path.join(REPO, "firmware", "flash_original_4mb.bin")


class Image:
    def __init__(self, path: str | None = None):
        self.path = path or DEFAULT_IMAGE
        with open(self.path, "rb") as f:
            self.data: bytes = f.read()
        if len(self.data) < ALICE_SIZE:
            raise ValueError(f"{self.path}: expected {ALICE_SIZE:#x} bytes, got {len(self.data):#x}")

    # --- address translation -------------------------------------------------
    def off2va(self, off: int) -> int:
        if not 0 <= off <= len(self.data):
            raise ValueError(f"offset {off:#x} outside image")
        return ALICE_BASE + off

    def va2off(self, va: int) -> int:
        off = va - ALICE_BASE
        if not 0 <= off < len(self.data):
            raise ValueError(f"VA {va:#x} outside ALICE image")
        return off

    def in_alice(self, va: int) -> bool:
        return ALICE_BASE <= va < ALICE_BASE + len(self.data)

    # --- raw access ------------------------------------------------------------
    def u16(self, off: int) -> int:
        return struct.unpack_from("<H", self.data, off)[0]

    def u32(self, off: int) -> int:
        return struct.unpack_from("<I", self.data, off)[0]

    def s32(self, off: int) -> int:
        return struct.unpack_from("<i", self.data, off)[0]

    def cstring(self, off: int, maxlen: int = 200) -> str:
        end = self.data.find(b"\x00", off, off + maxlen)
        if end < 0:
            end = min(len(self.data), off + maxlen)
        return self.data[off:end].decode("latin-1")

    def read_at(self, va: int, n: int = 16) -> bytes:
        """Bytes at an ALICE VA (clipped).  Returns b'' if not in ALICE."""
        if not self.in_alice(va):
            return b""
        off = va - ALICE_BASE
        return self.data[off:off + n]


def resolve_va(va: int) -> tuple[str, int]:
    """Classify a pointer/branch value found in the decoded ALICE image.

    Returns (region, real_va):
      alice  - real_va is the VA inside the decoded ALICE image
      rom    - real_va is the VA inside the ROM container (0x1000B000..)
      rom?   - looks like an ALICE-relocated ROM pointer (va+0x100000 is in ROM)
      other  - not understood (low address, RAM, etc.)
    """
    va &= 0xFFFFFFFF
    if ALICE_BASE <= va < ALICE_BASE + ALICE_SIZE:
        return ("alice", va)
    if ROM_VA_LO <= va < ROM_VA_HI:
        return ("rom", va)
    # ALICE relocator left ROM pointers un-rebased: they appear 0x100000 low
    # (0x0FFxxxxxx, i.e. just below the 0x10000000 XIP window).
    r = va + ROM_REBASE
    if 0x0F000000 <= va < 0x10000000 and ROM_VA_LO <= r < ROM_VA_HI:
        return ("rom", r)
    if 0x0F000000 <= va < 0x10000000 and ALICE_BASE <= r < ALICE_END:
        # wrapped ALICE pointer (rare; same shift)
        return ("alice", r)
    return ("other", va)


def decode_bl(img: "Image", off: int):
    """Decode a Thumb BL/BLX at byte offset `off` (raw image bytes).

    Returns (kind, target_va) with target = va + 4 + imm (BLX: low bit
    ignored), or None when the two halfwords are not a BL/BLX encoding.
    """
    h1 = img.u16(off)
    h2 = img.u16(off + 2)
    # BL : h1=11110 S imm10, h2=11 J1 1 J2 imm11   (h2 & 0xD000 == 0xD000)
    # BLX: h1=11110 S imm10, h2=11 J1 0 J2 imm10L 0 (h2 & 0xF800 == 0xE800)
    is_blx = (h2 & 0xF800) == 0xE800
    if not is_blx and (h2 & 0xF800) != 0xF800:
        return None
    s = (h1 >> 10) & 1
    imm10 = h1 & 0x3FF
    j1 = (h2 >> 13) & 1
    j2 = (h2 >> 11) & 1
    i1 = 1 - (j1 ^ s)
    i2 = 1 - (j2 ^ s)
    low = ((h2 & 0x7FE) << 1) if is_blx else ((h2 & 0x7FF) << 1)
    imm = (s << 24) | (i1 << 23) | (i2 << 22) | (imm10 << 12) | low
    if s:
        imm -= 0x2000000
    target = (ALICE_BASE + off + 4 + imm) & 0xFFFFFFFF
    if is_blx:
        target &= ~3  # BLX immediate target is word aligned (ARM state entry)
    return ("blx" if is_blx else "bl", target)


def add_parser_common(p):
    p.add_argument("--image", default=None, help="path to decoded ALICE image")
