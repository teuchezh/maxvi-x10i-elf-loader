#!/usr/bin/env python3
"""test_fat_smoke.py - host-side smoke test for tools/stage2/fat_ro.c.

Builds fat_ro.c for ARM (arm-none-eabi-gcc, -Os, no libc) together with a tiny
fake-SD harness, then runs the real compiled code under Unicorn against
synthetic FAT16 (superfloppy) and FAT32 (MBR partition at a non-zero LBA,
chained directories, high cluster numbers, files spanning many clusters)
disk images.  Checks geometry, directory listings, 8.3/LFN/volume/deleted
filtering, open/read/seek, clipping by file size, corrupt chains and all
mount error codes.

Requirements: arm-none-eabi-gcc (ARM_GCC, PATH or xpack glob) and
"pip install unicorn".  Nothing here touches the phone.

Usage:
    python tools/test_fat_smoke.py
"""
import glob
import os
import shutil
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
STAGE2 = os.path.join(ROOT, "tools", "stage2")
HERE = os.path.join(ROOT, "build", "fat_smoke")
HOST_C = r'''/*
 * fat_host.c - host-side harness for emulating fat_ro.c under Unicorn.
 * Provides fake SD functions backed by a disk image mapped at DISK_BASE and
 * small wrappers that Python can call through the emulator.
 */
#include <stdint.h>
#include "fat_ro.h"

#define DISK_BASE 0x20000000u
#define OUT_MAX   128

uint32_t host_disk_sectors;

int sd_init(void) { return SD_OK; }
int sd_is_sdhc(void) { return 1; }
int sd_last_error(void) { return -99; }
int sd_read_sector(uint32_t lba, void *buf)
{
    const uint8_t *src;
    uint8_t *d = (uint8_t *)buf;
    uint32_t i;

    if (lba >= host_disk_sectors) {
        return SD_E_CMD17;
    }
    src = (const uint8_t *)(DISK_BASE + lba * 512u);
    for (i = 0; i < 512u; i++) {
        d[i] = src[i];
    }
    return SD_OK;
}

struct rec {
    char name[13];
    char long_name[64];
    uint8_t attr;
    uint8_t pad[2];
    uint32_t cluster;
    uint32_t size;
};
struct rec g_records[OUT_MAX];
uint32_t g_rec_count;
uint32_t g_cb_stop_after;   /* 0 = never stop */

static int cb(const fat_entry_t *e, void *user)
{
    uint32_t i;

    (void)user;
    if (g_rec_count < OUT_MAX) {
        for (i = 0; i < 13u; i++) {
            g_records[g_rec_count].name[i] = e->name[i];
        }
        for (i = 0; i < 64u; i++) {
            g_records[g_rec_count].long_name[i] = e->long_name[i];
        }
        g_records[g_rec_count].attr = e->attr;
        g_records[g_rec_count].cluster = e->cluster;
        g_records[g_rec_count].size = e->size;
        g_rec_count++;
    }
    if (g_cb_stop_after != 0u && g_rec_count >= g_cb_stop_after) {
        return 1;
    }
    return 0;
}

int t_list(const char *path)
{
    g_rec_count = 0;
    return fat_list_dir(path, cb, 0);
}

static fat_file_t g_f;
static uint8_t g_buf[4096];

int t_open(const char *path) { return fat_open(path, &g_f); }
int t_seek(uint32_t pos) { uint32_t p = pos; return fat_seek(&g_f, p); }
int t_read(uint32_t len) { uint32_t l = len; return fat_read(&g_f, g_buf, l); }
uint32_t t_pos(void) { return g_f.pos; }
uint32_t t_size(void) { return g_f.size; }
const uint8_t *t_buf(void) { return g_buf; }
const fat_vol_t *t_vol(void) { return fat_volume(); }
int t_detail(void) { return fat_last_detail(); }
int t_mount(void) { return fat_mount(); }
'''

import unicorn
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM
from unicorn.arm_const import (
    UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_SP,
    UC_ARM_REG_LR, UC_ARM_REG_PC,
)

LOAD_BASE = 0x00030000
RAM_SIZE = 0x01000000
STACK_TOP = 0x00800000
STR_ADDR = 0x00019000
SENTINEL = 0x00F00000
DISK_BASE = 0x20000000

# FAT error codes (must match fat_ro.h)
FAT_OK, FAT_E_ARG, FAT_E_NOMNT, FAT_E_SD, FAT_E_NOFS, FAT_E_NOPART = 0, -1, -2, -3, -4, -5
FAT_E_BADBPB, FAT_E_FAT12, FAT_E_NOTFOUND, FAT_E_NOTDIR, FAT_E_ISDIR, FAT_E_IO = -6, -7, -8, -9, -10, -11


def find_gcc():
    c = os.environ.get("ARM_GCC") or shutil.which("arm-none-eabi-gcc")
    if not c:
        c = glob.glob(os.path.join(os.environ.get("TEMP", ""), "opencode", "tools",
                                   "xpack-arm-none-eabi-gcc-*", "bin", "arm-none-eabi-gcc.exe"))[0]
    return c


