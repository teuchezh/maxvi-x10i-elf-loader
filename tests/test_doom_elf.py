"""Doom ELF: build check and loader validation in the Unicorn emulator.

Builds build/phone/doom.elf with tools/build_doom.py if it is missing or
older than its sources, then feeds it to the real loader core's
emu_validate() (same path as the launcher menu before running an app).
The full Doom run is not attempted here: it needs doom1.wad on the phone.
"""
import os
import subprocess
import sys

import pytest
from unicorn import UC_PROT_ALL

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tests"))
import emu  # noqa: E402

DOOM_ELF = os.path.join(ROOT, "build", "phone", "doom.elf")
BUILD_DOOM = os.path.join(ROOT, "tools", "build_doom.py")
ELF_LIMIT = 2031616
APP_BASE = 0x00200000
APP_WINDOW = 0x00100000


def _newest_mtime(paths):
    newest = 0
    for base in paths:
        if os.path.isfile(base):
            newest = max(newest, os.path.getmtime(base))
            continue
        for dirpath, _dirs, files in os.walk(base):
            for f in files:
                newest = max(newest, os.path.getmtime(os.path.join(dirpath, f)))
    return newest


@pytest.fixture(scope="session")
def doom_elf():
    deps = [BUILD_DOOM, os.path.join(ROOT, "doom", "port"),
            os.path.join(ROOT, "doom", "doom_src"),
            os.path.join(ROOT, "sdk", "crt0", "crt0.S"),
            os.path.join(ROOT, "sdk", "ld", "app_compact.ld")]
    if not os.path.exists(DOOM_ELF) or os.path.getmtime(DOOM_ELF) < _newest_mtime(deps):
        r = subprocess.run([sys.executable, BUILD_DOOM],
                           cwd=ROOT, capture_output=True, text=True)
        if r.returncode != 0:
            raise AssertionError("build_doom.py failed:\n" + r.stdout + r.stderr)
    with open(DOOM_ELF, "rb") as f:
        return f.read()


def test_doom_elf_accepts_load_at_app_window(doom_elf):
    assert len(doom_elf) <= ELF_LIMIT
    img = emu.ElfImage(doom_elf)
    assert img.segments
    lo = min(s["vaddr"] for s in img.segments)
    hi = max(s["vaddr"] + s["memsz"] for s in img.segments)
    assert lo >= APP_BASE and hi <= APP_BASE + APP_WINDOW
    assert img.entry & 1, "entry should be Thumb"
    assert APP_BASE <= (img.entry & ~1) < hi


def validate_scaled_image(blob, load_base=APP_BASE, load_size=APP_WINDOW):
    """emu.Emulator.validate() uses a 128 KiB image buffer (IMG_SIZE) that is
    too small for Doom's 242 KiB ELF.  Map a larger buffer elsewhere in the
    32-bit address space and call the same loader core entry point."""
    e = emu.Emulator()
    buf = 0x11000000
    size = (len(blob) + 0xFFF) & ~0xFFF
    e.uc.mem_map(buf, size, UC_PROT_ALL)
    e.uc.mem_write(buf, bytes(blob))
    return e.call("emu_validate", (buf, len(blob), load_base, load_size))


def test_doom_elf_passes_loader_validate(doom_elf):
    assert emu.Emulator().loader is not None
    assert validate_scaled_image(doom_elf) == 0
