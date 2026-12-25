#!/usr/bin/env python3
"""build_doom.py - build Doom (linuxdoom-1.10 + fpdoom EMBEDDED patch + X10i port)
as a normal ELF application for the MAXVI X10i loader.

Outputs:
    build/phone/doom.elf     stripped, linked at 0x00200000 (1 MiB app window)
    build/phone/doom.map     linker map (not shipped)
    build/phone/doom.full.elf  unstripped (symbols for debugging, not shipped)

Sources:
    doom/doom_src/*.c   the same file list as fpdoom/fpdoom/Makefile DOOM_SRCS
                        (i_main.c is NOT compiled; doom/port/doom_main.c is
                        the entry point instead)
    doom/port/*.c       X10i platform layer (ABI v1.2, newlib syscalls,
                        display, keypad, memory layout)
    sdk/crt0/crt0.S     calls app_main(ctx), then api->app_exit(ctx->api, rc)

Toolchain: arm-none-eabi-gcc (ARM_GCC env, PATH, or the xpack copy used by
the other build scripts), newlib-nano (libc_nano), ARMv5TE Thumb-1 softfp.

Usage:
    python tools/build_doom.py
    python tools/build_doom.py --rotate 0 --flip-x 1   # screen orientation
    python tools/build_doom.py --no-repeat             # disable key repeat
"""
import argparse
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import build_phone_stage2 as bp  # noqa: E402

ROOT = bp.ROOT
DOOM = os.path.join(ROOT, "doom")
DOOM_SRC = os.path.join(DOOM, "doom_src")
PORT = os.path.join(DOOM, "port")
SRC_CRT0 = os.path.join(ROOT, "sdk", "crt0", "crt0.S")
LD_SCRIPT = os.path.join(ROOT, "sdk", "ld", "app_compact.ld")
OUT = bp.OUT
ELF = os.path.join(OUT, "doom.elf")
FULL_ELF = os.path.join(OUT, "doom.full.elf")
MAP = os.path.join(OUT, "doom.map")

# xpack copy of the toolchain kept next to the research files (if present).
XPACK_GCC = os.path.join(
    os.path.expanduser("~"), "AppData", "Local", "Temp", "opencode", "tools",
    "xpack-arm-none-eabi-gcc-15.2.1-1.1", "bin", "arm-none-eabi-gcc.exe")

APP_BASE = 0x00200000
APP_WINDOW = 0x00100000
ELF_LIMIT = 2031616            # loader ELF_BUF 2 MiB minus header/slop

# fpdoom/fpdoom/Makefile DOOM_SRCS (i_main.c excluded: doom/port/doom_main.c
# provides app_main() and sets myargc/myargv itself).
DOOM_SRCS = """
doomdef doomstat dstrings tables f_finale f_wipe
d_main d_net d_items g_game m_menu m_misc m_argv m_bbox
m_fixed m_swap m_cheat m_random am_map p_ceilng p_doors
p_enemy p_floor p_inter p_lights p_map p_maputl p_plats
p_pspr p_setup p_sight p_spec p_switch p_mobj p_telept
p_tick p_saveg p_user r_bsp r_data r_draw r_main r_plane
r_segs r_sky r_things w_wad wi_stuff v_video st_lib
st_stuff hu_stuff hu_lib s_sound z_zone info sounds
i_system i_sound i_net i_video
""".split()

PORT_SRCS = ["doom_main.c", "doom_sys.c", "doom_platform.c",
             "doom_video.c", "doom_input.c"]

COMMON = [
    "-march=armv5te", "-mfloat-abi=soft", "-mno-unaligned-access",
    "-marm", "-O2", "-ffreestanding", "-fno-builtin", "-fno-common",
    "-fno-stack-protector", "-fno-strict-aliasing", "-fsigned-char",
    # ARM EABI defaults to -fshort-enums, which makes the Doom `boolean`
    # enum 1 byte and turns sentinels like animdefs[]'s {-1} into 255
    # (P_InitPicAnims then loops forever).  Use the desktop enum ABI.
    "-fno-short-enums",
]

