#!/usr/bin/env python3
"""bootrom_probe.py - read-only experiments: which commands can read which memory?

The 0xA2 ("old read16") request to 0xFFF00000 returned no data in the first
attempt.  This probe tries a few safe read-only requests in one BootROM
session and prints the raw answers so we can see what the BootROM supports:

  * 0xA2 old read16 at the config block 0x80000008 (known to work)
  * 0xA2 at 0xFFF00000 with 1, 16 and 256 words
  * 0xD1 new read32 at 0xFFF00000 with 1 and 16 words
  * 0xD1 at 0x70000000 (on-chip SRAM)

Nothing is written to the phone.  Run it, then put the phone into BootROM mode.
"""
import argparse
import struct
import sys
import time

import serial


def read_some(ser, n, timeout=0.6):
    ser.timeout = timeout
    data = b""
    end = time.time() + timeout + 0.2
    while len(data) < n and time.time() < end:
        chunk = ser.read(n - len(data))
        if not chunk:
            break
        data += chunk
    return data


def send_pkt(ser, pkt):
    ser.reset_input_buffer()
    ser.write(pkt)
    echo = read_some(ser, len(pkt), 0.5)
    return echo


def hexs(b, limit=64):
    s = b[:limit].hex(" ")
    return s + (" ...(%d bytes)" % len(b) if len(b) > limit else "")


def try_a2(ser, addr, words):
    pkt = b"\xA2" + struct.pack(">II", addr, words)
    echo = send_pkt(ser, pkt)
    print("  A2 addr=0x%08X words=%-4d echo=%s" % (addr, words, "ok" if echo == pkt else "MISMATCH " + echo.hex()))
    if echo != pkt:
        return None
    data = read_some(ser, words * 2, 0.6)
    print("     -> %d/%d bytes: %s" % (len(data), words * 2, hexs(data)))
    return data


def try_d1(ser, addr, words):
    pkt = b"\xD1" + struct.pack(">II", addr, words)
    echo = send_pkt(ser, pkt)
    print("  D1 addr=0x%08X words=%-4d echo=%s" % (addr, words, "ok" if echo == pkt else "MISMATCH " + echo.hex()))
    if echo != pkt:
        return None
    data = read_some(ser, 4 + words * 4, 0.8)
    print("     -> %d/%d bytes: %s" % (len(data), 4 + words * 4, hexs(data)))
    return data


def main():
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except Exception:
        pass
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("port")
    a = ap.parse_args()

    print("Turn the phone OFF, hold the green Call key, plug the USB cable in, hold 3-5 s.\n")
    ser = None
    while ser is None:
        try:
            ser = serial.Serial(a.port, 115200, timeout=0.2, write_timeout=2.0, rtscts=True, dsrdtr=True)
        except Exception:
            time.sleep(0.05)
    try:
        deadline = time.time() + 20.0
        while True:
            if time.time() > deadline:
                raise SystemExit("no BootROM answer")
            ser.write(b"\xA0")
            if read_some(ser, 1, 0.15) == b"\x5F":
                break
        for tx, rx in zip(b"\x0A\x50\x05", b"\xF5\xAF\xFA"):
            ser.write(bytes([tx]))
            r = read_some(ser, 1, 0.3)
            if r != bytes([rx]):
                raise SystemExit("banner handshake failed at %02X: %s" % (tx, r.hex()))
        print("BootROM handshake ok")

        print("[1] sanity: config block")
        try_a2(ser, 0x80000008, 1)
        try_a2(ser, 0x80000000, 1)

        print("[2] BootROM via 0xA2 (old read16)")
        for words in (1, 16, 256):
            d = try_a2(ser, 0xFFF00000, words)
            if d is None or len(d) != words * 2:
                print("     (no/short data, stop 0xA2 series)")
                break

        print("[3] BootROM via 0xD1 (new read32)")
        for words in (1, 16):
            d = try_d1(ser, 0xFFF00000, words)
            if d is None or len(d) != 4 + words * 4:
                print("     (no/short data, stop 0xD1 series)")
                break

        print("[4] on-chip SRAM via 0xD1")
        try_d1(ser, 0x70000000, 4)
        print("\nDone. Power-cycle the phone (pull the battery) to leave BootROM mode.")
        return 0
    finally:
        try:
            ser.close()
        except Exception:
            pass


if __name__ == "__main__":
    raise SystemExit(main())
