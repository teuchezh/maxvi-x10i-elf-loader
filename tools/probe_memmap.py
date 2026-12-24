#!/usr/bin/env python3
"""probe_memmap.py - read-only memory map probe through BootROM command 0xD1.

Fresh BootROM session (no remap register writes, no writes at all): asks the
BootROM to read a few words at a list of candidate addresses and prints the
raw response.  A normal answer is 20 bytes for 4 words:
    status(2) + 4 data words (4 bytes each, byte-swapped on the wire) + status(2)
Anything shorter (e.g. "1d 08") means the BootROM refused / could not read.

Stops early if the BootROM stops answering (then power-cycle the phone).
"""
import argparse
import struct
import sys
import time

import serial

ADDRESSES = [
    # on-chip SRAM beyond the 0x70006000..0x7000AFFF area used so far
    0x7000A000, 0x7000B000, 0x7000C000, 0x7000D000, 0x7000E000, 0x7000F000,
    0x70010000, 0x70020000, 0x70040000, 0x70080000,
    # possible PSRAM / RAM regions in the default memory map
    0x00000000, 0x00001000, 0x00010000, 0x00100000, 0x00200000, 0x003FF000,
    0x00400000, 0x00800000, 0x00C00000, 0x04000000,
    0x08000000, 0x0C000000, 0x20000000, 0x40000000, 0x60000000,
    # SPI XIP window and config block
    0x10000000, 0x10000028, 0x80000000, 0x80000008,
]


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


def main():
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except Exception:
        pass
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("port")
    ap.add_argument("--words", type=int, default=4)
    ap.add_argument("--addresses", nargs="*", help="override address list (hex)")
    a = ap.parse_args()
    words = a.words
    addrs = [int(x, 0) for x in a.addresses] if a.addresses else ADDRESSES

    print("Read-only memory probe via BootROM 0xD1 (no writes, fresh BootROM session).")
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
            if read_some(ser, 1, 0.3) != bytes([rx]):
                raise SystemExit("banner handshake failed")
        print("BootROM handshake ok\n")

        for addr in addrs:
            pkt = b"\xD1" + struct.pack(">II", addr, words)
            ser.reset_input_buffer()
            ser.write(pkt)
            echo = read_some(ser, len(pkt), 0.5)
            if echo != pkt:
                print("0x%08X  echo mismatch (%s) - BootROM stopped answering? aborting" % (addr, echo.hex()))
                break
            data = read_some(ser, 4 + words * 4, 0.6)
            if len(data) == 4 + words * 4:
                words_le = struct.unpack_from("<%dI" % words, data, 2)
                print("0x%08X  OK   status=%s  data: %s" % (
                    addr, data[:2].hex(), " ".join("%08X" % w for w in words_le)))
            else:
                print("0x%08X  ---  %d/%d bytes: %s" % (addr, len(data), 4 + words * 4, data.hex()))
                if len(data) == 0:
                    print("        (no answer at all - aborting; power-cycle the phone)")
                    break
        print("\nDone. Power-cycle the phone (pull the battery) to leave BootROM mode.")
        return 0
    finally:
        try:
            ser.close()
        except Exception:
            pass


if __name__ == "__main__":
    raise SystemExit(main())
