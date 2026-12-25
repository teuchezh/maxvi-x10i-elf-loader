#!/usr/bin/env python3
"""build_display_test.py - build the on-phone ST7789V display test stage2.

Outputs:
  build/display/display_test.elf   (linked at 0x70006800, SRAM)
  build/display/display_test.bin   (flat image uploaded by usb_loader_hi.bin)
  build/display/display_test.map   (linker map)
  tools/stubs/display_test.bin     (copy for convenience)

Sources:
  tools/stage2/crt0_stage2.S
  tools/stubs_src/display_test.c
  tools/stage2/lcd_x10i.c
  loader/src/mv_font8x8.c

Run on the phone:
  python tools\\ram_boot.py COM16 --stub tools\\stubs\\usb_loader_hi.bin \\
      --stage2 tools\\stubs\\display_test.bin --stage2-timeout 20

The image must fit 0x70006800..0x70009000 (10 KiB, 0x2800 bytes) including
.bss (the stack starts at 0x70009000 and grows down from 0x70009FF0).
This script uses ARM_GCC (path to arm-none-eabi-gcc) or arm-none-eabi-gcc on
PATH.  It does not modify build_stubs.py / build_phone_stage2.py.
"""
import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
OUT = os.path.join(ROOT, "build", "display")
STUB_COPY = os.path.join(HERE, "stubs", "display_test.bin")
FONT_SRC = os.path.join(ROOT, "loader", "src", "mv_font8x8.c")

STAGE2_BASE = 0x70006800
STAGE2_LIMIT = 0x70009000            # stack at 0x70009000..0x70009FF0
MAX_SIZE = 0x2800                    # 10 KiB
FONT_SYMBOL = "mv_font8x8"
FONT_BYTES = 96 * 8

CFLAGS = [
    "-march=armv5te", "-mfloat-abi=soft", "-mno-unaligned-access",
    "-Os", "-ffreestanding", "-fno-builtin", "-fno-common",
    "-fno-stack-protector", "-Wall", "-Wextra", "-Werror", "-marm",
]

SOURCES = [
    os.path.join(ROOT, "tools", "stage2", "crt0_stage2.S"),
    os.path.join(ROOT, "tools", "stubs_src", "display_test.c"),
    os.path.join(ROOT, "tools", "stage2", "lcd_x10i.c"),
    os.path.join(ROOT, "loader", "src", "mv_font8x8.c"),
]

INCLUDES = [
    os.path.join(ROOT, "tools", "stage2"),
    os.path.join(ROOT, "loader", "src"),
]


def find_gcc():
    g = os.environ.get("ARM_GCC") or shutil.which("arm-none-eabi-gcc")
    if not g:
        raise SystemExit("arm-none-eabi-gcc not found: set ARM_GCC or add it to PATH")
    return g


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
    if r.stderr.strip():
        sys.stderr.write(r.stderr)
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


