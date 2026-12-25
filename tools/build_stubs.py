#!/usr/bin/env python3
"""build_stubs.py - rebuild the small ARM stubs that are uploaded to RAM.

Currently builds third_party/fernly6261_stage1 (BSD-2-Clause, Sean Cross /
theverygaming/fernly6261) into tools/stubs/stage1_fernly.bin.

The stage1 stub is linked at 0x70009000 (on-chip SRAM).  It takes over the
USB serial endpoint from the BootROM, prints

    Fernly stage 1 loader for 6261
    Write four bytes of program size, then write program data...
    >

and then waits for a 4-byte little-endian size and that many bytes of stage 2
(loaded at 0x70000000) which it jumps to.  Nothing is written to flash.

Requires arm-none-eabi-gcc on PATH (or --gcc / ARM_GCC) and arm-none-eabi-ld
/ objcopy next to it.
"""
import argparse
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
SRC = os.path.join(ROOT, "third_party", "fernly6261_stage1")
OUT = os.path.join(HERE, "stubs", "stage1_fernly.bin")
BUILD = os.path.join(ROOT, "build", "stubs")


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
    print("+", " ".join('"%s"' % c if " " in c else c for c in cmd))
    r = subprocess.run(cmd)
    if r.returncode != 0:
        raise SystemExit("command failed: %s" % cmd[0])


def build_stage1(gcc):
    gcc = shutil.which(gcc) or gcc
    ld = tool(gcc, "arm-none-eabi-ld")
    objcopy = tool(gcc, "arm-none-eabi-objcopy")
    os.makedirs(BUILD, exist_ok=True)
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    cflags = ["-march=armv5te", "-mfloat-abi=soft", "-Os", "-I" + os.path.join(SRC, "include"),
              "-marm", "-fno-stack-protector", "-ffreestanding"]
    objs = []
    for name in ("start.S", "stage1.c", "serial.c", "vectors.c"):
        obj = os.path.join(BUILD, name + ".o")
        run([gcc] + cflags + ["-c", os.path.join(SRC, name), "-o", obj])
        objs.append(obj)
    libgcc = subprocess.check_output([gcc, "-print-libgcc-file-name"]).decode().strip()
    elf = os.path.join(BUILD, "stage1_fernly.elf")
    run([ld, "--nostdlib", "-T", os.path.join(SRC, "stage1.ld"), "--entry=reset_handler",
         "-o", elf] + objs + [libgcc])
    run([objcopy, "-S", "-O", "binary", elf, OUT])
    size = os.path.getsize(OUT)
    print("built %s (%d bytes)" % (OUT, size))
    if not (4096 < size < 8192):
        raise SystemExit("unexpected stage1 size: %d" % size)
    return 0


def build_reset_probe(gcc):
    gcc = shutil.which(gcc) or gcc
    ld = tool(gcc, "arm-none-eabi-ld")
    objcopy = tool(gcc, "arm-none-eabi-objcopy")
    os.makedirs(BUILD, exist_ok=True)
    src = os.path.join(HERE, "stubs_src", "reset_probe.S")
    obj = os.path.join(BUILD, "reset_probe.o")
    elf = os.path.join(BUILD, "reset_probe.elf")
    out = os.path.join(HERE, "stubs", "reset_probe.bin")
    run([gcc, "-march=armv5te", "-marm", "-c", src, "-o", obj])
    run([ld, "-Ttext=0x70009000", "--entry=_start", "-o", elf, obj])
    run([objcopy, "-O", "binary", elf, out])
    size = os.path.getsize(out)
    print("built %s (%d bytes)" % (out, size))
    if not (8 <= size <= 64):
        raise SystemExit("unexpected reset probe size: %d" % size)
    return 0