def build():
    gcc = find_gcc()
    bindir = os.path.dirname(gcc)
    nm = os.path.join(bindir, "arm-none-eabi-nm")
    objcopy = os.path.join(bindir, "arm-none-eabi-objcopy")
    os.makedirs(HERE, exist_ok=True)
    host_c = os.path.join(HERE, "fat_host.c")
    if not os.path.exists(host_c) or open(host_c, encoding="utf-8").read() != HOST_C:
        with open(host_c, "w", encoding="utf-8", newline="\n") as f:
            f.write(HOST_C)
    ld = os.path.join(HERE, "link.ld")
    with open(ld, "w") as f:
        f.write("""
SECTIONS {
  . = 0x00030000;
  .text : { *(.text*) *(.rodata*) *(.data*) }
  . = ALIGN(4);
  _bss_start = .;
  .bss (NOLOAD) : { *(.bss*) *(COMMON) }
  . = ALIGN(4);
  _bss_end = .;
}
""")
    elf = os.path.join(HERE, "fat_test.elf")
    binf = os.path.join(HERE, "fat_test.bin")
    cmd = [gcc, "-march=armv5te", "-marm", "-mfloat-abi=soft", "-Os", "-ffreestanding",
           "-fno-builtin", "-fno-common", "-ffunction-sections", "-fdata-sections",
           "-Wall", "-Wextra", "-Werror", "-I", STAGE2, "-T", ld,
           "-nostdlib", "-nostartfiles", "-Wl,--build-id=none", "-Wl,-e,t_mount",
           "-Wl,-Map=" + os.path.join(HERE, "fat_test.map"),
           os.path.join(STAGE2, "fat_ro.c"), host_c,
           "-lgcc", "-o", elf]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        print(r.stdout, r.stderr)
        raise SystemExit("compile failed")
    subprocess.run([objcopy, "-O", "binary", elf, binf], check=True)
    syms = {}
    for line in subprocess.run([nm, elf], capture_output=True, text=True, check=True).stdout.splitlines():
        p = line.split()
        if len(p) == 3:
            try:
                syms[p[2]] = int(p[0], 16)
            except ValueError:
                pass
    return binf, syms


class Emu:
    def __init__(self, binf, syms):
        self.syms = syms
        self.uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        self.uc.mem_map(0, RAM_SIZE)
        self.uc.mem_write(LOAD_BASE, open(binf, "rb").read())
        self.uc.reg_write(UC_ARM_REG_SP, STACK_TOP - 0x100)
        self.disk_mapped = 0

    def load_disk(self, data, sectors=None):
        uc = self.uc
        if self.disk_mapped:
            uc.mem_unmap(DISK_BASE, self.disk_mapped)
        size = (len(data) + 0xFFF) & ~0xFFF
        uc.mem_map(DISK_BASE, size)
        uc.mem_write(DISK_BASE, bytes(data))
        self.disk_mapped = size
        if sectors is None:
            sectors = (len(data) + 511) // 512
        uc.mem_write(self.syms["host_disk_sectors"], struct.pack("<I", sectors))

    def call(self, name, *args):
        uc = self.uc
        for i, a in enumerate(args[:4]):
            uc.reg_write(UC_ARM_REG_R0 + i, a & 0xFFFFFFFF)
        uc.reg_write(UC_ARM_REG_LR, SENTINEL)
        uc.emu_start(self.syms[name], SENTINEL)
        v = uc.reg_read(UC_ARM_REG_R0)
        return v - (1 << 32) if v & 0x80000000 else v

    def call_str(self, name, s, *args):
        b = s.encode("ascii") + b"\0"
        self.uc.mem_write(STR_ADDR, b)
        return self.call(name, STR_ADDR, *args)

    def records(self):
        n = struct.unpack("<I", self.uc.mem_read(self.syms["g_rec_count"], 4))[0]
        raw = bytes(self.uc.mem_read(self.syms["g_records"], n * 88))
        out = []
        for i in range(n):
            name, lname, attr, clus, size = struct.unpack_from("<13s64sB2xII", raw, i * 88)
            out.append((name.split(b"\0")[0].decode("latin1"),
                        lname.split(b"\0")[0].decode("latin1"), attr, clus, size))
        return out

    def vol(self):
        raw = bytes(self.uc.mem_read(self.call("t_vol"), 48))
        f = struct.unpack("<BBBBHH10I", raw)
        keys = ["type", "spc", "shift", "fats", "reserved", "root_entries", "part_lba",
                "fat_lba", "fat_size", "root_lba", "root_sectors", "root_clus",
                "data_lba", "total", "clusters", "clus_bytes"]
        return dict(zip(keys, f))

    def read_file(self, path, chunk=100, size=None):
        rc = self.call_str("t_open", path)
        if rc != 0:
            return rc
        total = self.call("t_size") if size is None else size
        out = bytearray()
        while len(out) < total:
            n = self.call("t_read", min(chunk, total - len(out)))
            if n <= 0:
                raise AssertionError("read %s stopped at %d/%d rc=%d" % (path, len(out), total, n))
            addr = self.call("t_buf")
            out += bytes(self.uc.mem_read(addr, n))
        return bytes(out)


# ------------------------------------------------------------------ images
def put16(b, o, v):
    struct.pack_into("<H", b, o, v & 0xFFFF)


def put32(b, o, v):
    struct.pack_into("<I", b, o, v & 0xFFFFFFFF)


def dirent(name11, attr, cluster=0, size=0, ntres=0, first=None):
    e = bytearray(32)
    raw = name11.encode("ascii").ljust(11, b" ")[:11]
    e[0:11] = raw
    if first is not None:
        e[0] = first
    e[11] = attr
    e[12] = ntres
    put16(e, 20, (cluster >> 16) & 0xFFFF)
    put16(e, 26, cluster & 0xFFFF)
    put32(e, 28, size)
    return bytes(e)


def lfn_dummy():
    e = bytearray(32)
    e[0] = 0x41
    for i in range(1, 11):
        put16(e, i * 2, 0x0041 + i)
    e[11] = 0x0F
    e[12] = 0
    e[13] = 0
    for i in range(14, 26):
        put16(e, i, 0x0041)
    put16(e, 26, 0)
    put16(e, 28, 0)
    return bytes(e)


LFN_OFFS = [1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30]


def lfn_checksum(name11):
    raw = name11.encode("ascii").ljust(11, b" ")[:11]
    s = 0
    for b in raw:
        s = (((s & 1) << 7) + (s >> 1) + b) & 0xFF
    return s


def lfn_slot(seq_byte, checksum, units13):
    e = bytearray(32)
    e[0] = seq_byte & 0xFF
    e[11] = 0x0F
    e[12] = 0
    e[13] = checksum & 0xFF
    chunk = list(units13)[:13]
    chunk += [0xFFFF] * (13 - len(chunk))
    for k, off in enumerate(LFN_OFFS):
        put16(e, off, chunk[k])
    return bytes(e)


