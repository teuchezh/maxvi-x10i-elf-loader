#!/usr/bin/env python3
"""dump_bootrom.py - read-only dump of the MT6261 BootROM (0xFFF00000..0xFFF10000).

Uses the BootROM's own command 0xA2 ("old read16"): cmd, addr (BE32), count of
16-bit words (BE32); the device answers with big-endian 16-bit words, which
are byte-swapped back into a normal little-endian memory image.

Nothing is written to the phone.

Usage:
    python tools/dump_bootrom.py COM16 firmware/bootrom_64k.bin
"""
import argparse
import hashlib
import os
import struct
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from ram_boot import BANNER, BANNER_RESP  # noqa: E402

ROM_BASE = 0xFFF00000
ROM_SIZE = 0x10000


def main():
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except Exception:
        pass
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("port")
    ap.add_argument("out", nargs="?", default="firmware/bootrom_64k.bin")
    ap.add_argument("--size", type=lambda s: int(s, 0), default=ROM_SIZE)
    ap.add_argument("--block", type=lambda s: int(s, 0), default=0x800, help="bytes per 0xA2 read (even)")
    a = ap.parse_args()
    if a.block % 2 or a.size % 2:
        ap.error("size/block must be even")

    import serial
    print("Read-only BootROM dump: 0x%08X..0x%08X (%d bytes) -> %s" % (ROM_BASE, ROM_BASE + a.size, a.size, a.out))
    print("Turn the phone OFF, hold the green Call key, plug the USB cable in and hold 3-5 s.\n")

    ser = None
    while ser is None:
        try:
            ser = serial.Serial(a.port, 115200, timeout=0.15, write_timeout=2.0, rtscts=True, dsrdtr=True)
        except Exception:
            time.sleep(0.05)
    try:
        deadline = time.time() + 20.0
        while True:
            if time.time() > deadline:
                raise SystemExit("no BootROM answer")
            ser.write(b"\xA0")
            if ser.read(1) == b"\x5F":
                break
        ser.timeout = 2.0
        for tx, rx in zip(BANNER[1:], BANNER_RESP[1:]):
            ser.write(bytes([tx]))
            r = ser.read(1)
            if r != bytes([rx]):
                raise SystemExit("banner handshake failed")
        print("BootROM handshake ok")

        out = bytearray()
        pos = ROM_BASE
        while pos < ROM_BASE + a.size:
            n = min(a.block, ROM_BASE + a.size - pos)
            pkt = b"\xA2" + struct.pack(">II", pos, n // 2)
            ser.write(pkt)
            echo = ser.read(len(pkt))
            if echo != pkt:
                raise SystemExit("echo mismatch at 0x%08X: %s" % (pos, echo.hex()))
            raw = ser.read(n)
            if len(raw) != n:
                raise SystemExit("short read at 0x%08X: %d/%d" % (pos, len(raw), n))
            # big-endian 16-bit words -> little-endian memory bytes
            word = bytearray(raw)
            for i in range(0, n, 2):
                word[i], word[i + 1] = word[i + 1], word[i]
            out += word
            pos += n
            sys.stdout.write("\r  %5.1f%%  %d / %d bytes" % (100.0 * len(out) / a.size, len(out), a.size))
            sys.stdout.flush()
        print()
        os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
        with open(a.out, "wb") as f:
            f.write(out)
        print("Wrote %s (%d bytes)" % (a.out, len(out)))
        print("SHA-256: %s" % hashlib.sha256(out).hexdigest())
        return 0
    finally:
        try:
            ser.close()
        except Exception:
            pass


if __name__ == "__main__":
    raise SystemExit(main())