def build_bootrom_dump_stub(gcc):
    """Fernly's dump-rom-usb.S: prints 0xFFF00000..0xFFF08800 as hex lines
    through the BootROM's own USB output functions and reboots."""
    gcc = shutil.which(gcc) or gcc
    ld = tool(gcc, "arm-none-eabi-ld")
    objcopy = tool(gcc, "arm-none-eabi-objcopy")
    os.makedirs(BUILD, exist_ok=True)
    src = os.path.join(SRC, "dump-rom-usb.S")
    obj = os.path.join(BUILD, "dump-rom-usb.o")
    elf = os.path.join(BUILD, "dump-rom-usb.elf")
    out = os.path.join(HERE, "stubs", "dump_bootrom_stub.bin")
    run([gcc, "-march=armv5te", "-marm", "-c", src, "-o", obj])
    run([ld, "-Ttext=0x70009000", "--entry=_start", "-o", elf, obj])
    run([objcopy, "-O", "binary", elf, out])
    size = os.path.getsize(out)
    print("built %s (%d bytes)" % (out, size))
    if size != 240:
        raise SystemExit("unexpected dump-rom stub size: %d (expected 240)" % size)
    return 0


def build_usb_loader_stub(gcc):
    """Fernly usb-loader.S: prints a banner through the BootROM's own USB
    functions, reads 4-byte size + program to 0x70006000 and jumps there."""
    gcc = shutil.which(gcc) or gcc
    objcopy = tool(gcc, "arm-none-eabi-objcopy")
    os.makedirs(BUILD, exist_ok=True)
    src = os.path.join(SRC, "usb-loader.S")
    obj = os.path.join(BUILD, "usb-loader.o")
    out = os.path.join(HERE, "stubs", "usb_loader_fernly.bin")
    run([gcc, "-march=armv5te", "-marm", "-c", src, "-o", obj])
    run([objcopy, "-O", "binary", obj, out])
    size = os.path.getsize(out)
    print("built %s (%d bytes)" % (out, size))
    if not (64 <= size <= 1024):
        raise SystemExit("unexpected usb-loader stub size: %d" % size)
    return 0


def build_brom_hello_stub(gcc):
    """Prints two short strings through the BootROM usb_uart_write/flush."""
    gcc = shutil.which(gcc) or gcc
    ld = tool(gcc, "arm-none-eabi-ld")
    objcopy = tool(gcc, "arm-none-eabi-objcopy")
    os.makedirs(BUILD, exist_ok=True)
    src = os.path.join(HERE, "stubs_src", "brom_hello.S")
    obj = os.path.join(BUILD, "brom_hello.o")
    elf = os.path.join(BUILD, "brom_hello.elf")
    out = os.path.join(HERE, "stubs", "brom_hello.bin")
    run([gcc, "-march=armv5te", "-marm", "-c", src, "-o", obj])
    run([ld, "-Ttext=0x70009000", "--entry=_start", "-o", elf, obj])
    run([objcopy, "-O", "binary", elf, out])
    size = os.path.getsize(out)
    print("built %s (%d bytes)" % (out, size))
    if not (32 <= size <= 256):
        raise SystemExit("unexpected brom_hello size: %d" % size)
    return 0


def build_stage2_hello_stub(gcc):
    """Second stage for usb_loader_fernly.bin, linked at 0x70006000."""
    gcc = shutil.which(gcc) or gcc
    ld = tool(gcc, "arm-none-eabi-ld")
    objcopy = tool(gcc, "arm-none-eabi-objcopy")
    os.makedirs(BUILD, exist_ok=True)
    src = os.path.join(HERE, "stubs_src", "stage2_hello.S")
    obj = os.path.join(BUILD, "stage2_hello.o")
    elf = os.path.join(BUILD, "stage2_hello.elf")
    out = os.path.join(HERE, "stubs", "stage2_hello.bin")
    run([gcc, "-march=armv5te", "-marm", "-c", src, "-o", obj])
    run([ld, "-Ttext=0x70006000", "--entry=_start", "-o", elf, obj])
    run([objcopy, "-O", "binary", elf, out])
    size = os.path.getsize(out)
    print("built %s (%d bytes)" % (out, size))
    if not (32 <= size <= 0x3000):
        raise SystemExit("unexpected stage2_hello size: %d" % size)
    return 0


