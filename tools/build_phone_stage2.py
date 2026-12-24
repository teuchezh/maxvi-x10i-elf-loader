#!/usr/bin/env python3
"""build_phone_stage2.py - build the on-phone RAM demo.

  1. hello_phone.elf : sdk/examples/hello.c linked into ONE 4 KiB page at
                       0x7000A000 (sdk/ld/app_compact.ld), stripped.
  2. app_elf.inc     : the ELF bytes embedded as a C array + app_results address.
  3. stage2_app.bin  : loader + app_runner + embedded ELF, flat image for
                       0x70006000, uploaded as stage 2 by usb_loader_fernly.bin.

Outputs in build/phone/.  Usage:
    python tools/build_phone_stage2.py
then:
    python tools/ram_boot.py COM16 --stub tools/stubs/usb_loader_fernly.bin \
        --stage2 build/phone/stage2_app.bin
"""
import os
import re
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "build", "phone")
LOADER = os.path.join(ROOT, "loader")
SDK = os.path.join(ROOT, "sdk")

APP_BASE = 0x7000A000
STAGE2_BASE = 0x70006000
STAGE2_LIMIT = 0x70009000      # stage2 stack starts at 0x70009FF0

CFLAGS = [
    "-march=armv5te", "-mfloat-abi=soft", "-mno-unaligned-access",
    "-Os", "-ffreestanding", "-fno-builtin", "-fno-common",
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


def main():
    gcc = find_gcc()
    ld = tool(gcc, "arm-none-eabi-ld")
    objcopy = tool(gcc, "arm-none-eabi-objcopy")
    os.makedirs(OUT, exist_ok=True)

    # ------------------------------------------------------------------
    # 1. test application, compact single-page layout at 0x7000A000
    # ------------------------------------------------------------------
    app_full = os.path.join(OUT, "hello_phone_full.elf")
    app_elf = os.path.join(OUT, "hello_phone.elf")
    run([gcc] + CFLAGS + ["-marm", "-I" + os.path.join(LOADER, "include"),
                          "-T", os.path.join(SDK, "ld", "app_compact.ld"),
                          "-nostdlib", "-nostartfiles", "-Wl,--build-id=none",
                          "-Wl,-e,_start", "-Wl,--defsym=IMAGE_BASE=0x%08X" % APP_BASE,
                          "-DAPP_RETURN_CODE=42", "-Wl,-n",
                          os.path.join(SDK, "crt0", "crt0.S"),
                          os.path.join(SDK, "examples", "hello.c"),
                          "-lgcc", "-o", app_full])
    syms = symbols(gcc, app_full)
    results_addr = syms.get("app_results")
    if results_addr is None:
        raise SystemExit("app_results symbol not found")
    segs = load_segments(gcc, app_full)
    for s in segs:
        end = s["vaddr"] + s["memsz"]
        print("app LOAD vaddr=0x%08X..0x%08X filesz=0x%X memsz=0x%X flags=%s offset=0x%X align=0x%X"
              % (s["vaddr"], end, s["filesz"], s["memsz"], s["flags"], s["off"], s["align"]))
        if s["vaddr"] < APP_BASE or end > APP_BASE + 0x1000:
            raise SystemExit("app segment is outside the single 4 KiB page at 0x%08X" % APP_BASE)
    # p_vaddr == p_offset (mod p_align) is required by the loader; the compact
    # linker script produces it, verify it here so a layout regression fails loudly.
    for s in segs:
        if s["filesz"] == 0:
            continue        # empty (BSS-only) segment: offset normalised later
        if s["align"] > 1 and (s["vaddr"] % s["align"]) != (s["off"] % s["align"]):
            raise SystemExit("app segment alignment mismatch (vaddr 0x%X offset 0x%X align 0x%X)"
                             % (s["vaddr"], s["off"], s["align"]))

    run([objcopy, "--strip-all", app_full, app_elf])
    blob = open(app_elf, "rb").read()
    # ld -n gives the empty (.bss-only) RW PT_LOAD a bogus p_offset (e.g. 1)
    # while p_filesz is 0.  The loader checks p_vaddr == p_offset (mod p_align)
    # for every PT_LOAD, so normalise the offset of empty segments.
    import struct
    raw = bytearray(blob)
    phoff = struct.unpack_from("<I", raw, 28)[0]
    phentsize, phnum = struct.unpack_from("<HH", raw, 42)
    for i in range(phnum):
        o = phoff + i * phentsize
        p_type, p_offset, p_vaddr, _paddr, p_filesz, p_memsz, _flags, p_align = \
            struct.unpack_from("<IIIIIIII", raw, o)
        if p_type == 1 and p_filesz == 0:
            new_off = (p_vaddr & (p_align - 1)) if p_align > 1 else 0
            struct.pack_into("<I", raw, o + 4, new_off)
    blob = bytes(raw)
    open(app_elf, "wb").write(blob)
    print("hello_phone.elf: %d bytes, app_results @ 0x%08X" % (len(blob), results_addr))
    if len(blob) > 0x1000:
        raise SystemExit("stripped app ELF is unexpectedly large: %d" % len(blob))

    # ------------------------------------------------------------------
    # 2. generate app_elf.inc
    # ------------------------------------------------------------------
    inc = os.path.join(OUT, "app_elf.inc")
    with open(inc, "w", encoding="ascii") as f:
        f.write("/* generated by tools/build_phone_stage2.py - do not edit */\n")
        f.write("#define APP_RESULTS_ADDR 0x%08Xu\n" % results_addr)
        f.write("#define APP_ELF_SIZE ((uint32_t)sizeof(app_elf))\n")
        f.write("static const unsigned char app_elf[%d] = {\n" % len(blob))
        for i in range(0, len(blob), 12):
            f.write("    " + ", ".join("0x%02X" % b for b in blob[i:i + 12]) + ",\n")
        f.write("};\n")

    # ------------------------------------------------------------------
    # 3. stage2 image at 0x70006000
    # ------------------------------------------------------------------
    stage2_elf = os.path.join(OUT, "stage2_app.elf")
    stage2_bin = os.path.join(OUT, "stage2_app.bin")
    srcs = [
        os.path.join(ROOT, "tools", "stage2", "crt0_stage2.S"),
        os.path.join(ROOT, "tools", "stage2", "app_runner.c"),
        os.path.join(LOADER, "src", "mv_elf.c"),
        os.path.join(LOADER, "src", "mv_loader.c"),
        os.path.join(LOADER, "src", "mv_heap.c"),
        os.path.join(LOADER, "src", "mv_string.c"),
        os.path.join(LOADER, "src", "mv_font8x8.c"),
        os.path.join(LOADER, "src", "abi_check.c"),
        os.path.join(LOADER, "src", "mv_arch_arm.S"),
    ]
    run([gcc] + CFLAGS + ["-marm", "-I" + OUT, "-I" + os.path.join(LOADER, "include"),
                          "-I" + os.path.join(LOADER, "src"),
                          "-T", os.path.join(ROOT, "tools", "stage2", "stage2.ld"),
                          "-nostdlib", "-nostartfiles", "-Wl,--build-id=none",
                          "-Wl,-Map=" + os.path.join(OUT, "stage2_app.map")]
        + srcs + ["-lgcc", "-o", stage2_elf])
    run([objcopy, "-O", "binary", stage2_elf, stage2_bin])
    syms = symbols(gcc, stage2_elf)
    image_end = syms.get("_image_end", syms.get("_ebss", 0))
    bss_end = syms.get("_ebss", 0)
    size = os.path.getsize(stage2_bin)
    print("stage2_app.bin: %d bytes (0x%X) loaded at 0x%08X; _image_end=0x%08X _ebss=0x%08X"
          % (size, size, STAGE2_BASE, image_end, bss_end))
    if STAGE2_BASE + size > STAGE2_LIMIT or bss_end > STAGE2_LIMIT:
        raise SystemExit("stage2 does not fit 0x%08X..0x%08X (size %d, bss end 0x%X)"
                         % (STAGE2_BASE, STAGE2_LIMIT, size, bss_end))
    short = STAGE2_LIMIT - max(STAGE2_BASE + size, bss_end)
    print("free before the stage2 stack area: %d bytes" % short)
    print("OK: build/phone/stage2_app.bin ready")

    # ------------------------------------------------------------------
    # 4. loader shell (PSRAM + ELF over USB) and a standalone app ELF
    # ------------------------------------------------------------------
    shell_elf = os.path.join(OUT, "loader_shell.elf")
    shell_bin = os.path.join(OUT, "loader_shell.bin")
    shell_srcs = [
        os.path.join(ROOT, "tools", "stage2", "crt0_stage2.S"),
        os.path.join(ROOT, "tools", "stage2", "loader_shell.c"),
        os.path.join(LOADER, "src", "mv_elf.c"),
        os.path.join(LOADER, "src", "mv_loader.c"),
        os.path.join(LOADER, "src", "mv_heap.c"),
        os.path.join(LOADER, "src", "mv_string.c"),
        os.path.join(LOADER, "src", "mv_font8x8.c"),
        os.path.join(LOADER, "src", "abi_check.c"),
        os.path.join(LOADER, "src", "mv_arch_arm.S"),
    ]
    run([gcc] + CFLAGS + ["-marm", "-I" + os.path.join(LOADER, "include"),
                          "-I" + os.path.join(LOADER, "src"),
                          "-T", os.path.join(ROOT, "tools", "stage2", "stage2.ld"),
                          "-nostdlib", "-nostartfiles", "-Wl,--build-id=none",
                          "-Wl,-Map=" + os.path.join(OUT, "loader_shell.map")]
        + shell_srcs + ["-lgcc", "-o", shell_elf])
    run([objcopy, "-O", "binary", shell_elf, shell_bin])
    sh_syms = symbols(gcc, shell_elf)
    sh_size = os.path.getsize(shell_bin)
    sh_bss = sh_syms.get("_ebss", 0)
    print("loader_shell.bin: %d bytes (0x%X) at 0x%08X, _ebss=0x%08X" % (sh_size, sh_size, STAGE2_BASE, sh_bss))
    if STAGE2_BASE + sh_size > STAGE2_LIMIT or sh_bss > STAGE2_LIMIT:
        raise SystemExit("loader_shell does not fit 0x%08X..0x%08X" % (STAGE2_BASE, STAGE2_LIMIT))

    app_base = 0x00200000
    app_full2 = os.path.join(OUT, "hello_app_full.elf")
    app2 = os.path.join(OUT, "hello_app.elf")
    run([gcc] + CFLAGS + ["-marm", "-I" + os.path.join(LOADER, "include"),
                          "-T", os.path.join(SDK, "ld", "app_compact.ld"),
                          "-nostdlib", "-nostartfiles", "-Wl,--build-id=none",
                          "-Wl,-e,_start", "-Wl,--defsym=IMAGE_BASE=0x%08X" % app_base,
                          "-Wl,-n", "-DAPP_RETURN_CODE=42",
                          os.path.join(SDK, "crt0", "crt0.S"),
                          os.path.join(SDK, "examples", "hello.c"),
                          "-lgcc", "-o", app_full2])
    for s in load_segments(gcc, app_full2):
        end = s["vaddr"] + s["memsz"]
        print("hello_app LOAD vaddr=0x%08X..0x%08X filesz=0x%X memsz=0x%X flags=%s offset=0x%X align=0x%X"
              % (s["vaddr"], end, s["filesz"], s["memsz"], s["flags"], s["off"], s["align"]))
        if s["vaddr"] < app_base or end > app_base + 0x00100000:
            raise SystemExit("hello_app segment outside the 0x00200000 window")
    run([objcopy, "--strip-all", app_full2, app2])
    blob2 = open(app2, "rb").read()
    raw = bytearray(blob2)
    phoff = struct.unpack_from("<I", raw, 28)[0]
    phentsize, phnum = struct.unpack_from("<HH", raw, 42)
    for i in range(phnum):
        o = phoff + i * phentsize
        p_type, p_offset, p_vaddr, _p, p_filesz, _m, _f, p_align = struct.unpack_from("<IIIIIIII", raw, o)
        if p_type == 1 and p_filesz == 0:
            struct.pack_into("<I", raw, o + 4, (p_vaddr & (p_align - 1)) if p_align > 1 else 0)
    open(app2, "wb").write(bytes(raw))
    print("hello_app.elf: %d bytes, linked at 0x%08X" % (len(raw), app_base))
    print("OK: build/phone/loader_shell.bin and build/phone/hello_app.elf ready")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