def lfn_entries(long_name, name11, checksum_delta=0):
    """VFAT LFN slots for long_name (on-disk order: last slot first)."""
    cs = lfn_checksum(name11) ^ checksum_delta
    units = [ord(c) for c in long_name] + [0]
    slots = (len(units) + 12) // 13
    out = []
    for seq in range(slots, 0, -1):
        chunk = units[(seq - 1) * 13:seq * 13]
        out.append(lfn_slot(seq | (0x40 if seq == slots else 0), cs, chunk))
    return out


def lfn_file(long_name, name11, attr, cluster=0, size=0, ntres=0, checksum_delta=0):
    return lfn_entries(long_name, name11, checksum_delta) + [
        dirent(name11, attr, cluster, size, ntres=ntres)]


def end_marker():
    return b"\0" * 32


def pattern(seed, n):
    return bytes(((seed * 37 + i * 11 + (i >> 8) * 3) & 0xFF) for i in range(n))


class Image:
    def __init__(self, total_sectors, part_lba=0):
        self.part_lba = part_lba
        self.total = total_sectors
        self.data = bytearray((part_lba + total_sectors) * 512)
        self.fat = []

    def sec(self, lba, off=0):
        return self.part_lba * 512 + lba * 512 + off

    def write(self, lba, off, b):
        o = self.sec(lba, off)
        self.data[o:o + len(b)] = b


def build_fat16():
    BPS, SPC, RSVD, NFATS, ROOT_ENT, TOT, FATSZ = 512, 4, 1, 2, 512, 65500, 64
    root_sec = (ROOT_ENT * 32 + 511) // 512
    first_data = RSVD + NFATS * FATSZ + root_sec
    clusters = (TOT - first_data) // SPC
    assert 4085 <= clusters < 65525, clusters
    img = Image(TOT)
    bs = bytearray(512)
    bs[0:3] = b"\xEB\x3C\x90"
    bs[3:11] = b"MSDOS5.0"
    put16(bs, 11, BPS); bs[13] = SPC; put16(bs, 14, RSVD); bs[16] = NFATS
    put16(bs, 17, ROOT_ENT); put16(bs, 19, TOT); bs[21] = 0xF8; put16(bs, 22, FATSZ)
    put16(bs, 24, 63); put16(bs, 26, 255); put32(bs, 28, 0); put32(bs, 32, 0)
    bs[36] = 0x80; bs[38] = 0x29; put32(bs, 39, 0x12345678)
    bs[43:54] = b"TESTVOL    "; bs[54:62] = b"FAT16   "
    bs[510] = 0x55; bs[511] = 0xAA
    img.write(0, 0, bs)

    fat = bytearray(FATSZ * 512)

    def setfat(c, v):
        put16(fat, c * 2, v)

    def alloc(chain):
        for a, b in zip(chain, chain[1:] + [None]):
            setfat(a, 0xFFFF if b is None else b)

    def clus_off(c):
        return (first_data + (c - 2) * SPC) * 512

    def write_file(chain, data):
        for i, c in enumerate(chain):
            chunk = data[i * SPC * 512:(i + 1) * SPC * 512]
            chunk = chunk + bytes([0xEE]) * (SPC * 512 - len(chunk))
            o = img.part_lba * 512 + clus_off(c)
            img.data[o:o + len(chunk)] = chunk

    def write_dir(chain, entries):
        blob = b"".join(entries)
        capacity = len(chain) * SPC * 512
        assert len(blob) <= capacity
        blob += bytes(capacity - len(blob))
        write_file(chain, blob)

    setfat(0, 0xFFF8)
    setfat(1, 0xFFFF)

    content = {}
    content["TEST.TXT"] = b"Hello from synthetic FAT16!\r\n" + bytes(range(32, 126)) + b"\r\n" * 3
    content["TEST.TXT"] = (content["TEST.TXT"] * 20)[:1500]
    content["INNER.TXT"] = pattern(1, 300)
    content["LEVEL3.TXT"] = b"hello, deep!"
    content["note.txt"] = b"hello"
    content["BIG.BIN"] = pattern(2, 9192)
    content["hello_app.elf"] = b"ELF-PAYLOAD-16"
    content["short.txt"] = b"short"
    content["cross_sector_file.txt"] = b"crossing"
    content["Second File.txt"] = b"second-long"
    content["inner_long_name.txt"] = b"inner-long"
    content["Long Name.txt"] = b"long in subdir"

    alloc([5, 7]); write_file([5, 7], content["TEST.TXT"])
    alloc([17]); write_file([17], content["note.txt"])
    alloc([8]); write_file([8], content["INNER.TXT"])
    alloc([15]); write_file([15], content["LEVEL3.TXT"])
    alloc([10, 11, 12, 13, 14]); write_file([10, 11, 12, 13, 14], content["BIG.BIN"])
    alloc([6]); alloc([9])
    alloc([18]); alloc([19]); alloc([20]); alloc([21]); alloc([22]); alloc([23]); alloc([24])
    write_dir([18], [
        dirent(".          ", 0x10, 18, 0),
        dirent("..         ", 0x10, 0, 0),
        *lfn_file("inner_long_name.txt", "INNERL~1TXT", 0x20, 19,
                  len(content["inner_long_name.txt"])),
        end_marker(),
    ])
    write_file([19], content["inner_long_name.txt"])
    write_file([20], content["Long Name.txt"])
    write_file([21], content["hello_app.elf"])
    write_file([22], content["cross_sector_file.txt"])
    write_file([23], content["Second File.txt"])
    write_file([24], content["short.txt"])

    # Broken LFN cases: wrong sequence, bad checksum, orphan slot, deleted slot.
    brk = lfn_entries("BROKEN_SEQ.txt", "BROKE~1 TXT")
    brk[1] = bytes([0x02]) + brk[1][1:]          # seq 2 where seq 1 expected
    orphan = lfn_entries("orphan_name.txt", "ORPHAN~1TXT")[-1]   # seq 1, no 0x40
    dr2, dr1 = lfn_entries("deleted_reset.txt", "DELRES~1TXT")
    dead = dirent("GONE    TXT", 0x20, 0, 0, first=0xE5)

    root = [
        dirent("TESTVOL", 0x08),
        lfn_dummy(),
        dirent("TEST    TXT", 0x20, 5, len(content["TEST.TXT"])),
        dirent("DELETED TXT", 0x20, 99, 123, first=0xE5),
        dirent("README  TXT", 0x20, 17, len(content["note.txt"]), ntres=0x18),
        dirent("SUBDIR     ", 0x10, 6, 0),
        dirent(".          ", 0x20, 0, 0),
        dirent("..         ", 0x20, 0, 0),
        dirent("EMPTY   BIN", 0x20, 0, 0),
        dirent("BIG     BIN", 0x20, 10, len(content["BIG.BIN"])),
        # idx 10..12: 2-slot LFN before 8.3 entry
        *lfn_file("hello_app.elf", "HELLO_~1ELF", 0x20, 21, len(content["hello_app.elf"])),
        # idx 13..14: 1-slot LFN (fits in one slot)
        *lfn_file("short.txt", "SHORT~1 TXT", 0x20, 24, len(content["short.txt"])),
        # idx 15..17: LFN chain crosses the sector boundary (15 -> 16)
        *lfn_file("Long Directory", "LONGDI~1", 0x10, 18, 0),
        # another LFN file with spaces, then a cross-boundary file
        *lfn_file("Second File.txt", "SECON~1 TXT", 0x20, 23, len(content["Second File.txt"])),
        *lfn_file("cross_sector_file.txt", "CROSS_~1TXT", 0x20, 22,
                  len(content["cross_sector_file.txt"])),
        # broken sequence -> 8.3 entry only, long_name == ""
        brk[0], brk[1], dirent("BROKE~1 TXT", 0x20, 0, 0),
        # bad checksum -> long_name == ""
        *lfn_file("bad_checksum.txt", "BADCKS~1TXT", 0x20, checksum_delta=1),
        # idx 27..28: orphan seq 1 without 0x40 -> long_name == ""
        orphan, dirent("ORPHAN~1TXT", 0x20, 0, 0),
        # idx 29..32: deleted slot in the middle breaks the chain
        dr2, dead, dr1, dirent("DELRES~1TXT", 0x20, 0, 0),
        end_marker(),
    ]
    img.write(RSVD + NFATS * FATSZ, 0, b"".join(root))
    write_dir([6], [
        dirent(".          ", 0x10, 6, 0),
        dirent("..         ", 0x10, 0, 0),
        dirent("INNER   TXT", 0x20, 8, len(content["INNER.TXT"])),
        dirent("DEEP       ", 0x10, 9, 0),
        *lfn_file("Long Name.txt", "LONGNA~1TXT", 0x20, 20, len(content["Long Name.txt"])),
        end_marker(),
    ])
    write_dir([9], [
        dirent(".          ", 0x10, 9, 0),
        dirent("..         ", 0x10, 6, 0),
        dirent("LEVEL3  TXT", 0x20, 15, len(content["LEVEL3.TXT"])),
        end_marker(),
    ])
    for i in range(NFATS):
        img.write(RSVD + i * FATSZ, 0, fat)
    expect_vol = dict(type=16, spc=SPC, shift=2, fats=NFATS, reserved=RSVD, root_entries=ROOT_ENT,
                      part_lba=0, fat_lba=RSVD, fat_size=FATSZ, root_lba=RSVD + NFATS * FATSZ,
                      root_sectors=root_sec, root_clus=0, data_lba=first_data, total=TOT,
                      clusters=clusters, clus_bytes=SPC * 512)
    return bytes(img.data), expect_vol, content