def _build_c_stage2(gcc, src_name, out_name, min_size=64, max_size=0x3000):
    """Compile tools/stubs_src/<src_name>.c + crt0_stage2.S as a flat stage2 at 0x70006000."""
    gcc = shutil.which(gcc) or gcc
    objcopy = tool(gcc, "arm-none-eabi-objcopy")
    os.makedirs(BUILD, exist_ok=True)
    srcs = [os.path.join(ROOT, "tools", "stage2", "crt0_stage2.S"),
            os.path.join(HERE, "stubs_src", src_name + ".c")]
    elf = os.path.join(BUILD, out_name + ".elf")
    out = os.path.join(HERE, "stubs", out_name + ".bin")
    run([gcc, "-march=armv5te", "-marm", "-mfloat-abi=soft", "-mno-unaligned-access",
         "-Os", "-ffreestanding", "-fno-builtin", "-fno-common", "-fno-stack-protector",
         "-Wall", "-Wextra", "-Werror",
         "-T", os.path.join(ROOT, "tools", "stage2", "stage2.ld"),
         "-nostdlib", "-nostartfiles", "-Wl,--build-id=none"]
        + srcs + ["-lgcc", "-o", elf])
    run([objcopy, "-O", "binary", elf, out])
    size = os.path.getsize(out)
    print("built %s (%d bytes)" % (out, size))
    if not (min_size <= size <= max_size):
        raise SystemExit("unexpected %s size: %d" % (out_name, size))
    return 0


def build_memprobe_stub(gcc):
    return _build_c_stage2(gcc, "memprobe", "memprobe")


def build_psram_test_stub(gcc):
    return _build_c_stage2(gcc, "psram_test", "psram_test")


def build_usb_loader_hi_stub(gcc):
    """Stub relocated to 0x70009000 that loads stage 2 to 0x70006800 (not
    0x70006000, which would overwrite the BootROM USB RX state at
    0x70006000..0x70006598).

    At start the stub copies its body (_relocated..end) to 0x7000AE80 and
    continues there with the stack at 0x7000AE7C, so the incoming image can
    overwrite 0x70009000 without killing the running loader.  Host window:
    stage 2 up to 0x4500 bytes at 0x70006800 (ram_boot.py)."""
    gcc = shutil.which(gcc) or gcc
    ld = tool(gcc, "arm-none-eabi-ld")
    objcopy = tool(gcc, "arm-none-eabi-objcopy")
    os.makedirs(BUILD, exist_ok=True)
    src = os.path.join(HERE, "stubs_src", "usb_loader_hi.S")
    obj = os.path.join(BUILD, "usb_loader_hi.o")
    elf = os.path.join(BUILD, "usb_loader_hi.elf")
    out = os.path.join(HERE, "stubs", "usb_loader_hi.bin")
    run([gcc, "-march=armv5te", "-marm", "-c", src, "-o", obj])
    run([ld, "-Ttext=0x70009000", "--entry=_start", "-o", elf, obj])
    run([objcopy, "-O", "binary", elf, out])
    size = os.path.getsize(out)
    print("built %s (%d bytes)" % (out, size))
    if not (64 <= size <= 0x1A4):
        raise SystemExit("unexpected usb_loader_hi size: %d (body must fit 0x160)" % size)
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--gcc", default=os.environ.get("ARM_GCC", "arm-none-eabi-gcc"))
    a = ap.parse_args()
    build_stage1(a.gcc)
    build_reset_probe(a.gcc)
    build_bootrom_dump_stub(a.gcc)
    build_usb_loader_stub(a.gcc)
    build_brom_hello_stub(a.gcc)
    build_stage2_hello_stub(a.gcc)
    build_memprobe_stub(a.gcc)
    build_psram_test_stub(a.gcc)
    build_usb_loader_hi_stub(a.gcc)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
