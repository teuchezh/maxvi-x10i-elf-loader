#!/usr/bin/env python3
"""build_keydisp.py - build the on-screen keypad test stage2.

Builds build/keydisp/keydisp.elf + .bin and copies the flat image to
tools/stubs/keydisp.bin.  Run on the phone with:

    python tools\\ram_boot.py COM16 --stub tools\\stubs\\usb_loader_hi.bin \\
        --stage2 tools\\stubs\\keydisp.bin --stage2-timeout 70

Shows the name of each pressed key on the real ST7789V display for 60 s,
then soft-resets the phone.
"""
import argparse
import hashlib
import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "build", "keydisp")
STUB_COPY = os.path.join(ROOT, "tools", "stubs", "keydisp.bin")
STAGE2_BASE = 0x70006800
STAGE2_LIMIT = 0x70009400          # stack top is 0x70009FF0

CFLAGS = [
    "-march=armv5te", "-mfloat-abi=soft", "-mno-unaligned-access",
    "-Os", "-ffreestanding", "-fno-builtin", "-fno-common",
    "-fno-stack-protector", "-Wall", "-Wextra", "-Werror", "-marm",
]

SOURCES = [
    os.path.join(ROOT, "tools", "stage2", "crt0_stage2.S"),
    os.path.join(ROOT, "tools", "stubs_src", "keydisp.c"),
    os.path.join(ROOT, "tools", "stage2", "lcd_x10i.c"),
    os.path.join(ROOT, "loader", "src", "mv_font8x8.c"),
]

INCLUDES = [
    os.path.join(ROOT, "tools", "stage2"),
    os.path.join(ROOT, "loader", "src"),
]


def find_gcc(explicit):
    cands = [explicit, os.environ.get("ARM_GCC"), shutil.which("arm-none-eabi-gcc")]
    import glob
    cands.append(glob.glob(os.path.join(os.environ.get("TEMP", ""), "opencode", "tools",
                                        "xpack-arm-none-eabi-gcc-*", "bin", "arm-none-eabi-gcc.exe"))[0:1])
    for c in cands:
        if not c:
            continue
        if isinstance(c, list):
            c = c[0] if c else None
        if c and (os.path.exists(c) or shutil.which(c)):
            return c
    raise SystemExit("arm-none-eabi-gcc not found: set ARM_GCC or add it to PATH")


def tool(gcc, name):
    cand = os.path.join(os.path.dirname(gcc), name + (".exe" if os.name == "nt" else ""))
    if os.path.exists(cand):
        return cand
    found = shutil.which(name)
    if not found:
        raise SystemExit("cannot find %s" % name)
    return found


def run(cmd):
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        sys.stderr.write(" ".join(cmd) + "\n" + r.stdout + r.stderr)
        raise SystemExit("build command failed")
    return r.stdout


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--gcc", default="arm-none-eabi-gcc")
    ap.add_argument("--no-copy", action="store_true")
    a = ap.parse_args()
    gcc = find_gcc(a.gcc)
    objcopy = tool(gcc, "arm-none-eabi-objcopy")
    nm = tool(gcc, "arm-none-eabi-nm")
    os.makedirs(OUT, exist_ok=True)
    elf = os.path.join(OUT, "keydisp.elf")
    out = os.path.join(OUT, "keydisp.bin")
    run([gcc] + CFLAGS + ["-ffunction-sections", "-fdata-sections"]
        + ["-I" + d for d in INCLUDES]
        + ["-T", os.path.join(ROOT, "tools", "stage2", "stage2.ld"),
           "-nostdlib", "-nostartfiles", "-Wl,--build-id=none", "-Wl,--gc-sections",
           "-Wl,-Map=" + os.path.join(OUT, "keydisp.map")]
        + SOURCES + ["-lgcc", "-o", elf])
    run([objcopy, "-O", "binary", elf, out])
    syms = {}
    for line in run([nm, elf]).splitlines():
        parts = line.split()
        if len(parts) == 3:
            try:
                syms[parts[2]] = int(parts[0], 16)
            except ValueError:
                pass
    size = os.path.getsize(out)
    bss_end = syms.get("_ebss", 0)
    print("keydisp.bin: %d bytes (0x%X) at 0x%08X, _ebss=0x%08X, stack free %d bytes"
          % (size, size, STAGE2_BASE, bss_end, 0x70009FF0 - max(STAGE2_BASE + size, bss_end)))
    if STAGE2_BASE + size > STAGE2_LIMIT or bss_end > STAGE2_LIMIT:
        raise SystemExit("keydisp does not fit below 0x%08X" % STAGE2_LIMIT)
    print("  sha256:", hashlib.sha256(open(out, "rb").read()).hexdigest())
    if not a.no_copy:
        os.makedirs(os.path.dirname(STUB_COPY), exist_ok=True)
        shutil.copyfile(out, STUB_COPY)
        print("copied ->", STUB_COPY)
    print("OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
