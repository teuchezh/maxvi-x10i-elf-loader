#!/usr/bin/env python3
"""build_sdlist.py - build tools/stubs/sdlist.bin (SD + FAT read-only test).

Compiles crt0_stage2.S + tools/stubs_src/sdlist.c + tools/stage2/sd_x10i.c +
tools/stage2/fat_ro.c with the flat stage2 linker script and copies the binary
to tools/stubs/sdlist.bin.  Checks:
  - image <= 0x4200 bytes (loaded at 0x70006800; stage2 stack top is 0x7000AFF0);
  - stack left below 0x7000AFF0 >= 2 KiB.

Run on the phone (card inserted, host must read the output):
    python tools\\ram_boot.py COM16 --stub tools\\stubs\\usb_loader_hi.bin ^
        --stage2 tools\\stubs\\sdlist.bin --stage2-timeout 40
"""
import argparse
import glob
import hashlib
import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT_DIR = os.path.join(ROOT, "build", "sdlist")
STUB_COPY = os.path.join(ROOT, "tools", "stubs", "sdlist.bin")
STAGE2_BASE = 0x70006800
STAGE2_LIMIT = 0x7000AFF0          # stack top used by crt0_stage2.S
STACK_TOP = 0x7000AFF0
MAX_SIZE = 0x4200                  # 16.5 KiB image (room for LFN-enabled FAT)
MIN_STACK = 0x800                  # keep >= 2 KiB below STACK_TOP

CFLAGS = [
    "-march=armv5te", "-mfloat-abi=soft", "-mno-unaligned-access",
    "-Os", "-ffreestanding", "-fno-builtin", "-fno-common",
    "-fno-stack-protector", "-Wall", "-Wextra", "-Werror", "-marm",
]

SOURCES = [
    os.path.join(ROOT, "tools", "stage2", "crt0_stage2.S"),
    os.path.join(ROOT, "tools", "stubs_src", "sdlist.c"),
    os.path.join(ROOT, "tools", "stage2", "sd_x10i.c"),
    os.path.join(ROOT, "tools", "stage2", "fat_ro.c"),
]

INCLUDES = [
    os.path.join(ROOT, "tools", "stage2"),
]


def find_gcc(explicit):
    cands = [explicit, os.environ.get("ARM_GCC"), shutil.which("arm-none-eabi-gcc")]
    cands.append(glob.glob(os.path.join(os.environ.get("TEMP", ""), "opencode", "tools",
                                        "xpack-arm-none-eabi-gcc-*", "bin",
                                        "arm-none-eabi-gcc.exe"))[0:1])
    for c in cands:
        if not c:
            continue
        if isinstance(c, list):
            c = c[0] if c else None
        if c and (os.path.exists(c) or shutil.which(c)):
            return c
    raise SystemExit("arm-none-eabi-gcc not found: set ARM_GCC, pass --gcc or add it to PATH")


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
    os.makedirs(OUT_DIR, exist_ok=True)
    elf = os.path.join(OUT_DIR, "sdlist.elf")
    out = os.path.join(OUT_DIR, "sdlist.bin")
    run([gcc] + CFLAGS + ["-ffunction-sections", "-fdata-sections"]
        + ["-I" + d for d in INCLUDES]
        + ["-T", os.path.join(ROOT, "tools", "stage2", "stage2.ld"),
           "-nostdlib", "-nostartfiles", "-Wl,--build-id=none", "-Wl,--gc-sections",
           "-Wl,-Map=" + os.path.join(OUT_DIR, "sdlist.map")]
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
    top = max(STAGE2_BASE + size, bss_end)
    print("sdlist.bin: %d bytes (0x%X) at 0x%08X, _ebss=0x%08X, stack free %d bytes"
          % (size, size, STAGE2_BASE, bss_end, STACK_TOP - top))
    if size == 0 or size > MAX_SIZE:
        raise SystemExit("sdlist image does not fit: %d bytes > %d (0x%X)" % (size, MAX_SIZE, MAX_SIZE))
    if STAGE2_BASE + size > STAGE2_LIMIT:
        raise SystemExit("sdlist image crosses 0x%08X" % STAGE2_LIMIT)
    if bss_end > STACK_TOP - MIN_STACK:
        raise SystemExit("sdlist .bss ends at 0x%08X: less than %d bytes of stack left"
                         % (bss_end, MIN_STACK))
    print("  sha256:", hashlib.sha256(open(out, "rb").read()).hexdigest())
    if not a.no_copy:
        os.makedirs(os.path.dirname(STUB_COPY), exist_ok=True)
        shutil.copyfile(out, STUB_COPY)
        print("copied ->", STUB_COPY)
    print("OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