def font_bytes_from_source(path):
    src = open(path, "r", encoding="utf-8", errors="replace").read()
    rows = re.findall(r"\{\s*(0x[0-9A-Fa-f]{2}(?:\s*,\s*0x[0-9A-Fa-f]{2}){7})\s*\}", src)
    data = bytearray()
    for row in rows:
        data.extend(int(x, 16) for x in row.split(","))
    if len(data) != FONT_BYTES:
        raise SystemExit("font parse: got %d bytes, expected %d (%s)" % (len(data), FONT_BYTES, path))
    return bytes(data)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--gcc", default=os.environ.get("ARM_GCC", "arm-none-eabi-gcc"))
    ap.add_argument("--no-copy", action="store_true", help="do not copy to tools/stubs/display_test.bin")
    ap.add_argument("-D", dest="defines", action="append", default=[],
                    help="extra preprocessor define passed to gcc (e.g. -D LCD_X10I_SIF_3WIRE=1)")
    a = ap.parse_args()

    gcc = shutil.which(a.gcc) or a.gcc
    if not os.path.exists(gcc):
        # fall back to the xPack toolchain unpacked next to the session temp dir
        import glob
        for pat in (
            os.path.join(os.environ.get("TEMP", ""), "opencode", "tools",
                         "xpack-arm-none-eabi-gcc-*", "bin", "arm-none-eabi-gcc.exe"),
            os.path.join(os.environ.get("LOCALAPPDATA", ""), "Temp", "opencode", "tools",
                         "xpack-arm-none-eabi-gcc-*", "bin", "arm-none-eabi-gcc.exe"),
        ):
            hits = glob.glob(pat)
            if hits:
                gcc = hits[0]
                break
    if not os.path.exists(gcc):
        raise SystemExit("gcc not found: %s\n  set it first:  $env:ARM_GCC = \"C:\\Users\\teuch\\AppData\\Local\\Temp\\opencode\\tools\\xpack-arm-none-eabi-gcc-15.2.1-1.1\\bin\\arm-none-eabi-gcc.exe\"" % gcc)
    os.makedirs(OUT, exist_ok=True)
    os.makedirs(os.path.dirname(STUB_COPY), exist_ok=True)

    elf = os.path.join(OUT, "display_test.elf")
    out = os.path.join(OUT, "display_test.bin")
    mapfile = os.path.join(OUT, "display_test.map")

    cmd = ([gcc] + CFLAGS + ["-I" + p for p in INCLUDES] +
           ["-D" + d for d in a.defines] +
           ["-T", os.path.join(ROOT, "tools", "stage2", "stage2.ld"),
            "-nostdlib", "-nostartfiles", "-Wl,--build-id=none",
            "-Wl,-Map=" + mapfile] +
           SOURCES + ["-lgcc", "-o", elf])
    run(cmd)
    run([tool(gcc, "arm-none-eabi-objcopy"), "-O", "binary", elf, out])

    blob = open(out, "rb").read()
    size = len(blob)
    syms = symbols(gcc, elf)
    ebss = syms.get("_ebss", 0)
    image_end = syms.get("_image_end", 0)
    bss_used = max(0, ebss - (STAGE2_BASE + size))
    sha = hashlib.sha256(blob).hexdigest()

    print("display_test.bin: %d bytes (0x%X), linked at 0x%08X" % (size, size, STAGE2_BASE))
    print("  _image_end=0x%08X  _ebss=0x%08X  (BSS %d bytes)" % (image_end, ebss, bss_used))
    print("  load range 0x%08X..0x%08X, limit 0x%08X (stack at 0x70009000)" %
          (STAGE2_BASE, STAGE2_BASE + size, STAGE2_LIMIT))
    print("  free before stack: %d bytes" % (STAGE2_LIMIT - max(STAGE2_BASE + size, ebss, image_end)))
    print("  sha256: %s" % sha)

    if size > MAX_SIZE:
        raise SystemExit("display_test.bin is %d bytes > %d (10 KiB stage2 limit)" % (size, MAX_SIZE))
    if STAGE2_BASE + size > STAGE2_LIMIT or ebss > STAGE2_LIMIT or image_end > STAGE2_LIMIT:
        raise SystemExit("display_test does not fit 0x%08X..0x%08X (size 0x%X, _ebss 0x%X)" %
                         (STAGE2_BASE, STAGE2_LIMIT, size, ebss))

    # Verify that the 8x8 font made it into the flat binary intact
    # (a literal table was once truncated in an earlier stage2 build).
    font = font_bytes_from_source(FONT_SRC)
    font_va = syms.get(FONT_SYMBOL)
    if font_va is None:
        raise SystemExit("symbol %s not found in ELF" % FONT_SYMBOL)
    off = font_va - STAGE2_BASE
    got = blob[off:off + FONT_BYTES]
    if got != font:
        raise SystemExit("font bytes in binary do not match %s (at 0x%08X, file offset 0x%X)" %
                         (FONT_SRC, font_va, off))
    print("  font: %s at 0x%08X (%d bytes) matches loader/src/mv_font8x8.c" %
          (FONT_SYMBOL, font_va, FONT_BYTES))

    if not a.no_copy:
        shutil.copyfile(out, STUB_COPY)
        print("copied -> %s" % STUB_COPY)
    print("OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
