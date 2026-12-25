#!/usr/bin/env python3
"""emu.py - run the ARM loader image and test applications under Unicorn.

Memory map used by the tests (all identity-mapped, 32-bit addresses):

    0x08040000 .. 0x080C0000   application PT_LOAD window  (load_base/size)
    0x10000000 .. 0x10020000   image buffer (ELF file bytes are written here)
    0x20000000 .. 0x20010000   application stack
    0x20100000 .. 0x20120000   application heap
    0x60000000 .. ...          loader code/data (from build/tests/loader_emu.elf)
    0x60100000 .. 0x60110000   loader stack used by the harness
    0x60110000 .. 0x60111000   sentinel page (functions return here)
"""
import os
import struct
import sys

from unicorn import Uc, UcError, UC_ARCH_ARM, UC_MODE_ARM, UC_PROT_ALL
from unicorn.arm_const import (
    UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3,
    UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_R6, UC_ARM_REG_R7,
    UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_CPSR,
    UC_CPU_ARM_926,
)

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import build as build_mod  # noqa: E402

APP_BASE = 0x08040000
APP_SIZE = 0x00080000
STACK_BASE = 0x20000000
STACK_SIZE = 0x00010000
HEAP_BASE = 0x20100000
HEAP_SIZE = 0x00020000
IMG_BASE = 0x10000000
IMG_SIZE = 0x00020000
LOADER_STACK_BASE = 0x60100000
LOADER_STACK_SIZE = 0x00010000
LOADER_STACK_TOP = LOADER_STACK_BASE + LOADER_STACK_SIZE - 0x100
SENTINEL = 0x60110000

EMU_MAGIC = 0x454D5531
G_EMU_FIXED = 36
TRACE_MAX = 512
TRACE_SIZE = 24
DEBUG_OFF = G_EMU_FIXED + TRACE_MAX * TRACE_SIZE       # 12324
FB_OFF = DEBUG_OFF + 128                               # 12452
FB_BYTES = 240 * 320 * 2
G_EMU_SIZE = FB_OFF + FB_BYTES

# trace op codes (keep in sync with loader/tests/fake_platform.c)
OP_FILL_RECT, OP_KEY_POLL, OP_MILLIS, OP_DELAY = 1, 2, 3, 4
OP_FILE_OPEN, OP_FILE_READ, OP_FILE_SEEK, OP_FILE_CLOSE = 5, 6, 7, 8
OP_DEBUG, OP_ICACHE, OP_LCD_FLUSH = 9, 10, 11


class ElfImage:
    """Minimal ELF32 little-endian loader for the emulator."""

    def __init__(self, data):
        self.data = bytes(data)
        if self.data[:4] != b"\x7fELF":
            raise ValueError("not an ELF file")
        (self.e_type, self.e_machine, _ver, self.entry, phoff, shoff, _flags,
         _ehsize, phentsize, phnum, shentsize, shnum, shstrndx) = struct.unpack_from(
            "<HHIIIIIHHHHHH", self.data, 16)
        self.segments = []
        for i in range(phnum):
            p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, p_align = \
                struct.unpack_from("<IIIIIIII", self.data, phoff + i * phentsize)
            if p_type == 1:
                self.segments.append(dict(offset=p_offset, vaddr=p_vaddr, filesz=p_filesz,
                                          memsz=p_memsz, flags=p_flags, align=p_align))
        self.symbols = {}
        if shoff and shnum and shentsize == 40:
            secs = [struct.unpack_from("<IIIIIIIIII", self.data, shoff + i * 40) for i in range(shnum)]
            for s in secs:
                name, typ, _flags, _addr, off, size, link, _info, _align, entsize = s
                if typ == 2 and entsize == 16:          # SHT_SYMTAB
                    strtab = secs[link]
                    str_off = strtab[4]
                    for j in range(0, size, 16):
                        st_name, st_value, st_size, st_info, _other, st_shndx = \
                            struct.unpack_from("<IIIBBH", self.data, off + j)
                        end = self.data.find(b"\0", str_off + st_name)
                        nm = self.data[str_off + st_name:end].decode("latin1")
                        if nm:
                            self.symbols[nm] = st_value


def load_elf_into(uc, image):
    for seg in image.segments:
        start = seg["vaddr"] & ~0xFFF
        end = (seg["vaddr"] + seg["memsz"] + 0xFFF) & ~0xFFF
        if end > start:
            uc.mem_map(start, end - start, UC_PROT_ALL)
        if seg["filesz"]:
            uc.mem_write(seg["vaddr"], image.data[seg["offset"]:seg["offset"] + seg["filesz"]])
        if seg["memsz"] > seg["filesz"]:
            uc.mem_write(seg["vaddr"] + seg["filesz"], b"\0" * (seg["memsz"] - seg["filesz"]))


