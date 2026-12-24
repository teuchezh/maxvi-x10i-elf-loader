#!/usr/bin/env python3
"""Decode the MediaTek `CATD` v5 NVRAM/Catcher database (BPLGUInfoCustomAppSrcP_*).

Format (confirmed against META_DLL.dll, see docs/reverse/catd-and-integration.md):

    offset 0x00  char[4]  "CATD"
    offset 0x04  u32      version = 5
    offset 0x08  u32      0 (reserved; must be 0 for v5)
    offset 0x0C  u32      compressed_size  (= file_size - 20)
    offset 0x10  ...      payload: RC4(key) -> zlib stream (78 5e ...)
    end - 4      u32      uncompressed_size (little endian)

`key` is a fixed 256-byte table in META_DLL.dll at VA 0x5287AD4 (RVA 0x287AD4).
The DLL's CGen runtime RC4-inits with it (RC4 KSA + PRGA, no drop bytes),
then calls zlib 1.2.5 uncompress into a buffer of `uncompressed_size`.
The key below is that same 256-byte table; --meta-dll re-reads it from the
DLL shipped with the official firmware.

Result: a 23 354 172-byte CGen "Catcher database" (type/enum/struct/trace
definitions of the MAUI+baseband project; no code, no addresses, no UI text).

Usage:
  python tools/reverse/catd.py info
  python tools/reverse/catd.py extract -o C:/Users/teuch/AppData/Local/Temp/opencode/catd_work
  python tools/reverse/catd.py strings -m "APP_EBOOK|mmi_app_launch" -i --limit 20
  python tools/reverse/catd.py enum --prefix APP_ --limit 30
  python tools/reverse/catd.py find APP_EBOOK
"""
from __future__ import annotations

import argparse
import glob
import hashlib
import os
import re
import struct
import sys
import zlib

_HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(_HERE, "..", ".."))
META_KEY_VA = 0x5287AD4
KEY_LEN = 256
# 256-byte RC4 key as found at META_DLL.dll VA 0x5287AD4 (RVA 0x287AD4).
EMBEDDED_KEY = bytes.fromhex(
    "010000eb068d86200100008b54241452508bcfe8b87bfeff8b864c0100006a048d4c240c40518bcf89442410e89f7bfeff"
    "83be500100001072088b863c010000eb068d863c0100008b54240852508bcfe87b7bfeff8b86680100006a048d4c2410"
    "40518bcf89442414e8627bfeff83be6c0100001072088b8658010000eb068d86580100008b54240c52508bcfe83e7bfe"
    "ff6a04568bcfe8347bfeff8d86fc000000508d8edc000000518d969c000000528d467c5083c65c5657e8f167000083c4"
    "0850e8e867000083c40850e85f12000083c40850e82625000083c40850e89d76000083c4085e8bc75f83c408c3cccc83"
    "ec108b442414535556578bf1508d4c"
)


def default_catd_path() -> str:
    hits = glob.glob(os.path.join(REPO, "firmware", "x10i_v1.0", "*", "BPLGUInfo*"))
    if not hits:
        raise FileNotFoundError("BPLGUInfoCustomAppSrcP_* not found under firmware/x10i_v1.0")
    return hits[0]


def meta_dll_path() -> str | None:
    hits = glob.glob(os.path.join(REPO, "firmware", "x10i_v1.0", "*", "output", "META_DLL.dll"))
    return hits[0] if hits else None


def key_from_meta_dll(path: str) -> bytes:
    """Extract the 256-byte key from META_DLL.dll (PE: VA 0x5287AD4, imagebase 0x5000000)."""
    b = open(path, "rb").read()
    pe = struct.unpack_from("<I", b, 0x3C)[0]
    ns = struct.unpack_from("<H", b, pe + 6)[0]
    optsz = struct.unpack_from("<H", b, pe + 20)[0]
    opt = pe + 24
    base = struct.unpack_from("<I", b, opt + 28)[0]
    rva = META_KEY_VA - base
    for i in range(ns):
        so = opt + optsz + 40 * i
        vsize, va, rsize, roff = struct.unpack_from("<IIII", b, so + 8)
        if va <= rva < va + max(vsize, rsize):
            o = roff + rva - va
            return b[o:o + KEY_LEN]
    raise ValueError("key RVA not mapped in PE")


