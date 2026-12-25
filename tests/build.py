#!/usr/bin/env python3
"""build.py - cross-build the loader emulator image and the test applications.

Uses arm-none-eabi-gcc from $ARM_GCC or PATH.  Outputs go to build/tests/.
Run directly to build everything:  python tests/build.py
"""
import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "build", "tests")
LOADER = os.path.join(ROOT, "loader")
SDK = os.path.join(ROOT, "sdk")

LOADER_BASE = 0x60000000
APP_BASE = 0x08040000

COMMON = [
    "-march=armv5te", "-mfloat-abi=soft", "-mno-unaligned-access",
    "-Os", "-g3", "-ffreestanding", "-fno-builtin", "-fno-common",
    "-fno-stack-protector", "-Wall", "-Wextra", "-Werror",
]


def find_gcc():
    g = os.environ.get("ARM_GCC") or shutil.which("arm-none-eabi-gcc")
    if not g:
        raise SystemExit("arm-none-eabi-gcc not found: set ARM_GCC or add it to PATH")
    return g


def run(cmd):
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        sys.stderr.write(" ".join(cmd) + "\n" + r.stdout + r.stderr)
        raise SystemExit("build command failed")


def _fresh(path, deps):
    if os.path.exists(path) and all(os.path.getmtime(d) < os.path.getmtime(path) for d in deps):
        return True
    return False


def build_loader_emu(force=False):
    gcc = find_gcc()
    os.makedirs(BUILD, exist_ok=True)
    out = os.path.join(BUILD, "loader_emu.elf")
    srcs = [
        os.path.join(LOADER, "src", n) for n in (
            "mv_elf.c", "mv_loader.c", "mv_heap.c", "mv_string.c",
            "mv_font8x8.c", "abi_check.c", "mv_arch_arm.S")
    ] + [os.path.join(LOADER, "tests", "fake_platform.c"),
         os.path.join(LOADER, "loader_emu.ld")]
    if force or not _fresh(out, srcs):
        run([gcc] + COMMON + ["-marm", "-I" + os.path.join(LOADER, "include"),
                              "-I" + os.path.join(LOADER, "src"),
                              "-T" + os.path.join(LOADER, "loader_emu.ld"),
                              "-nostdlib", "-nostartfiles",
                              "-Wl,--build-id=none",
                              "-Wl,-Map=" + os.path.join(BUILD, "loader_emu.map"),
                              ] + srcs[:-1] + ["-lgcc", "-o", out])
    return out


def build_app(name, source, mode="arm", entry="_start", crt0=True, defines=(), base=APP_BASE):
    gcc = find_gcc()
    os.makedirs(BUILD, exist_ok=True)
    out = os.path.join(BUILD, name + ".elf")
    src = os.path.join(SDK, "examples", source)
    ld = os.path.join(SDK, "ld", "app.ld")
    deps = [src, ld, os.path.join(LOADER, "include", "maxvi_abi.h")]
    if crt0:
        deps.append(os.path.join(SDK, "crt0", "crt0.S"))
    if _fresh(out, deps):
        return out
    srcs = []
    if crt0:
        srcs.append(os.path.join(SDK, "crt0", "crt0.S"))
    srcs.append(src)
    cmd = [gcc] + COMMON + ["-marm" if mode == "arm" else "-mthumb",
                             "-I" + os.path.join(LOADER, "include"),
                             "-T", ld, "-nostdlib", "-nostartfiles",
                             "-Wl,--build-id=none", "-Wl,-e," + entry,
                             "-Wl,--defsym=IMAGE_BASE=0x%08X" % base]
    cmd += ["-D" + d for d in defines]
    cmd += srcs + ["-lgcc", "-o", out]
    run(cmd)
    return out


APPS = {
    "hello_arm":   dict(source="hello.c", mode="arm", defines=("APP_RETURN_CODE=42",)),
    "hello_thumb": dict(source="hello.c", mode="thumb", defines=("APP_RETURN_CODE=43",)),
    "exit_arm":    dict(source="exit_app.c", mode="arm"),
    "exit_thumb":  dict(source="exit_app.c", mode="thumb"),
    "raw_arm":     dict(source="raw_entry.c", mode="arm", entry="raw_entry", crt0=False),
    "raw_thumb":   dict(source="raw_entry.c", mode="thumb", entry="raw_entry", crt0=False),
    "keys_arm":    dict(source="keys.c", mode="arm"),
    "paint_arm":   dict(source="paint.c", mode="arm"),
}


def build_all(force=False):
    out = {"loader_emu": build_loader_emu(force)}
    for name, kw in APPS.items():
        out[name] = build_app(name, **kw)
    return out


if __name__ == "__main__":
    res = build_all(force="--force" in sys.argv)
    for k, v in res.items():
        print("%-14s %s (%d bytes)" % (k, os.path.basename(v), os.path.getsize(v)))
