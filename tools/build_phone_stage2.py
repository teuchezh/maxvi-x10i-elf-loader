#!/usr/bin/env python3
"""build_phone_stage2.py - build the on-phone RAM ELF-loader pieces.

Outputs in build/phone/:

  loader_shell.bin : stage2 image linked at 0x70006800 (SRAM).  Contains
                     crt0_stage2.S + tools/stage2/loader_shell.c + the ELF
                     loader core.  Uploaded by tools/stubs/usb_loader_hi.bin
                     (which loads stage 2 to 0x70006800, keeping the BootROM
                     USB RX state at 0x70006000..0x70006598 intact).
  hello_app.elf    : test application linked at 0x00200000 (PSRAM), compact
                     single-page layout, stripped.  Sent over USB by the
                     loader shell after its READY prompt.

Usage:
    python tools/build_phone_stage2.py
    python tools/ram_boot.py COM16 --stub tools/stubs/usb_loader_hi.bin \
        --stage2 build/phone/loader_shell.bin --elf build/phone/hello_app.elf
"""
import os
import re
import shutil
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "build", "phone")
LOADER = os.path.join(ROOT, "loader")
SDK = os.path.join(ROOT, "sdk")

STAGE2_BASE = 0x70006800
STAGE2_LIMIT = 0x7000AFF0        # stage2 stack lives below 0x7000AFF0 (top of usable SRAM)
STACK_TOP = 0x7000AFF0
MIN_STACK = 0x300                # keep at least 768 bytes for the stage2 stack
APP_BASE = 0x00200000            # PSRAM application window (1 MiB)
APP_WINDOW = 0x00100000
APP_HEAP = 0x00300000            # 512 KiB
APP_HEAP_SIZE = 0x00080000
APP_STACK = 0x00380000           # 256 KiB, top 0x003C0000
APP_STACK_SIZE = 0x00040000