def parse_header(blob: bytes) -> dict:
    if len(blob) < 20 or blob[:4] != b"CATD":
        raise ValueError("not a CATD file")
    magic, ver, reserved, csize = struct.unpack_from("<4sIII", blob, 0)
    usize = struct.unpack_from("<I", blob, len(blob) - 4)[0]
    ok = (len(blob) - 20) == csize
    return {"magic": magic, "version": ver, "reserved": reserved,
            "compressed_size": csize, "uncompressed_size": usize,
            "file_size": len(blob), "size_field_ok": ok}


def rc4(key: bytes, data: bytes) -> bytes:
    S = list(range(256))
    j = 0
    for i in range(256):
        j = (j + S[i] + key[i % len(key)]) & 0xFF
        S[i], S[j] = S[j], S[i]
    out = bytearray(len(data))
    i = j = 0
    for n, b in enumerate(data):
        i = (i + 1) & 0xFF
        j = (j + S[i]) & 0xFF
        S[i], S[j] = S[j], S[i]
        out[n] = b ^ S[(S[i] + S[j]) & 0xFF]
    return bytes(out)


def decode(blob: bytes, key: bytes = EMBEDDED_KEY) -> bytes:
    h = parse_header(blob)
    if h["version"] != 5:
        raise ValueError(f"unsupported CATD version {h['version']} (only v5)")
    if h["reserved"] != 0:
        raise ValueError(f"CATD v5 reserved field is {h['reserved']:#x}, expected 0")
    payload = blob[16:len(blob) - 4]
    if len(payload) != h["compressed_size"]:
        raise ValueError("compressed_size field does not match file layout")
    plain = rc4(key, payload)
    if plain[:1] != b"\x78":
        raise ValueError(f"RC4 result is not a zlib stream (first byte {plain[:1].hex()})")
    out = zlib.decompress(plain)
    if len(out) != h["uncompressed_size"]:
        raise ValueError(f"decoded size {len(out)} != trailing size {h['uncompressed_size']}")
    return out


def iter_enum_runs(data: bytes, prefix: bytes | None = None, min_len: int = 2,
                   max_len: int = 80):
    """CGen enum records are contiguous {u32 len; char name[len]; u32 value}."""
    n = len(data)
    i = 0
    runs = []
    cur = []
    while i + 8 <= n:
        L = struct.unpack_from("<I", data, i)[0]
        if min_len <= L <= max_len and i + 4 + L + 4 <= n and data[i + 4 + L - 1] == 0:
            name = data[i + 4:i + 4 + L - 1]
            ok = all(48 <= c <= 57 or 65 <= c <= 90 or 97 <= c <= 122 or c == 95 for c in name)
            if ok and (prefix is None or name.startswith(prefix)):
                val = struct.unpack_from("<I", data, i + 4 + L)[0]
                cur.append((i, name.decode("ascii"), val))
                i += 4 + L + 4
                continue
        if cur:
            runs.append(cur)
            cur = []
        i += 1
    if cur:
        runs.append(cur)
    return runs


def cmd_info(a) -> int:
    blob = open(a.file, "rb").read()
    h = parse_header(blob)
    for k, v in h.items():
        print(f"{k}: {v:#x}" if isinstance(v, int) else f"{k}: {v}")
    key = EMBEDDED_KEY
    if a.meta_dll:
        key = key_from_meta_dll(a.meta_dll)
        print(f"key from {a.meta_dll}: {key[:8].hex()}... ({len(key)} bytes)")
    out = decode(blob, key)
    print(f"decoded: {len(out)} bytes sha256={hashlib.sha256(out).hexdigest()}")
    return 0


def cmd_extract(a) -> int:
    blob = open(a.file, "rb").read()
    key = key_from_meta_dll(a.meta_dll) if a.meta_dll else EMBEDDED_KEY
    out = decode(blob, key)
    os.makedirs(a.output, exist_ok=True)
    dst = os.path.join(a.output, a.name)
    with open(dst, "wb") as f:
        f.write(out)
    print(f"wrote {dst} ({len(out)} bytes) sha256={hashlib.sha256(out).hexdigest()}")
    return 0


