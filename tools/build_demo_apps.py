#!/usr/bin/env python3
"""build_demo_apps.py - build the interactive SDK demo applications.

Outputs:
    build/phone/keys.elf   keypad tester (copy to SD root as KEYS.ELF)
    build/phone/paint.elf  drawing demo (copy to SD root as PAINT.ELF)

Both are linked at 0x00200000 (PSRAM application window) with the compact
single-page linker script, same as hello_app.elf.

Usage:
    python tools/build_demo_apps.py
"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import build_phone_stage2 as bp  # noqa: E402


def main():
    gcc = bp.find_gcc()
    os.makedirs(bp.OUT, exist_ok=True)
    ok = True
    for name, src in (("keys", "keys.c"), ("paint", "paint.c")):
        print("building %s.elf ..." % name)
        bp.build_app(gcc, name, src, bp.APP_BASE)
        path = os.path.join(bp.OUT, name + ".elf")
        if os.path.getsize(path) > 0xF00:
            print("  note: %s.elf is larger than 0xF00 bytes (PSRAM load path is not limited)" % name)
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