DOOM_FLAGS = COMMON + [
    "-std=gnu99", "-w", "-DUSE_ASM",
    "-DEMBEDDED=2", "-DNORMALUNIX", "-DLINUX", "-DNORANGECHECKING",
    "-I" + PORT, "-I" + DOOM_SRC, "-I" + os.path.join(ROOT, "loader", "include"),
]
ASM_FLAGS = [
    "-march=armv5te", "-mfloat-abi=soft", "-marm",
    "-x", "assembler-with-cpp",
]

PORT_FLAGS = COMMON + [
    "-std=gnu99", "-Wall", "-Wextra",
    "-DEMBEDDED=2",
    "-I" + PORT, "-I" + DOOM_SRC,
    "-I" + os.path.join(ROOT, "loader", "include"),
]

CRT0_FLAGS = [
    "-march=armv5te", "-mfloat-abi=soft", "-mthumb", "-ffreestanding",
]

# Symbols that must come from doom/port, not from a libnosys stub.
PORT_SYMS = ["_open", "_read", "_write", "_lseek", "_close", "_fstat",
             "_isatty", "_kill", "_getpid", "_exit", "_sbrk",
             "sys_event", "sys_timer_ms", "sys_wait_ms", "sys_start",
             "sys_wait_refresh", "sys_start_refresh", "framebuffer_init",
             "app_pal_update", "app_scr_update", "app_main", "x10i_zone_base"]


def find_gcc():
    g = os.environ.get("ARM_GCC") or (XPACK_GCC if os.path.exists(XPACK_GCC) else None)
    if not g:
        g = bp.find_gcc()
    if not os.path.exists(g):
        raise SystemExit("arm-none-eabi-gcc not found: %s (set ARM_GCC)" % g)
    return g


def compile_all(gcc, objdir, extra_defs):
    objs = []
    jobs = [(os.path.join(DOOM_SRC, s + ".c"), DOOM_FLAGS, "doom_" + s)
            for s in DOOM_SRCS]
    jobs += [(os.path.join(PORT, s), PORT_FLAGS + list(extra_defs),
              "port_" + os.path.splitext(s)[0]) for s in PORT_SRCS]
    jobs.append((os.path.join(PORT, "doomasm.S"), ASM_FLAGS, "doom_asm"))
    jobs.append((SRC_CRT0, CRT0_FLAGS, "crt0"))
    for i, (src, flags, name) in enumerate(jobs):
        if not os.path.exists(src):
            raise SystemExit("missing source: %s" % src)
        obj = os.path.join(objdir, "%02d_%s.o" % (i, name))
        r = bp.subprocess.run([gcc] + flags + ["-c", src, "-o", obj],
                              capture_output=True, text=True)
        if r.returncode != 0:
            sys.stderr.write("compile failed: %s\n%s%s" % (src, r.stdout, r.stderr))
            raise SystemExit(1)
        if r.stderr.strip() and "/port/" in src.replace("\\", "/"):
            sys.stderr.write("port warnings (%s):\n%s" % (os.path.basename(src), r.stderr))
        objs.append(obj)
    return objs


def link_elf(gcc, objs):
    cmd = [gcc] + COMMON + [
        "-T", LD_SCRIPT, "-nostdlib", "-nostartfiles",
        "-Wl,--build-id=none", "-Wl,-e,_start",
        "-Wl,--defsym=IMAGE_BASE=0x%08X" % APP_BASE,
        "-Wl,-n", "-Wl,--gc-sections",
        "-Wl,-Map=" + MAP,
    ] + objs + [
        "-Wl,--start-group", "-lc_nano", "-lm", "-lgcc", "-Wl,--end-group",
        "-o", FULL_ELF,
    ]
    r = bp.subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        sys.stderr.write("link failed:\n" + r.stdout + r.stderr)
        raise SystemExit(1)
    if r.stderr.strip():
        print("linker messages:\n" + r.stderr.strip())


def check_symbols(gcc, path):
    """No unresolved symbols; every port symbol defined in our code (T/t)."""
    out = bp.run([bp.tool(gcc, "arm-none-eabi-nm"), path])
    undef = []
    syms = {}
    for line in out.splitlines():
        parts = line.split()
        if len(parts) == 2 and parts[0] == "U":
            undef.append(parts[1])
        elif len(parts) == 3 and parts[0] != "U":
            try:
                syms[parts[2]] = (parts[1], int(parts[0], 16))
            except ValueError:
                pass
    bad = [s for s in PORT_SYMS if s not in syms or syms[s][0] not in ("T", "t")]
    if undef:
        raise SystemExit("undefined symbols: " + ", ".join(sorted(undef)[:20]))
    if bad:
        raise SystemExit("port symbols missing/not code: " + ", ".join(bad))
    # _sbrk must live in the image window with our pool, not in libnosys.
    print("port symbols: ok (%d checked), no undefined symbols" % len(PORT_SYMS))
    return syms