def _load_decoded(a) -> bytes:
    if a.decoded:
        return open(a.decoded, "rb").read()
    return decode(open(a.file, "rb").read())


def cmd_strings(a) -> int:
    data = _load_decoded(a)
    rx = re.compile(a.match.encode("latin-1"), re.I if a.ignore_case else 0) if a.match else None
    n = 0
    for m in re.finditer(rb"[ -~]{%d,}" % a.min_len, data):
        if rx and not rx.search(m.group()):
            continue
        print(f"{m.start():#08x} {m.group().decode('latin-1')[:a.max_chars]}")
        n += 1
        if n >= a.limit:
            break
    return 0


def cmd_enum(a) -> int:
    data = _load_decoded(a)
    prefix = a.prefix.encode("ascii") if a.prefix else None
    runs = iter_enum_runs(data, prefix)
    runs.sort(key=len, reverse=True)
    for run in runs[:a.runs]:
        if len(run) < 2:
            continue
        print(f"# run @{run[0][0]:#x}..{run[-1][0]:#x}: {len(run)} entries "
              f"({run[0][1]} .. {run[-1][1]})")
        for off, name, val in run[:a.limit]:
            print(f"  {name} = {val:#06x}   ; @{off:#x}")
    return 0


def cmd_find(a) -> int:
    data = _load_decoded(a)
    pat = a.text.encode("latin-1")
    pos = 0
    n = 0
    while True:
        i = data.find(pat, pos)
        if i < 0:
            break
        lo = max(0, i - 24)
        ctx = data[lo:i + len(pat) + 24]
        txt = "".join(chr(c) if 32 <= c < 127 else "." for c in ctx)
        print(f"{i:#08x}  {txt}")
        pos = i + 1
        n += 1
        if n >= a.limit:
            break
    print(f"({n} hit(s){'+' if n >= a.limit else ''})")
    return 0


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--file", default=None, help="BPLGUInfo file (default: firmware/x10i_v1.0/*/BPLGUInfo*)")
    ap.add_argument("--meta-dll", default=None, help="read the RC4 key from META_DLL.dll instead of the embedded copy")
    sub = ap.add_subparsers(dest="cmd", required=True)

    s = sub.add_parser("info"); s.set_defaults(func=cmd_info)
    s = sub.add_parser("extract")
    s.add_argument("-o", "--output", default=os.path.join(os.environ.get("TEMP", "."), "catd_work"))
    s.add_argument("--name", default="bplgu_decoded.bin")
    s.set_defaults(func=cmd_extract)

    s = sub.add_parser("strings")
    s.add_argument("--decoded", default=None, help="use an already extracted database instead of decoding")
    s.add_argument("-m", "--match", default=None)
    s.add_argument("-i", "--ignore-case", action="store_true")
    s.add_argument("--min-len", type=int, default=6)
    s.add_argument("--max-chars", type=int, default=120)
    s.add_argument("--limit", type=int, default=100)
    s.set_defaults(func=cmd_strings)

    s = sub.add_parser("enum")
    s.add_argument("--decoded", default=None)
    s.add_argument("--prefix", default=None, help="only entries starting with this prefix (e.g. APP_)")
    s.add_argument("--runs", type=int, default=5, help="print this many largest enum runs")
    s.add_argument("--limit", type=int, default=30, help="entries printed per run")
    s.set_defaults(func=cmd_enum)

    s = sub.add_parser("find")
    s.add_argument("text")
    s.add_argument("--decoded", default=None)
    s.add_argument("--limit", type=int, default=20)
    s.set_defaults(func=cmd_find)

    a = ap.parse_args(argv)
    if a.file is None:
        a.file = default_catd_path()
    if a.meta_dll is None and a.cmd in ("info", "extract"):
        # use the key shipped in META_DLL if it is available; embedded key is the fallback
        p = meta_dll_path()
        if p:
            try:
                if key_from_meta_dll(p) == EMBEDDED_KEY:
                    a.meta_dll = None  # identical; no need
            except Exception:
                pass
    return a.func(a)


if __name__ == "__main__":
    sys.exit(main())
