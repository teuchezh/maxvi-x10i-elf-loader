#!/usr/bin/env python3
"""dump_flash.py - robust read-only flash dump for MT626x via BootROM (mtreader).

This is a thin wrapper around the vendored `mtreader.py` (Unlicense,
github.com/bringupmre/mtreader).  It differs from the original CLI in that:

  * the BootROM port on this phone lives only a few seconds per connection,
    so the handshake is retried until the device answers;
  * the serial timeout is raised for bulk reads;
  * the dump is written to <out>.partial and renamed to <out> only after the
    whole range was read and its size verified;
  * SHA-256 of the result is printed.

NOTHING IS WRITTEN TO THE PHONE.  The only non-read commands sent are the
same register writes mtreader always does (disable watchdogs, enable download
mode, map ROM at address 0) plus the final hardware reset.

Usage:
    python tools/dump_flash.py COM16 firmware/flash_original_4mb.bin 0 0x400000

Start the command FIRST, then put the phone into BootROM mode:
    phone off -> hold green Call key -> plug USB cable -> keep holding 3-5 s.
"""
import argparse
import hashlib
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from mtreader import MTreader  # noqa: E402


def auto_int(x):
    return int(x, 0)


def handshake(m, deadline):
    """Wait for 0x5F, then send the mtreader init sequence. Raises on loss."""
    while time.time() < deadline:
        r = m.send(b"\xA0", 1)
        if r == b"\x5F":
            break
    else:
        raise TimeoutError("no BootROM answer (0x5F) within %.0f s" % (deadline - time.time() + 0))
    r = m.send(b"\x0A\x50\x05", 3)
    if r != b"\xF5\xAF\xFA":
        raise RuntimeError("unexpected init answer: %r" % (r,))
    chip = m.read16(0x80000008)[0]
    m.write16(0xA0030000, 0x2200)  # disable system watchdog
    m.write16(0xA0700A28, 0x8000)  # enable USB download mode
    m.write16(0xA0700A24, 2)       # disable battery watchdog
    m.write32(0xA0510000, 2)       # map ROM from address 0
    return chip


def main():
    if sys.platform == "win32":
        try:
            import ctypes
            ctypes.windll.kernel32.SetConsoleOutputCP(65001)
        except Exception:
            pass
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except Exception:
        pass

    ap = argparse.ArgumentParser(description="Read-only MT626x flash dump via BootROM")
    ap.add_argument("port", help="COM port of the BootROM/preloader (e.g. COM16)")
    ap.add_argument("out", help="output file for the dump")
    ap.add_argument("start", type=auto_int, nargs="?", default=0, help="start offset (default 0)")
    ap.add_argument("length", type=auto_int, nargs="?", default=0x400000, help="length in bytes (default 4 MiB)")
    ap.add_argument("-bs", "--block-size", type=auto_int, default=1024, help="readback block size (default 1024)")
    ap.add_argument("--attempts", type=int, default=20, help="how many phone reconnects to try")
    ap.add_argument("--wait", type=float, default=120.0, help="seconds to wait for the port in total")
    args = ap.parse_args()

    if args.length <= 0 or args.length % 4 != 0 or args.block_size % 4 != 0:
        print("length and block size must be positive multiples of 4")
        return 2

    partial = args.out + ".partial"
    print("Read-only dump: port %s, range 0x%X..0x%X (%d bytes), block %d"
          % (args.port, args.start, args.start + args.length, args.length, args.block_size))
    print("Turn the phone OFF, hold the green Call key, plug the USB cable in,")
    print("and keep holding the key for 3-5 seconds after the port appears.\n")

    total_wait = args.wait
    last_err = None
    for attempt in range(1, args.attempts + 1):
        m = MTreader(args.port)          # blocks until the COM port can be opened
        m.s.timeout = 0.1
        try:
            print("Attempt %d: waiting for BootROM handshake..." % attempt)
            chip = handshake(m, time.time() + min(15.0, total_wait))
            print("Connected, chip id: 0x%04X" % chip)
            m.s.timeout = 5.0
            out = open(partial, "wb")
            addr = args.start
            left = args.length
            done = 0
            t0 = time.time()
            try:
                while left > 0:
                    rsize = min(left, args.block_size)
                    chunk = m.read32(addr, rsize >> 2, "<")
                    # chunk = (echo_hi, words..., echo_lo); words are 32-bit LE
                    payload = struct_pack_words(chunk[1:-1])
                    out.write(payload)
                    addr += rsize
                    left -= rsize
                    done += rsize
                    if (done // args.block_size) % 64 == 0:
                        ds = max(time.time() - t0, 1e-3)
                        sys.stdout.write("\r  %6.2f%%  %d / %d bytes  (%.1f KiB/s)"
                                         % (100.0 * done / args.length, done, args.length, done / ds / 1024.0))
                        sys.stdout.flush()
            finally:
                out.close()
            print()
        except Exception as e:  # noqa: BLE001
            last_err = e
            print("\nConnection lost/failed: %r" % (e,))
            try:
                m.s.close()
            except Exception:
                pass
            try:
                os.remove(partial)
            except OSError:
                pass
            if attempt < args.attempts:
                print("Reconnect the phone in BootROM mode; retrying...\n")
                continue
            break
        else:
            # Success: verify size, rename, report hash.
            got = os.path.getsize(partial)
            if got != args.length:
                print("Size mismatch: got %d, expected %d" % (got, args.length))
                return 3
            os.replace(partial, args.out)
            h = hashlib.sha256()
            with open(args.out, "rb") as f:
                for blk in iter(lambda: f.read(1 << 20), b""):
                    h.update(blk)
            print("Dump complete: %s (%d bytes)" % (args.out, got))
            print("SHA-256: %s" % h.hexdigest())
            try:
                m.reset()
            except Exception as e:  # noqa: BLE001
                print("(reset command not acknowledged: %r - you can unplug the cable)" % (e,))
            m.s.close()
            return 0

    print("\nDump failed: %r" % (last_err,))
    print("Make sure the COM port name is still %s (check with tools\\phone_probe.py)." % args.port)
    return 1


def struct_pack_words(words):
    """Same byte order as mtreader.read_flash: words were unpacked little-endian
    from the BROM reply and are written back big-endian, which restores the
    original flash byte order."""
    import struct
    return struct.pack(">" + "L" * len(words), *words)


if __name__ == "__main__":
    raise SystemExit(main())