def build_fat32(part_lba=63, mbr_extra=None, total=70000):
    BPS, SPC, RSVD, NFATS, FATSZ = 512, 1, 32, 2, 550
    first_data = RSVD + NFATS * FATSZ
    clusters = (total - first_data) // SPC
    assert clusters >= 65525, clusters
    img = Image(total, part_lba)
    # MBR
    mbr = bytearray(512)
    mbr[0:4] = b"\x33\xC0\x8E\xD0"
    if mbr_extra:
        for idx, (ptype, lba) in mbr_extra.items():
            e = 446 + idx * 16
            mbr[e + 4] = ptype
            put32(mbr, e + 8, lba)
            put32(mbr, e + 12, 1000)
    e = 446 + 16
    mbr[e + 4] = 0x0C
    put32(mbr, e + 8, part_lba)
    put32(mbr, e + 12, total)
    mbr[510] = 0x55; mbr[511] = 0xAA
    img.data[0:512] = mbr

    bs = bytearray(512)
    bs[0:3] = b"\xEB\x58\x90"
    bs[3:11] = b"MSWIN4.1"
    put16(bs, 11, BPS); bs[13] = SPC; put16(bs, 14, RSVD); bs[16] = NFATS
    put16(bs, 17, 0); put16(bs, 19, 0); bs[21] = 0xF8; put16(bs, 22, 0)
    put16(bs, 24, 63); put16(bs, 26, 255); put32(bs, 28, part_lba); put32(bs, 32, total)
    put32(bs, 36, FATSZ); put16(bs, 40, 0); put16(bs, 42, 0)
    put32(bs, 44, 5)                      # root cluster 5 (non-default on purpose)
    put16(bs, 48, 1); put16(bs, 50, 6)
    bs[64] = 0x80; bs[66] = 0x29; put32(bs, 67, 0xCAFEBABE)
    bs[71:82] = b"FAT32VOL   "; bs[82:90] = b"FAT32   "
    bs[510] = 0x55; bs[511] = 0xAA
    img.write(0, 0, bs)
    img.write(1, 0, (b"\xEB\x76\x90" + b"MSWIN4.1" + b"\0" * 480 + b"\x55\xAA"))  # FSInfo dummy
    img.write(6, 0, bs)                                                             # backup boot sector

    fat = bytearray(FATSZ * 512)
    put32(fat, 0, 0x0FFFFFF8)
    put32(fat, 4, 0x0FFFFFFF)

    def setfat(c, v):
        put32(fat, c * 4, v)

    def alloc(chain):
        for a, b in zip(chain, chain[1:] + [None]):
            setfat(a, 0x0FFFFFFF if b is None else b)

    def clus_off(c):
        return (first_data + (c - 2) * SPC) * 512

    def write_file(chain, data):
        total_b = len(chain) * SPC * 512
        blob = bytes(data) + bytes([0xEE]) * (total_b - len(data))
        for i, c in enumerate(chain):
            chunk = blob[i * SPC * 512:(i + 1) * SPC * 512]
            o = img.part_lba * 512 + clus_off(c)
            img.data[o:o + 512] = chunk

    def write_dir(chain, entries):
        blob = b"".join(entries)
        capacity = len(chain) * SPC * 512
        assert len(blob) <= capacity, (len(blob), capacity)
        blob += bytes(capacity - len(blob))
        write_file(chain, blob)

    content = {}
    content["HELLO.TXT"] = (b"Hello from synthetic FAT32!\r\n" * 2)[:30]
    content["hello"] = content["HELLO.TXT"]
    content["note.txt"] = b"lowercase!!"
    content["SECTOR.DAT"] = pattern(3, 1536)
    content["HIGH.BIN"] = pattern(4, 10)
    content["BIG32.DAT"] = pattern(5, 3 * 512 + 100)
    content["SECOND.TXT"] = b"second"
    content["LOG1.TXT"] = pattern(6, 200)
    content["LOG2.TXT"] = pattern(7, 100)
    content["DEEP32.TXT"] = b"deep32deep"
    content["trail.txt . "] = b"trailing"
    content["cafe"] = b"coffee"
    content["deep_long_name.txt"] = b"deep-long"

    alloc([5, 6]); alloc([7]); alloc([8, 20]); alloc([30, 31, 32, 33])
    alloc([40]); alloc([41]); alloc([42]); alloc([43]); alloc([126, 127, 128])
    alloc([0x10005]); alloc([129]); alloc([130])
    alloc([44]); alloc([45]); alloc([46]); alloc([47])
    write_file([7], content["HELLO.TXT"])
    write_file([129], content["note.txt"])
    write_file([126, 127, 128], content["SECTOR.DAT"])
    write_file([0x10005], content["HIGH.BIN"])
    write_file([30, 31, 32, 33], content["BIG32.DAT"])
    write_file([130], content["SECOND.TXT"])
    write_file([40], content["LOG1.TXT"])
    write_file([43], content["LOG2.TXT"])
    write_file([42], content["DEEP32.TXT"])
    write_file([46], content["trail.txt . "])
    write_file([47], content["cafe"])
    write_file([45], content["deep_long_name.txt"])

    write_dir([44], [
        dirent(".          ", 0x10, 44, 0),
        dirent("..         ", 0x10, 0, 0),
        *lfn_file("deep_long_name.txt", "DEEPLO~1TXT", 0x20, 45,
                  len(content["deep_long_name.txt"])),
        end_marker(),
    ])

    write_dir([5, 6], [
        dirent("FAT32VOL", 0x08),
        lfn_dummy(),
        dirent("HELLO   TXT", 0x20, 7, len(content["HELLO.TXT"])),
        dirent("LOGS       ", 0x10, 8, 0),
        dirent("GONE    TXT", 0x20, 77, 77, first=0xE5),
        dirent("NOTE    TXT", 0x20, 129, len(content["note.txt"]), ntres=0x18),
        dirent("SECTOR  DAT", 0x20, 126, len(content["SECTOR.DAT"])),
        dirent("HIGH    BIN", 0x20, 0x10005, len(content["HIGH.BIN"])),
        dirent("BIG32   DAT", 0x20, 30, len(content["BIG32.DAT"])),
        dirent("SECOND  TXT", 0x20, 130, len(content["SECOND.TXT"])),
        # trailing spaces/dots in the LFN are trimmed
        *lfn_file("trail.txt . ", "TRAIL~1 TXT", 0x20, 46, len(content["trail.txt . "])),
        # directory with LFN
        *lfn_file("Long Folder Name", "LONGFO~1", 0x10, 44, 0),
        # non-ASCII becomes '?'; chain crosses the cluster/sector boundary
        # (entry 15 is the last slot of cluster 5, entry 16 is in cluster 6)
        *lfn_file("caf\u00e9 menu.txt", "CAFEM~1 TXT", 0x20, 47, len(content["cafe"])),
        end_marker(),
    ])
    write_dir([8, 20], [
        dirent(".          ", 0x10, 8, 0),
        dirent("..         ", 0x10, 0, 0),
        dirent("LOG1    TXT", 0x20, 40, len(content["LOG1.TXT"])),
        dirent("SUB        ", 0x10, 41, 0),
        dirent("LOG2    TXT", 0x20, 43, len(content["LOG2.TXT"])),
        end_marker(),
    ])
    write_dir([41], [
        dirent(".          ", 0x10, 41, 0),
        dirent("..         ", 0x10, 8, 0),
        dirent("DEEP32  TXT", 0x20, 42, len(content["DEEP32.TXT"])),
        end_marker(),
    ])
    for i in range(NFATS):
        img.write(RSVD + i * FATSZ, 0, fat)
    expect_vol = dict(type=32, spc=SPC, shift=0, fats=NFATS, reserved=RSVD, root_entries=0,
                      part_lba=part_lba, fat_lba=part_lba + RSVD, fat_size=FATSZ,
                      root_lba=part_lba + RSVD + NFATS * FATSZ, root_sectors=0, root_clus=5,
                      data_lba=part_lba + first_data, total=total, clusters=clusters,
                      clus_bytes=SPC * 512)
    return bytes(img.data), expect_vol, content