def check_image(gcc, full_elf):
    segs = bp.load_segments(gcc, full_elf)
    if not segs:
        raise SystemExit("no PT_LOAD segments")
    lo = min(s["vaddr"] for s in segs)
    hi = max(s["vaddr"] + s["memsz"] for s in segs)
    for s in segs:
        end = s["vaddr"] + s["memsz"]
        print("  LOAD vaddr=0x%08X..0x%08X filesz=0x%X memsz=0x%X flags=%s off=0x%X align=0x%X"
              % (s["vaddr"], end, s["filesz"], s["memsz"], s["flags"], s["off"], s["align"]))
        if s["vaddr"] < APP_BASE or end > APP_BASE + APP_WINDOW:
            raise SystemExit("segment outside application window 0x%08X..0x%08X"
                             % (APP_BASE, APP_BASE + APP_WINDOW))
        if s["filesz"] > 0 and s["align"] > 1 and (s["vaddr"] % s["align"]) != (s["off"] % s["align"]):
            raise SystemExit("segment alignment mismatch")
        if end > APP_BASE + APP_WINDOW:
            raise SystemExit("image exceeds 1 MiB window (end 0x%08X)" % end)
    print("  image span 0x%08X..0x%08X = %d bytes (bss included), window has %d bytes free"
          % (lo, hi, hi - lo, APP_BASE + APP_WINDOW - hi))


def main():
    ap = argparse.ArgumentParser(description="build build/phone/doom.elf")
    ap.add_argument("--rotate", type=int, choices=(0, 1), default=1,
                    help="DOOM_ROTATE: 1 = 90 deg (default), 0 = no rotation")
    ap.add_argument("--flip-x", type=int, choices=(0, 1), default=0)
    ap.add_argument("--flip-y", type=int, choices=(0, 1), default=0)
    ap.add_argument("--no-repeat", action="store_true",
                    help="disable arrow-key auto-repeat")
    ap.add_argument("--no-strip", action="store_true",
                    help="skip objcopy --strip-all (debugging)")
    ap.add_argument("--keep-objs", action="store_true")
    args = ap.parse_args()

    gcc = find_gcc()
    os.makedirs(OUT, exist_ok=True)
    import shutil
    import tempfile
    objdir = os.path.join(tempfile.gettempdir(), "x10i_doom_obj")
    if os.path.isdir(objdir) and not args.keep_objs:
        shutil.rmtree(objdir)
    os.makedirs(objdir, exist_ok=True)

    extra_defs = [
        "-DDOOM_ROTATE=%d" % args.rotate,
        "-DDOOM_FLIP_X=%d" % args.flip_x,
        "-DDOOM_FLIP_Y=%d" % args.flip_y,
        "-DDOOM_KEY_REPEAT=%d" % (0 if args.no_repeat else 1),
    ]
    print("compiling %d Doom sources, %d port sources, crt0 ..."
          % (len(DOOM_SRCS), len(PORT_SRCS)))
    objs = compile_all(gcc, objdir, extra_defs)
    print("linking %s ..." % os.path.relpath(FULL_ELF, ROOT))
    link_elf(gcc, objs)
    print("segments:")
    check_image(gcc, FULL_ELF)
    check_symbols(gcc, FULL_ELF)

    if args.no_strip:
        shutil.copyfile(FULL_ELF, ELF)
    else:
        bp.run([bp.tool(gcc, "arm-none-eabi-objcopy"), "--strip-all", FULL_ELF, ELF])
    blob = bp.normalize_empty_phdrs(open(ELF, "rb").read())
    if len(blob) > ELF_LIMIT:
        raise SystemExit("doom.elf is %d bytes > ELF_BUF limit %d" % (len(blob), ELF_LIMIT))
    open(ELF, "wb").write(blob)
    print("%s: %d bytes (limit %d), linked at 0x%08X"
          % (os.path.relpath(ELF, ROOT), len(blob), ELF_LIMIT, APP_BASE))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