class Emulator:
    def __init__(self, loader_path=None):
        self.loader_path = loader_path or build_mod.build_loader_emu()
        self.uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        self.uc.mem_map(APP_BASE, APP_SIZE, UC_PROT_ALL)
        self.uc.mem_map(IMG_BASE, IMG_SIZE, UC_PROT_ALL)
        self.uc.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.uc.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)
        self.uc.mem_map(LOADER_STACK_BASE, LOADER_STACK_SIZE, UC_PROT_ALL)
        self.uc.mem_map(SENTINEL, 0x1000, UC_PROT_ALL)
        self.loader = ElfImage(open(self.loader_path, "rb").read())
        load_elf_into(self.uc, self.loader)
        self.sym = self.loader.symbols
        self.uc.mem_write(self.sym["__bss_start"], b"\0" * (self.sym["__bss_end"] - self.sym["__bss_start"]))
        self.reset_state()

    # ------------------------------------------------------------------
    def reset_state(self, key_next=0, millis_now=1000):
        self.uc.mem_write(APP_BASE, b"\0" * APP_SIZE)
        self.uc.mem_write(STACK_BASE, b"\0" * STACK_SIZE)
        self.uc.mem_write(HEAP_BASE, b"\0" * HEAP_SIZE)
        self.uc.mem_write(LOADER_STACK_BASE, b"\0" * LOADER_STACK_SIZE)
        self.uc.mem_write(SENTINEL, b"\0" * 0x1000)
        st = struct.pack("<IiiiIIIII", EMU_MAGIC, 240, 320, key_next, millis_now, 0, 0, 0, 0)
        self.uc.mem_write(self.sym["g_emu"], st + b"\0" * (G_EMU_SIZE - len(st)))

    def set_emu(self, **fields):
        base = self.sym["g_emu"]
        offs = {"key_next": (12, "<i"), "millis_now": (16, "<I")}
        for k, v in fields.items():
            off, fmt = offs[k]
            self.uc.mem_write(base + off, struct.pack(fmt, v))

    def call(self, name, args=(), timeout=5_000_000):
        addr = self.sym[name] if isinstance(name, str) else name
        uc = self.uc
        sp = LOADER_STACK_TOP
        for i, a in enumerate(args[4:]):
            uc.mem_write(sp + 4 * i, struct.pack("<I", a & 0xFFFFFFFF))
        uc.reg_write(UC_ARM_REG_SP, sp)
        uc.reg_write(UC_ARM_REG_LR, SENTINEL)
        for reg, a in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3),
                          list(args[:4]) + [0] * 4):
            uc.reg_write(reg, a & 0xFFFFFFFF)
        uc.reg_write(UC_ARM_REG_PC, addr & ~1)
        try:
            uc.emu_start(addr & ~1, SENTINEL, timeout=timeout)
        except UcError as e:
            raise AssertionError("emulation error %s at PC=0x%08X LR=0x%08X" % (
                e, uc.reg_read(UC_ARM_REG_PC), uc.reg_read(UC_ARM_REG_LR))) from e
        if uc.reg_read(UC_ARM_REG_PC) != SENTINEL:
            raise AssertionError("function did not return: PC=0x%08X" % uc.reg_read(UC_ARM_REG_PC))
        r0 = uc.reg_read(UC_ARM_REG_R0)
        return r0 - (1 << 32) if r0 & 0x80000000 else r0

    # ------------------------------------------------------------------
    def load_test_image(self, data):
        if len(data) > IMG_SIZE:
            raise ValueError("image too large for emulator buffer")
        self.uc.mem_write(IMG_BASE, b"\0" * IMG_SIZE)
        self.uc.mem_write(IMG_BASE, bytes(data))

    def validate(self, data, load_base=None, load_size=None):
        self.load_test_image(data)
        return self.call("emu_validate", (IMG_BASE, len(data),
                                          APP_BASE if load_base is None else load_base,
                                          APP_SIZE if load_size is None else load_size))

    def run(self, data, load_base=None, load_size=None, stack_base=None, stack_size=None,
            heap_base=None, heap_size=None, millis_now=1000, key_next=0):
        self.reset_state(key_next=key_next, millis_now=millis_now)
        self.load_test_image(data)
        return self.call("emu_run", (
            IMG_BASE, len(data),
            APP_BASE if load_base is None else load_base,
            APP_SIZE if load_size is None else load_size,
            STACK_BASE if stack_base is None else stack_base,
            STACK_SIZE if stack_size is None else stack_size,
            HEAP_BASE if heap_base is None else heap_base,
            HEAP_SIZE if heap_size is None else heap_size,
        ))

    # ------------------------------------------------------------------
    def emu_state(self):
        raw = bytes(self.uc.mem_read(self.sym["g_emu"], G_EMU_SIZE))
        magic, lcd_w, lcd_h, key_next, millis_now, delay_total, trace_count, debug_len, flush_count = \
            struct.unpack_from("<IiiiIIIII", raw, 0)
        n = min(trace_count, TRACE_MAX)
        trace = []
        for i in range(n):
            op, a, b, c, d, e = struct.unpack_from("<IIIIII", raw, G_EMU_FIXED + i * TRACE_SIZE)
            trace.append(dict(op=op, a=a, b=b, c=c, d=d, e=e))
        return dict(magic=magic, lcd_w=lcd_w, lcd_h=lcd_h, key_next=key_next,
                    millis_now=millis_now, delay_total=delay_total,
                    trace_count=trace_count, trace=trace, flush_count=flush_count,
                    debug=raw[DEBUG_OFF:DEBUG_OFF + debug_len].decode("latin1"),
                    fb=raw[FB_OFF:FB_OFF + FB_BYTES])

    def fb_pixel(self, fb, x, y, width=240):
        off = (y * width + x) * 2
        return fb[off] | (fb[off + 1] << 8)


def app_symbol(image, name):
    return ElfImage(image).symbols.get(name)


def read_u32(emu, addr, count=1):
    raw = bytes(emu.uc.mem_read(addr, 4 * count))
    return list(struct.unpack("<%dI" % count, raw))


def load_symbols(path):
    return ElfImage(open(path, "rb").read()).symbols
