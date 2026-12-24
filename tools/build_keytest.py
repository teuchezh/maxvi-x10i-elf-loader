#!/usr/bin/env python3
"""build_keytest.py - build tools/stubs/keytest.bin (keypad register probe stage2).

Compiles tools/stage2/crt0_stage2.S + tools/stubs_src/keytest.c with the same
flags/linker script as the other C stage2 images and writes the flat binary
to tools/stubs/keytest.bin (linked at 0x70006800, must fit 0x2800 bytes up to
0x70009000; .bss must also end below 0x70009000 because the stack starts
at 0x70009000..0x70009FF0).

Usage:
    python tools/build_keytest.py [--gcc path/to/arm-none-eabi-gcc]

Run on the phone:
    python tools\\ram_boot.py COM16 --stub tools\\stubs\\usb_loader_hi.bin ^
        --stage2 tools\\stubs\\keytest.bin --stage2-timeout 40
"""
import argparse
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
SRC = os.path.join(HERE, "stubs_src", "keytest.c")
CRT0 = os.path.join(HERE, "stage2", "crt0_stage2.S")
LDSCRIPT = os.path.join(HERE, "stage2", "stage2.ld")
OUT = os.path.join(HERE, "stubs", "keytest.bin")
BUILD = os.path.join(ROOT, "build", "stubs")

STAGE2_BASE = 0x70006800
STAGE2_LIMIT = 0x70009000
MAX_SIZE = STAGE2_LIMIT - STAGE2_BASE   # 0x2800 = 10 KiB

CFLAGS = [
    "-march=armv5te", "-marm", "-mfloat-abi=soft", "-mno-unaligned-access",
    "-Os", "-ffreestanding", "-fno-builtin", "-fno-common",
    "-fno-stack-protector", "-Wall", "-Wextra", "-Werror",
]


def tool(gcc, name):
    d = os.path.dirname(gcc)
    cand = os.path.join(d, name + (".exe" if os.name == "nt" else ""))
    if os.path.exists(cand):
        return cand
    found = shutil.which(name)
    if not found:
        raise SystemExit("cannot find %s (pass --gcc)" % name)
    return found


def run(cmd):
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        sys.stderr.write("+ " + " ".join(cmd) + "\n" + r.stdout + r.stderr)
        raise SystemExit("build command failed")
    return r.stdout


def symbols(gcc, path):
    out = run([tool(gcc, "arm-none-eabi-nm"), path])
    syms = {}
    for line in out.splitlines():
        parts = line.split()
        if len(parts) == 3:
            try:
                syms[parts[2]] = int(parts[0], 16)
            except ValueError:
                pass
    return syms


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--gcc", default=os.environ.get("ARM_GCC", "arm-none-eabi-gcc"))
    a = ap.parse_args()
    gcc = shutil.which(a.gcc) or a.gcc
    if not os.path.exists(gcc) and not shutil.which(gcc):
        raise SystemExit("arm-none-eabi-gcc not found: set ARM_GCC or pass --gcc")

    os.makedirs(BUILD, exist_ok=True)
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    elf = os.path.join(BUILD, "keytest.elf")
    run([gcc] + CFLAGS + [
        "-T", LDSCRIPT, "-nostdlib", "-nostartfiles", "-Wl,--build-id=none",
        "-Wl,-Map=" + os.path.join(BUILD, "keytest.map"),
    ] + [CRT0, SRC, "-lgcc", "-o", elf])
    run([tool(gcc, "arm-none-eabi-objcopy"), "-O", "binary", elf, OUT])

    syms = symbols(gcc, elf)
    size = os.path.getsize(OUT)
    bss_end = syms.get("_ebss", 0)
    print("built %s: %d bytes (0x%X) at 0x%08X, _ebss=0x%08X"
          % (OUT, size, size, STAGE2_BASE, bss_end))
    if size == 0 or size > MAX_SIZE:
        raise SystemExit("stage2 image does not fit: %d bytes > %d (0x%X)" % (size, MAX_SIZE, MAX_SIZE))
    if bss_end > STAGE2_LIMIT:
        raise SystemExit("stage2 .bss ends at 0x%08X, above 0x%08X" % (bss_end, STAGE2_LIMIT))
    print("  free before 0x%08X: %d bytes" % (STAGE2_LIMIT, STAGE2_LIMIT - max(STAGE2_BASE + size, bss_end)))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