# ------------------------------------------------------------------ tests
FAILS = []


def check(cond, msg):
    if not cond:
        FAILS.append(msg)
        print("  FAIL:", msg)


def check_list(emu, path, expect):
    rc = emu.call_str("t_list", path)
    got = emu.records()
    check(rc == 0, "list(%r) rc=%d" % (path, rc))
    check(got == expect, "list(%r)\n    got    %r\n    expect %r" % (path, got, expect))


def main():
    binf, syms = build()
    emu = Emu(binf, syms)

    # ---------------- FAT16 superfloppy ----------------
    print("[1] FAT16 superfloppy")
    data, vol, content = build_fat16()
    emu.load_disk(data)
    emu.uc.mem_write(syms["g_cb_stop_after"], struct.pack("<I", 0))
    rc = emu.call("t_mount")
    check(rc == 0, "fat16 mount rc=%d" % rc)
    gv = emu.vol()
    for k, v in vol.items():
        check(gv[k] == v, "fat16 vol.%s=%r expect %r" % (k, gv[k], v))
    root_expect = [
        ("TEST.TXT", "", 0x20, 5, 1500),
        ("readme.txt", "", 0x20, 17, 5),
        ("SUBDIR", "", 0x10, 6, 0),
        ("EMPTY.BIN", "", 0x20, 0, 0),
        ("BIG.BIN", "", 0x20, 10, 9192),
        ("HELLO_~1.ELF", "hello_app.elf", 0x20, 21, 14),
        ("SHORT~1.TXT", "short.txt", 0x20, 24, 5),
        ("LONGDI~1", "Long Directory", 0x10, 18, 0),
        ("SECON~1.TXT", "Second File.txt", 0x20, 23, 11),
        ("CROSS_~1.TXT", "cross_sector_file.txt", 0x20, 22, 8),
        ("BROKE~1.TXT", "", 0x20, 0, 0),
        ("BADCKS~1.TXT", "", 0x20, 0, 0),
        ("ORPHAN~1.TXT", "", 0x20, 0, 0),
        ("DELRES~1.TXT", "", 0x20, 0, 0),
    ]
    check_list(emu, "/", root_expect)
    check_list(emu, "", root_expect)
    check_list(emu, "\\", root_expect)
    check_list(emu, "/subdir", [
        ("INNER.TXT", "", 0x20, 8, 300),
        ("DEEP", "", 0x10, 9, 0),
        ("LONGNA~1.TXT", "Long Name.txt", 0x20, 20, 14),
    ])
    check_list(emu, "SUBDIR\\DEEP\\", [("LEVEL3.TXT", "", 0x20, 15, 12)])
    check_list(emu, "/Long Directory", [
        ("INNERL~1.TXT", "inner_long_name.txt", 0x20, 19, 10)])
    check_list(emu, "longdi~1", [
        ("INNERL~1.TXT", "inner_long_name.txt", 0x20, 19, 10)])
    check_list(emu, "/LONG DIRECTORY/", [
        ("INNERL~1.TXT", "inner_long_name.txt", 0x20, 19, 10)])
    check(emu.call_str("t_list", "/TEST.TXT") == FAT_E_NOTDIR, "list(file) should be NOTDIR")
    check(emu.call_str("t_list", "/NOPE") == FAT_E_NOTFOUND, "list(nope) should be NOTFOUND")
    check(emu.call_str("t_list", "/EMPTY.BIN") == FAT_E_NOTDIR, "list(empty file) should be NOTDIR")

    check(emu.read_file("TEST.TXT", 100) == content["TEST.TXT"], "read TEST.TXT")
    check(emu.read_file("/README.TXT", 7) == content["note.txt"], "read note.txt via README.TXT")
    check(emu.read_file("/readme.txt", 512) == content["note.txt"], "read readme.txt lower")
    check(emu.read_file("/SUBDIR/INNER.TXT", 512) == content["INNER.TXT"], "read INNER.TXT")
    check(emu.read_file("subdir/deep/level3.txt", 3) == content["LEVEL3.TXT"], "read LEVEL3.TXT")
    check(emu.read_file("/BIG.BIN", 700) == content["BIG.BIN"], "read BIG.BIN (5 clusters)")
    check(emu.read_file("/EMPTY.BIN", 10) == b"", "read EMPTY.BIN (0 bytes)")
    # LFN open (case-insensitive, multi-component, short alias still works)
    check(emu.read_file("hello_app.elf") == content["hello_app.elf"], "read via LFN hello_app.elf")
    check(emu.read_file("/HELLO_APP.ELF") == content["hello_app.elf"], "read via upper LFN")
    check(emu.read_file("/HELLO_~1.ELF") == content["hello_app.elf"], "read via 8.3 alias")
    check(emu.read_file("/cross_sector_file.txt") == content["cross_sector_file.txt"],
          "read cross_sector LFN file")
    check(emu.read_file("/Long Directory/inner_long_name.txt") == content["inner_long_name.txt"],
          "read via LFN dir + LFN file")
    check(emu.read_file("/SUBDIR/Long Name.txt") == content["Long Name.txt"],
          "read /SUBDIR/Long Name.txt")
    check(emu.read_file("subdir\\long name.txt") == content["Long Name.txt"],
          "read subdir\\long name.txt")

    # open errors
    check(emu.call_str("t_open", "/SUBDIR") == FAT_E_ISDIR, "open(dir) should be ISDIR")
    check(emu.call_str("t_open", "/NOPE.TXT") == FAT_E_NOTFOUND, "open(nope) should be NOTFOUND")
    check(emu.call_str("t_open", "/TEST.TXT/XX") == FAT_E_NOTDIR, "open(file/xx) should be NOTDIR")
    check(emu.call_str("t_open", "/LONGFILENAME.TXT") == FAT_E_NOTFOUND, "open(missing long name) NOTFOUND")
    check(emu.call_str("t_open", "") == FAT_E_NOTFOUND, "open(empty) NOTFOUND")
    check(emu.call_str("t_open", "/SUBDIR/../TEST.TXT") == FAT_E_NOTFOUND, "open(..) NOTFOUND")
    check(emu.call_str("t_open", ".\\TEST.TXT") == 0, "open(.\\TEST.TXT) with ./ component")

    # seek / partial reads on BIG.BIN
    rc = emu.call_str("t_open", "/BIG.BIN")
    check(rc == 0, "open BIG.BIN")
    big = content["BIG.BIN"]

    def rd_after_seek(pos, n):
        r = emu.call("t_seek", pos)
        if r != 0:
            return r
        k = emu.call("t_read", n)
        if k < 0:
            return k
        addr = emu.call("t_buf")
        return bytes(emu.uc.mem_read(addr, k))

    check(rd_after_seek(4090, 20) == big[4090:4110], "seek(4090)+read(20) crosses cluster boundary")
    check(emu.call("t_pos") == 4110, "pos after read is 4110")
    check(rd_after_seek(8192, 1000) == big[8192:9192], "seek(8192)+read(1000) last cluster")
    check(rd_after_seek(100, 20) == big[100:120], "seek backwards (100)+read(20)")
    check(rd_after_seek(0, 5) == big[:5], "seek(0)+read(5)")
    check(rd_after_seek(9192, 10) == b"", "seek(size) -> EOF")
    check(rd_after_seek(99999, 10) == b"", "seek(beyond size) -> EOF")
    check(rd_after_seek(9000, 9999) == big[9000:9192], "read clipped to file size")
    check(emu.call("t_pos") == 9192, "pos clipped to size")

    # sequential read in odd chunks, no seek in between
    rc = emu.call_str("t_open", "/SUBDIR/INNER.TXT")
    acc = bytearray()
    while True:
        k = emu.call("t_read", 33)
        if k < 0:
            check(False, "sequential read error %d" % k)
            break
        if k == 0:
            break
        acc += bytes(emu.uc.mem_read(emu.call("t_buf"), k))
    check(bytes(acc) == content["INNER.TXT"], "sequential 33-byte reads of INNER.TXT")

    # callback early stop
    emu.uc.mem_write(syms["g_cb_stop_after"], struct.pack("<I", 2))
    rc = emu.call_str("t_list", "/")
    check(rc == 0 and len(emu.records()) == 2, "callback stop after 2 entries")
    emu.uc.mem_write(syms["g_cb_stop_after"], struct.pack("<I", 0))

    # ---------------- FAT32 via MBR ----------------
    print("[2] FAT32 on MBR partition")
    data, vol, content = build_fat32()
    emu.load_disk(data)
    rc = emu.call("t_mount")
    check(rc == 0, "fat32 mount rc=%d" % rc)
    gv = emu.vol()
    for k, v in vol.items():
        check(gv[k] == v, "fat32 vol.%s=%r expect %r" % (k, gv[k], v))
    check_list(emu, "/", [
        ("HELLO.TXT", "", 0x20, 7, 30),
        ("LOGS", "", 0x10, 8, 0),
        ("note.txt", "", 0x20, 129, 11),
        ("SECTOR.DAT", "", 0x20, 126, 1536),
        ("HIGH.BIN", "", 0x20, 0x10005, 10),
        ("BIG32.DAT", "", 0x20, 30, 1636),
        ("SECOND.TXT", "", 0x20, 130, 6),
        ("TRAIL~1.TXT", "trail.txt", 0x20, 46, 8),
        ("LONGFO~1", "Long Folder Name", 0x10, 44, 0),
        ("CAFEM~1.TXT", "caf? menu.txt", 0x20, 47, 6),
    ])
    check_list(emu, "/LOGS", [
        ("LOG1.TXT", "", 0x20, 40, 200),
        ("SUB", "", 0x10, 41, 0),
        ("LOG2.TXT", "", 0x20, 43, 100),
    ])
    check_list(emu, "/logs/sub", [("DEEP32.TXT", "", 0x20, 42, 10)])
    check_list(emu, "/Long Folder Name", [
        ("DEEPLO~1.TXT", "deep_long_name.txt", 0x20, 45, 9)])
    check(emu.read_file("/Long Folder Name/deep_long_name.txt") == content["deep_long_name.txt"],
          "fat32 read LFN dir + LFN file")
    check(emu.read_file("/CAFEM~1.TXT") == content["cafe"], "fat32 read non-ASCII LFN via 8.3")
    check(emu.read_file("/TRAIL~1.TXT") == content["trail.txt . "], "fat32 read trimmed LFN via 8.3")
    for path, key, chunk in [
        ("/HELLO.TXT", "HELLO.TXT", 7), ("/NOTE.TXT", "note.txt", 512),
        ("/SECTOR.DAT", "SECTOR.DAT", 137), ("/HIGH.BIN", "HIGH.BIN", 3),
        ("/BIG32.DAT", "BIG32.DAT", 500), ("/SECOND.TXT", "SECOND.TXT", 100),
        ("/LOGS/LOG1.TXT", "LOG1.TXT", 64), ("/LOGS/LOG2.TXT", "LOG2.TXT", 1),
        ("/LOGS/SUB/DEEP32.TXT", "DEEP32.TXT", 10),
    ]:
        got = emu.read_file(path, chunk)
        check(got == content[key], "fat32 read %s (%d bytes)" % (path, len(content[key])))
    check(emu.call_str("t_list", "/LOGS/SUB/DEEP32.TXT") == FAT_E_NOTDIR, "fat32 list(file) NOTDIR")
    check(emu.call_str("t_open", "/LOGS/SUB/../LOG1.TXT") == FAT_E_NOTFOUND, "fat32 open(..) NOTFOUND")
    # seek inside file that starts above cluster 65535
    rc = emu.call_str("t_open", "/HIGH.BIN")
    check(rc == 0 and emu.call("t_seek", 3) == 0 and emu.call("t_read", 4) == 4, "high-cluster seek/read")
    check(bytes(emu.uc.mem_read(emu.call("t_buf"), 4)) == content["HIGH.BIN"][3:7], "high-cluster seek data")

    # MBR where entry 0 is a bogus FAT partition and entry 1 is the real one
    print("[3] MBR skips bogus first FAT partition")
    data, vol, content = build_fat32(mbr_extra={0: (0x06, 10)})
    emu.load_disk(data)
    rc = emu.call("t_mount")
    check(rc == 0 and emu.call("t_vol") and emu.vol()["part_lba"] == 63, "mount picks valid 2nd partition")

    # ---------------- error cases ----------------
    print("[4] error cases")
    emu.load_disk(bytes(2048 * 512))
    check(emu.call("t_mount") == FAT_E_NOFS, "blank disk -> NOFS")

    # MBR with only an NTFS partition
    d = bytearray(2048 * 512)
    d[510] = 0x55; d[511] = 0xAA
    d[446 + 4] = 0x07
    put32(d, 446 + 8, 2048); put32(d, 446 + 12, 1000)
    emu.load_disk(bytes(d))
    # host_disk_sectors covers the image; partition boot sector read returns zeros -> NOFS in BPB -> NOPART
    check(emu.call("t_mount") == FAT_E_NOPART, "MBR without FAT partition -> NOPART")

    # MBR entry points outside the disk -> SD error
    d[446 + 4] = 0x0C
    put32(d, 446 + 8, 5000)
    emu.load_disk(bytes(d), sectors=2048)
    check(emu.call("t_mount") == FAT_E_SD and emu.call("t_detail") == -9, "partition read failure -> SD")

    # zero-sector disk: read of sector 0 fails -> SD
    emu.load_disk(bytes(512), sectors=0)
    check(emu.call("t_mount") == FAT_E_SD and emu.call("t_detail") == -9, "no disk -> SD")

    # FAT12 volume
    f12 = bytearray(2880 * 512)
    bs = bytearray(512)
    bs[0:3] = b"\xEB\x3C\x90"; bs[3:11] = b"MSDOS5.0"
    put16(bs, 11, 512); bs[13] = 1; put16(bs, 14, 1); bs[16] = 2
    put16(bs, 17, 224); put16(bs, 19, 2880); bs[21] = 0xF0; put16(bs, 22, 9)
    bs[510] = 0x55; bs[511] = 0xAA
    f12[0:512] = bs
    emu.load_disk(bytes(f12))
    check(emu.call("t_mount") == FAT_E_FAT12, "FAT12 -> FAT_E_FAT12")

    # candidate BPB that is neither FAT16 nor FAT32 (too few clusters for FAT16 but FAT32 field zero)
    bad = bytearray(f12)
    put16(bad, 17, 16)   # root entries 16 -> cluster count is still < 4085 -> FAT12 actually
    emu.load_disk(bytes(bad))
    check(emu.call("t_mount") == FAT_E_FAT12, "bad small volume -> FAT12")

    # FAT32-like BPB with non-zero root entries -> BADBPB
    data32, _, _ = build_fat32()
    bad = bytearray(data32)
    part_off = 63 * 512
    put16(bad, part_off + 17, 16)
    emu.load_disk(bytes(bad))
    check(emu.call("t_mount") == FAT_E_BADBPB, "FAT32 with root_entries!=0 -> BADBPB")

    # FAT32 with root cluster 0 -> BADBPB
    bad = bytearray(data32)
    put32(bad, part_off + 44, 0)
    emu.load_disk(bytes(bad))
    check(emu.call("t_mount") == FAT_E_BADBPB, "FAT32 root_clus=0 -> BADBPB")

    # corrupt chain: BIG32.DAT first cluster points to free cluster (0) -> read error
    print("[5] corrupt chain")
    data_c, vol_c, content_c = build_fat32()
    bad = bytearray(data_c)
    fat_off = (63 + 32) * 512
    put32(bad, fat_off + 30 * 4, 0)      # cluster 30 -> 0 (free)
    emu.load_disk(bytes(bad))
    check(emu.call("t_mount") == 0, "corrupt-chain image still mounts")
    rc = emu.call_str("t_open", "/BIG32.DAT")
    check(rc == 0, "open BIG32.DAT on corrupt chain")
    k = emu.call("t_read", 2000)
    check(k == 512, "read stops at corrupt chain (got %d, expect 512)" % k)

    # FAT entry = itself (loop) -> budget stops it; read should error after first cluster
    bad = bytearray(data_c)
    put32(bad, fat_off + 30 * 4, 30)
    emu.load_disk(bytes(bad))
    check(emu.call("t_mount") == 0, "loop-chain image still mounts")
    rc = emu.call_str("t_list", "/")
    check(rc == FAT_OK, "listing root with looping BIG32 chain is fine")
    check(emu.call_str("t_open", "/BIG32.DAT") == 0, "open loop-chain file")
    k = emu.call("t_read", 2000)
    # a self-loop never ends, so the read runs to the file size, repeating cluster 30
    check(k == 1636, "read on self-loop chain is bounded by size (got %d, expect 1636)" % k)
    first512 = bytes(data_c[(63 + 1132 + 28) * 512:(63 + 1132 + 28) * 512 + 512])
    got = bytes(emu.uc.mem_read(emu.call("t_buf"), 1636))
    check(got[:512] == first512, "self-loop read first cluster matches")

    # directory chain loop: LOGS cluster 8 -> 8, and cluster 8 is full of
    # (deleted) slots so there is no 0x00 end marker before the chain step.
    bad = bytearray(data_c)
    put32(bad, fat_off + 8 * 4, 8)
    put32(bad, fat_off + 20 * 4, 0x0FFFFFFF)
    logs8 = (63 + 1132 + (8 - 2)) * 512
    for i in range(4, 16):
        bad[logs8 + i * 32] = 0xE5
        bad[logs8 + i * 32 + 11] = 0x20
    emu.load_disk(bytes(bad))
    check(emu.call("t_mount") == 0, "dir-loop image mounts")
    rc = emu.call_str("t_list", "/LOGS")
    check(rc == FAT_E_IO, "directory chain loop -> FAT_E_IO (rc=%d)" % rc)
    check(all(r[0] in ("LOG1.TXT", "SUB") for r in emu.records()) and len(emu.records()) > 0,
          "dir-loop listed only cluster 8 entries")

    print()
    if FAILS:
        print("FAILED: %d check(s)" % len(FAILS))
        for m in FAILS:
            print(" -", m)
        return 1
    print("ALL SMOKE CHECKS PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
