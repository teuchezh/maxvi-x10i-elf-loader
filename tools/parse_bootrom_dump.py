#!/usr/bin/env python3
"""parse_bootrom_dump.py - turn the captured hex text of dump-rom-usb.S into binary.

The stub prints lines like:  "e1","a0","00","00",  (one byte per quoted hex pair)
Usage: python tools/parse_bootrom_dump.py firmware/bootrom_dump.txt firmware/bootrom_0xfff00000.bin
"""
import hashlib
import re
import sys


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    raw = open(sys.argv[1], "rb").read()
    vals = re.findall(rb'"([0-9A-Fa-f]{2})"', raw)
    data = bytes(int(v, 16) for v in vals)
    open(sys.argv[2], "wb").write(data)
    print("bytes: %d (0x%X), expected 0x8800=%d" % (len(data), len(data), 0x8800))
    print("SHA-256:", hashlib.sha256(data).hexdigest())
    return 0 if len(data) == 0x8800 else 1


if __name__ == "__main__":
    raise SystemExit(main())