CFLAGS = [
    "-march=armv5te", "-mfloat-abi=soft", "-mno-unaligned-access",
    "-Oz", "-ffreestanding", "-fno-builtin", "-fno-common",
    "-fno-stack-protector", "-Wall", "-Wextra", "-Werror",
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


def load_segments(gcc, path):
    out = run([tool(gcc, "arm-none-eabi-readelf"), "-lW", path])
    segs = []
    for line in out.splitlines():
        m = re.match(r"\s*LOAD\s+(0x[0-9a-f]+)\s+(0x[0-9a-f]+)\s+(0x[0-9a-f]+)\s+"
                     r"(0x[0-9a-f]+)\s+(0x[0-9a-f]+)\s+([RWE ]+?)\s+(0x[0-9a-f]+)", line)
        if m:
            segs.append(dict(off=int(m.group(1), 16), vaddr=int(m.group(2), 16),
                             filesz=int(m.group(4), 16), memsz=int(m.group(5), 16),
                             flags=m.group(6).strip(), align=int(m.group(7), 16)))
    return segs


def normalize_empty_phdrs(blob):
    """ld -n gives an empty (BSS-only) PT_LOAD a bogus p_offset (e.g. 1).
    The loader checks p_vaddr == p_offset (mod p_align), so set the offset of
    zero-filesz PT_LOADs to the aligned residue of p_vaddr."""
    raw = bytearray(blob)
    phoff = struct.unpack_from("<I", raw, 28)[0]
    phentsize, phnum = struct.unpack_from("<HH", raw, 42)
    for i in range(phnum):
        o = phoff + i * phentsize
        p_type, p_offset, p_vaddr, _p, p_filesz, _m, _f, p_align = struct.unpack_from("<IIIIIIII", raw, o)
        if p_type == 1 and p_filesz == 0:
            struct.pack_into("<I", raw, o + 4, (p_vaddr & (p_align - 1)) if p_align > 1 else 0)
    return bytes(raw)


def build_loader_shell(gcc):
    elf = os.path.join(OUT, "loader_shell.elf")
    out = os.path.join(OUT, "loader_shell.bin")
    # LTO's lto1 fails to reopen objects whose path contains non-ASCII
    # characters (our repo path has Cyrillic), so keep the objects in a short
    # ASCII temp directory.
    import tempfile
    objdir = os.path.join(tempfile.gettempdir(), "x10i_ls_obj")
    os.makedirs(objdir, exist_ok=True)
    # Assembly entry/trampoline must stay ARM (BootROM jumps to 0x70006800 in
    # ARM state, and mv_arch_arm.S uses ARM mode switches); the C sources are
    # built as Thumb-1 to save ~25% of the tight 18 KiB on-chip SRAM budget.
    asm_srcs = [
        os.path.join(ROOT, "tools", "stage2", "crt0_stage2.S"),
        os.path.join(LOADER, "src", "mv_arch_arm.S"),
    ]
    c_srcs = [
        os.path.join(ROOT, "tools", "stage2", "loader_shell.c"),
        os.path.join(ROOT, "tools", "stage2", "lcd_x10i.c"),
        os.path.join(ROOT, "tools", "stage2", "sd_x10i.c"),
        os.path.join(ROOT, "tools", "stage2", "fat_ro.c"),
        os.path.join(LOADER, "src", "mv_elf.c"),
        os.path.join(LOADER, "src", "mv_loader.c"),
        os.path.join(LOADER, "src", "mv_heap.c"),
        os.path.join(LOADER, "src", "mv_string.c"),
        os.path.join(LOADER, "src", "mv_font8x8.c"),
        os.path.join(LOADER, "src", "abi_check.c"),
    ]
    common = CFLAGS + ["-ffunction-sections", "-fdata-sections", "-flto",
                       "-Wno-array-bounds",   # GCC 15 quirk: pointers built from integer constants (g_fat/g_tmp)
                       "-DSD_BUF_BASE=0x800u",  # SD/FAT scratch at PSRAM 0x800..0xFFF
                       "-I" + os.path.join(LOADER, "include"),
                       "-I" + os.path.join(LOADER, "src"),
                       "-I" + os.path.join(ROOT, "tools", "stage2")]
    objs = []
    for i, src in enumerate(asm_srcs + c_srcs):
        obj = os.path.join(objdir, "%02d_%s.o" % (i, os.path.splitext(os.path.basename(src))[0]))
        mode = "-marm" if src in asm_srcs else "-mthumb"
        run([gcc] + common + [mode, "-c", src, "-o", obj])
        objs.append(obj)
    run([gcc] + CFLAGS + ["-mthumb", "-flto",
                          "-T", os.path.join(ROOT, "tools", "stage2", "stage2.ld"),
                          "-nostdlib", "-nostartfiles", "-Wl,--build-id=none",
                          "-Wl,--gc-sections",
                          "-Wl,-Map=" + os.path.join(OUT, "loader_shell.map")]
        + objs + ["-lgcc", "-o", elf])
    run([tool(gcc, "arm-none-eabi-objcopy"), "-O", "binary", elf, out])
    syms = symbols(gcc, elf)
    size = os.path.getsize(out)
    bss_end = syms.get("_ebss", 0)
    print("loader_shell.bin: %d bytes (0x%X) at 0x%08X, _ebss=0x%08X" % (size, size, STAGE2_BASE, bss_end))
    stack_guard = STACK_TOP - MIN_STACK     # 0x700097F0: code/bss must stay below
    if STAGE2_BASE + size > stack_guard or bss_end > stack_guard:
        raise SystemExit("loader_shell leaves < %d bytes of stack below 0x%08X (size 0x%X, bss 0x%X)"
                         % (MIN_STACK, STACK_TOP, size, bss_end))
    print("  stage2 stack available: %d bytes (top 0x%08X)" % (STACK_TOP - max(STAGE2_BASE + size, bss_end), STACK_TOP))
    return out


def build_app(gcc, name, source, base=APP_BASE, defines=(), crt0=True, entry="_start"):
    full = os.path.join(OUT, name + "_full.elf")
    out = os.path.join(OUT, name + ".elf")
    cmd = [gcc] + CFLAGS + ["-marm", "-I" + os.path.join(LOADER, "include"),
                            "-T", os.path.join(SDK, "ld", "app_compact.ld"),
                            "-nostdlib", "-nostartfiles", "-Wl,--build-id=none",
                            "-Wl,-e," + entry, "-Wl,--defsym=IMAGE_BASE=0x%08X" % base,
                            "-Wl,-n"]
    cmd += ["-D" + d for d in defines]
    if crt0:
        cmd.append(os.path.join(SDK, "crt0", "crt0.S"))
    cmd += [os.path.join(SDK, "examples", source), "-lgcc", "-o", full]
    run(cmd)
    for s in load_segments(gcc, full):
        end = s["vaddr"] + s["memsz"]
        print("  %s LOAD vaddr=0x%08X..0x%08X filesz=0x%X memsz=0x%X flags=%s offset=0x%X align=0x%X"
              % (name, s["vaddr"], end, s["filesz"], s["memsz"], s["flags"], s["off"], s["align"]))
        if s["vaddr"] < base or end > base + APP_WINDOW:
            raise SystemExit("%s segment is outside the application window" % name)
        if s["filesz"] > 0 and s["align"] > 1 and (s["vaddr"] % s["align"]) != (s["off"] % s["align"]):
            raise SystemExit("%s segment alignment mismatch" % name)
    run([tool(gcc, "arm-none-eabi-objcopy"), "--strip-all", full, out])
    blob = normalize_empty_phdrs(open(out, "rb").read())
    open(out, "wb").write(blob)
    print("%s: %d bytes, linked at 0x%08X" % (os.path.basename(out), len(blob), base))
    if len(blob) > 0xF00:
        print("  note: ELF is larger than the 0xF00-byte pre-init SRAM buffer of loader_shell")
    return out


def main():
    gcc = find_gcc()
    os.makedirs(OUT, exist_ok=True)
    print("building loader_shell.bin ...")
    build_loader_shell(gcc)
    print("building hello_app.elf ...")
    build_app(gcc, "hello_app", "hello.c", APP_BASE, defines=("APP_RETURN_CODE=42",))
    print("OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
