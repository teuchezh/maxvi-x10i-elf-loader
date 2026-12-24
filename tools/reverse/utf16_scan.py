#!/usr/bin/env python3
"""Scan binaries for UTF-16LE (and/or ASCII) strings, e.g. menu / UI text.

MAXVI X10i static note: menu texts were NOT found in plaintext in ALICE, ROM,
the flash dump or the (decrypted) BPLGUInfo database.  This script is the
reproducible check for that negative result and a tool for future dumps
(e.g. a RAM dump of the booted OS or a future unpacked ROM block).

Usage:
  python tools/reverse/utf16_scan.py firmware/x10i_alice_decoded.bin --alice -m "menu|settings" -i
  python tools/reverse/utf16_scan.py path/to/dump.bin --base 0x70000000 -m "File manager|Settings" -i
  python tools/reverse/utf16_scan.py a.bin b.bin --ascii -m "App|Menu" --stats
  python tools/reverse/utf16_scan.py dump.bin --min 6 --cyrillic     # only UTF-16 runs with Cyrillic

A UTF-16LE run is a maximal sequence of >= --min code units where every unit
is printable (0x20..0x7E, 0xA0..0xD7FF, 0xE000..0xFFFD) and (unless
--cyrillic) contains at least one ASCII-range letter/digit/punctuation.
"""
from __future__ import annotations

import argparse
import os
import re
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(_HERE, "..", ".."))
ALICE_BASE = 0x1018A480
ROM_BASE = 0x1000B000

PRESETS = {
    "alice": os.path.join(REPO, "firmware", "x10i_alice_decoded.bin"),
    "flash": os.path.join(REPO, "firmware", "flash_original_4mb.bin"),
}


def _rom_path() -> str | None:
    d = os.path.join(REPO, "firmware", "x10i_v1.0")
    if not os.path.isdir(d):
        return None
    for s in os.listdir(d):
        p = os.path.join(d, s, "ROM")
        if os.path.isfile(p):
            return p
    return None


def _printable(cp: int) -> bool:
    return (0x20 <= cp <= 0x7E) or (0xA0 <= cp <= 0xD7FF) or (0xE000 <= cp <= 0xFFFD)


def iter_utf16(data: bytes, minlen: int = 4):
    """Yield (offset, text).  Scans on every 2-byte alignment 0 and 1."""
    n = len(data)
    for align in (0, 1):
        i = align
        start = -1
        units: list[int] = []
        while i + 1 < n:
            cp = data[i] | (data[i + 1] << 8)
            if _printable(cp):
                if start < 0:
                    start = i
                    units = []
                units.append(cp)
            else:
                if len(units) >= minlen:
                    yield start, "".join(chr(c) for c in units)
                    units = []
                start = -1
            i += 2
        if len(units) >= minlen:
            yield start, "".join(chr(c) for c in units)


def iter_ascii(data: bytes, minlen: int = 4):
    for m in re.finditer(rb"[ -~]{%d,}" % minlen, data):
        yield m.start(), m.group().decode("latin-1")


def scan(data: bytes, args) -> int:
    rx = re.compile(args.match, re.I if args.ignore_case else 0) if args.match else None
    has_cyr = re.compile("[\u0400-\u04FF]")
    has_ascii = re.compile(r"[A-Za-z0-9]")
    total = 0
    shown = 0
    per_kind = {}

    def consider(kind, off, text):
        nonlocal total, shown
        if args.cyrillic and not has_cyr.search(text):
            return
        if kind == "utf16" and args.cyrillic is False and not has_ascii.search(text) and not args.all:
            # keep punctuation-only runs out unless --all
            return
        if rx and not rx.search(text):
            return
        total += 1
        per_kind[kind] = per_kind.get(kind, 0) + 1
        if args.stats:
            return
        if shown >= args.limit:
            return
        shown += 1
        va = f" va={args.base + off:#010x}" if args.base is not None else ""
        print(f"{off:#08x}{va} {kind} len={len(text):<3} {text[:args.max_chars]!r}")

    for off, text in iter_utf16(data, args.min):
        consider("utf16", off, text)
    if args.ascii:
        for off, text in iter_ascii(data, args.min):
            consider("ascii", off, text)
    if args.stats:
        print(f"matches: {total} {per_kind}")
    elif total > shown:
        print(f"... {total - shown} more matches (use --stats for counts, --limit N)")
    return total


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("files", nargs="*", help="binary files; presets: alice, rom, flash")
    ap.add_argument("--alice", action="store_true", help="preset: decoded ALICE image (base 0x1018A480)")
    ap.add_argument("--rom", action="store_true", help="preset: official ROM file (base 0x1000B000)")
    ap.add_argument("--flash", action="store_true", help="preset: 4 MiB flash dump")
    ap.add_argument("--base", type=lambda s: int(s, 0), default=None, help="VA of file offset 0 for --va output")
    ap.add_argument("--ascii", action="store_true", help="also scan ASCII runs (same --min/--match)")
    ap.add_argument("--all", action="store_true", help="keep UTF-16 runs without ASCII letters/digits")
    ap.add_argument("--cyrillic", action="store_true", default=None, help="only UTF-16 runs containing Cyrillic")
    ap.add_argument("-m", "--match", default=None, help="regex filter (ASCII or Unicode)")
    ap.add_argument("-i", "--ignore-case", action="store_true")
    ap.add_argument("--min", type=int, default=4, help="minimum run length (default 4)")
    ap.add_argument("--max-chars", type=int, default=120)
    ap.add_argument("--limit", type=int, default=200)
    ap.add_argument("--stats", action="store_true", help="only print match counts")
    a = ap.parse_args(argv)

    jobs: list[tuple[str, str, int | None]] = []
    if a.alice:
        jobs.append(("alice", PRESETS["alice"], ALICE_BASE))
    if a.rom:
        p = _rom_path()
        if not p:
            print("ROM file not found", file=sys.stderr)
            return 2
        jobs.append(("rom", p, ROM_BASE))
    if a.flash:
        jobs.append(("flash", PRESETS["flash"], 0))
    for f in a.files:
        if f in ("alice", "rom", "flash"):
            if f == "rom":
                p = _rom_path()
                jobs.append(("rom", p, ROM_BASE))
            else:
                jobs.append((f, PRESETS[f], ALICE_BASE if f == "alice" else 0))
        else:
            jobs.append((f, f, a.base))
    if not jobs:
        ap.error("no files (use --alice/--rom/--flash or positional paths)")
    for label, path, base in jobs:
        try:
            data = open(path, "rb").read()
        except OSError as e:
            print(f"{label}: {e}", file=sys.stderr)
            continue
        print(f"== {label} ({len(data)} bytes) base={hex(base) if base is not None else None}")
        # per-file base: explicit --base wins for positional files
        if a.base is not None and label not in ("alice", "rom", "flash"):
            base = a.base
        saved = a.base
        a.base = base
        scan(data, a)
        a.base = saved
    return 0


if __name__ == "__main__":
    sys.exit(main())
