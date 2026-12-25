#!/usr/bin/env python3
"""End-to-end tests: ARM loader image + SDK apps running under Unicorn (ARM926).

Run:  python -m pytest tests/test_loader_emu.py -q
Needs arm-none-eabi-gcc (ARM_GCC env var or PATH); see tests/build.py.
"""
import os
import struct
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import build  # noqa: E402
import emu  # noqa: E402


# result slot indices, must match sdk/examples/hello.c
R_MAGIC, R_ABI_VERSION, R_STRUCT_SIZE, R_CTX_VERSION, R_IMAGE_BASE, R_IMAGE_SIZE, \
    R_DATA_OK, R_BSS_NONZERO, R_HEAP_ALIGNED, R_HEAP_DISTINCT, R_HEAP_REUSE, \
    R_FILE_OPEN, R_FILE_READ_OK, R_FILE_SEEK_OK, R_FILE_CLOSE, R_LCD_W, R_LCD_H, \
    R_RECT_OK, R_KEY_POLL, R_KEY_WAIT, R_DELAY_MS, R_EXIT_CODE = range(22)

H_GLYPH = (0x33, 0x33, 0x33, 0x3F, 0x33, 0x33, 0x33, 0x00)
I_GLYPH = (0x1E, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x1E, 0x00)

ET_EXEC, ET_DYN = 2, 3
PT_LOAD, PT_DYNAMIC, PT_NOTE = 1, 2, 4

PH0 = 0x34            # first program header in our 2-segment apps
PH1 = PH0 + 32


@pytest.fixture(scope="session")
def images():
    return build.build_all()


@pytest.fixture()
def e():
    return emu.Emulator()


def img(images, name):
    return open(images[name], "rb").read()


def patch(data, off, fmt, value):
    b = bytearray(data)
    struct.pack_into(fmt, b, off, value)
    return bytes(b)


def app_results(e, app_bytes, name="app_results", count=26):
    symbols = emu.ElfImage(app_bytes).symbols
    return emu.read_u32(e, symbols[name], count)


# ---------------------------------------------------------------------------
# Happy paths
# ---------------------------------------------------------------------------
def test_validate_accepts_arm_and_thumb(images, e):
    assert e.validate(img(images, "hello_arm")) == 0
    assert e.validate(img(images, "hello_thumb")) == 0
    assert e.validate(img(images, "exit_arm")) == 0
    assert e.validate(img(images, "raw_thumb")) == 0


def test_run_hello_arm(images, e):
    data = img(images, "hello_arm")
    rc = e.run(data)
    assert rc == 42
    st = e.emu_state()
    r = app_results(e, data)
    assert r[R_MAGIC] == 1
    assert r[R_ABI_VERSION] == 1
    assert r[R_STRUCT_SIZE] == 1
    assert r[R_CTX_VERSION] == 1
    assert r[R_IMAGE_BASE] == emu.APP_BASE
    assert r[R_DATA_OK] == 1
    assert r[R_BSS_NONZERO] == 0
    assert r[R_HEAP_ALIGNED] == 1
    assert r[R_HEAP_DISTINCT] == 1
    assert r[R_HEAP_REUSE] == 1
    assert r[R_FILE_OPEN] == 7
    assert r[R_FILE_READ_OK] == 1
    assert r[R_FILE_SEEK_OK] == 1
    assert r[R_FILE_CLOSE] == 1
    assert r[R_LCD_W] == 240 and r[R_LCD_H] == 320
    assert r[R_RECT_OK] == 1
    assert r[R_KEY_POLL] == 0
    assert r[R_KEY_WAIT] == 0          # no key -> timeout returns MV_KEY_NONE
    assert r[R_DELAY_MS] == 3 + 5      # key_wait(3 ms) + delay_ms(5)
    assert r[R_EXIT_CODE] == 42
    assert r[22] == 1                  # lcd_flush present and callable
    assert st["flush_count"] == 1
    assert r[23] == 1                  # lcd_framebuffer returns a pointer
    assert e.fb_pixel(st["fb"], 200, 200) == 0x1234   # direct pixel write
    assert r[24] == 1                  # 400-byte alloc after free/coalesce
    assert r[25] == 1                  # lcd_show_indexed present (ABI v1.3)
    assert st["debug"] == "Hello X10i ELF!"
    assert st["trace_count"] > 20
    assert st["trace"][0]["op"] == emu.OP_ICACHE   # caches synced before the call


def test_run_hello_thumb(images, e):
    data = img(images, "hello_thumb")
    rc = e.run(data)
    assert rc == 43
    r = app_results(e, data)
    assert r[R_MAGIC] == 1 and r[R_DATA_OK] == 1 and r[R_BSS_NONZERO] == 0
    assert r[R_HEAP_ALIGNED] == 1 and r[R_HEAP_REUSE] == 1
    assert r[R_FILE_READ_OK] == 1 and r[R_RECT_OK] == 1
    assert r[R_DELAY_MS] == 8
    assert r[R_EXIT_CODE] == 43
    assert e.emu_state()["debug"] == "Hello X10i ELF!"


def test_keys_demo_draws_and_exits_on_lsoft(images, e):
    data = img(images, "keys_arm")
    rc = e.run(data, key_next=0x106)          # LSOFT
    assert rc == 0
    st = e.emu_state()
    assert st["debug"] == "[keys] exit\r\n"
    assert st["flush_count"] == 1             # initial screen flushed before key_wait
    # header bar is blue (0x001F) at the top-left pixel
    assert e.fb_pixel(st["fb"], 0, 0) == 0x001F


def test_paint_demo_draws_and_exits_on_rsoft(images, e):
    data = img(images, "paint_arm")
    rc = e.run(data, key_next=0x107)          # RSOFT
    assert rc == 0
    st = e.emu_state()
    assert st["debug"] == "[paint] exit\r\n"
    assert st["flush_count"] == 1
    # initial brush dot at (120,160) is white
    assert e.fb_pixel(st["fb"], 120, 160) == 0xFFFF
    assert e.fb_pixel(st["fb"], 120, 80) == 0x0000


def test_run_app_at_other_base(images, e):
    path = build.build_app("hello_hi_base", "hello.c", mode="arm",
                           defines=("APP_RETURN_CODE=44",), base=0x08080000)
    data = open(path, "rb").read()
    rc = e.run(data)
    assert rc == 44
    r = app_results(e, data)
    assert r[R_IMAGE_BASE] == 0x08080000
    assert r[R_EXIT_CODE] == 44


def test_framebuffer_graphics_and_text(images, e):
    data = img(images, "hello_arm")
    assert e.run(data) == 42
    st = e.emu_state()
    fb = st["fb"]
    px = lambda x, y: e.fb_pixel(fb, x, y)
    assert px(239, 319) == 0x001F          # blue background
    assert px(10, 10) == 0xF800 and px(13, 15) == 0xF800   # red 4x6 patch
    assert px(9, 10) == 0x001F and px(14, 10) == 0x001F
    assert px(0, 0) == 0x07E0 and px(1, 1) == 0x07E0       # clipped green rect at (-3,-3)
    assert px(2, 2) == 0x001F                              # outside the clipped rect
    # text "HI" at (8,20), 8x8 glyphs, white on black
    for gi, glyph in enumerate((H_GLYPH, I_GLYPH)):
        ox = 8 + gi * 8
        for row in range(8):
            for col in range(8):
                want = 0xFFFF if (glyph[row] >> col) & 1 else 0x0000
                assert px(ox + col, 20 + row) == want, (gi, col, row)
    assert px(8 + 16, 20) == 0x001F        # just right of the text untouched
    # trace recorded the API calls with clipped arguments
    fills = [t for t in st["trace"] if t["op"] == emu.OP_FILL_RECT]
    assert fills[0]["a"] == 0 and fills[0]["b"] == 0 and fills[0]["c"] == 240 and fills[0]["d"] == 320
    assert any(t["a"] == 0 and t["b"] == 0 and t["c"] == 2 and t["d"] == 2 and t["e"] == 0x07E0 for t in fills)


def test_file_api_trace(images, e):
    data = img(images, "hello_arm")
    assert e.run(data) == 42
    tr = e.emu_state()["trace"]
    files = [(t["op"], t["a"], t["b"], t["c"]) for t in tr
             if t["op"] in (emu.OP_FILE_OPEN, emu.OP_FILE_READ, emu.OP_FILE_SEEK, emu.OP_FILE_CLOSE)]
    assert files == [
        (emu.OP_FILE_OPEN, 1, 0x7365742F, 0),   # flags=READ, tag "/tes"
        (emu.OP_FILE_READ, 7, 8, 0),
        (emu.OP_FILE_SEEK, 7, 2, 0),            # MV_SEEK_SET
        (emu.OP_FILE_READ, 7, 3, 0),
        (emu.OP_FILE_CLOSE, 7, 0, 0),
    ]


def test_key_poll_and_wait_with_key(images, e):
    data = img(images, "hello_arm")
    rc = e.run(data, key_next=0x105)       # MV_KEY_OK
    assert rc == 42
    r = app_results(e, data)
    assert r[R_KEY_WAIT] == 0x105          # key_wait(3) picked the key up at once
    assert r[R_KEY_POLL] == 0              # ... and consumed it
    assert r[R_DELAY_MS] == 5              # key_wait returned at once, only delay_ms(5)
    polls = [t for t in e.emu_state()["trace"] if t["op"] == emu.OP_KEY_POLL]
    assert [t["a"] for t in polls] == [0x105, 0]


@pytest.mark.parametrize("name", ["exit_arm", "exit_thumb"])
def test_app_exit_unwinds_from_deep_call(images, e, name):
    data = img(images, name)
    rc = e.run(data)
    assert rc == 5
    r = app_results(e, data, "exit_app_marker", 4)
    assert r == [0xE8170001, 0, 0x3141564D, 0]


@pytest.mark.parametrize("name", ["raw_arm", "raw_thumb"])
def test_raw_entry_return_value(images, e, name):
    data = img(images, name)
    rc = e.run(data)
    assert rc == 7
    r = app_results(e, data, "raw_entry_marker", 4)
    assert r[0] == 0x3141564D and r[1] == 0x00010003 and r[2] == 0x600D0001 and r[3] == 0
    # only the icache sync happened: no API calls were made
    assert [t["op"] for t in e.emu_state()["trace"]] == [emu.OP_ICACHE]


# ---------------------------------------------------------------------------
# Validation failures (no app code must run)
# ---------------------------------------------------------------------------
def _mutations(base):
    return [
        ("too_small", base[:20], -2),
        ("empty", b"", -2),
        ("magic", patch(base, 0, "<B", 0x00), -3),
        ("class64", patch(base, 4, "<B", 2), -4),
        ("big_endian", patch(base, 5, "<B", 2), -5),
        ("version", patch(base, 6, "<B", 0), -6),
        ("machine", patch(base, 18, "<H", 3), -7),
        ("et_dyn", patch(base, 16, "<H", ET_DYN), -8),
        ("phentsize", patch(base, 42, "<H", 31), -9),
        ("phoff_out", patch(base, 28, "<I", 0x7FFFFFF0), -9),
        ("phnum0", patch(base, 44, "<H", 0), -9),
        ("phnum_huge", patch(base, 44, "<H", 0xFFFF), -9),
        ("phdrs_truncated", base[:PH0 + 16], -2),
        ("no_pt_load", patch(patch(base, PH0, "<I", PT_NOTE), PH1, "<I", PT_NOTE), -10),
        ("dynamic", patch(base, PH1, "<I", PT_DYNAMIC), -18),
        ("filesz_gt_memsz", patch(base, PH0 + 16, "<I", 0x2000), -12),
        ("offset_out", patch(base, PH0 + 4, "<I", 0x7FFFFFF0), -12),
        ("filesz_out", patch(patch(patch(base, PH0 + 4, "<I", 0x8000), PH0 + 16, "<I", 0x1000), PH0 + 20, "<I", 0x1000), -12),
        ("memsz_zero", patch(base, PH0 + 20, "<I", 0), -12),
        ("align_not_pow2", patch(base, PH0 + 28, "<I", 3), -13),
        ("vaddr_unaligned", patch(base, PH0 + 8, "<I", emu.APP_BASE + 2), -13),
        ("align_mismatch", patch(base, PH0 + 28, "<I", 0x2000), -13),
        ("out_of_window", patch(base, PH0 + 8, "<I", 0x09000000), -14),
        ("window_end_overflow", patch(base, PH0 + 8, "<I", 0x080C0000), -14),
        ("overlap", patch(base, PH1 + 8, "<I", emu.APP_BASE), -15),
        ("wx_segment", patch(base, PH0 + 24, "<I", 7), -16),
        ("no_flags", patch(base, PH0 + 24, "<I", 0), -17),
        ("entry_outside", patch(base, 24, "<I", 0x08042000), -19),
        ("entry_into_rw_seg", patch(base, 24, "<I", 0x08041000), -19),
        ("entry_arm_unaligned", patch(base, 24, "<I", 0x08040002), -19),
    ]


def test_validation_rejects_bad_images_and_never_runs_code(images, e):
    base_arm = img(images, "hello_arm")
    base_thumb = img(images, "hello_thumb")
    cases = _mutations(base_arm) + _mutations(base_thumb)[:1]
    for label, data, expected in cases:
        got = e.validate(data)
        assert got == expected, "%s: expected %d, got %d" % (label, expected, got)
        # running the bad image must return the same loader error and leave app memory untouched
        rc = e.run(data)
        assert rc == expected, "%s(run): expected %d, got %d" % (label, expected, rc)
        st = e.emu_state()
        assert st["trace_count"] == 0, "%s: app code ran on an invalid image" % label


def test_too_many_segments(images, e):
    base = open(images["hello_arm"], "rb").read()
    table = b""
    for i in range(9):
        table += struct.pack("<IIIIIIII", PT_LOAD, 0x1000, emu.APP_BASE + i * 0x1000,
                             emu.APP_BASE + i * 0x1000, 0x100, 0x100, 5, 0x1000)
    data = bytearray(base)
    struct.pack_into("<I", data, 28, len(base))      # e_phoff -> table at end of file
    struct.pack_into("<H", data, 44, 9)              # e_phnum = 9
    data = bytes(data) + table
    assert e.validate(data) == -11
    # with 8 segments the very same image is accepted
    data8 = bytearray(data)
    struct.pack_into("<H", data8, 44, 8)
    assert e.validate(bytes(data8)) == 0


# ---------------------------------------------------------------------------
# Configuration failures
# ---------------------------------------------------------------------------
def test_config_errors(images, e):
    data = img(images, "hello_arm")
    assert e.run(data, stack_size=64) == -20
    assert e.run(data, heap_size=32) == -20
    assert e.run(data, heap_size=0) == -20
    assert e.run(data, load_size=0) == -20
    assert e.run(data, stack_base=0xFFFFF000) == -20          # base+size wraps
    assert e.run(data, stack_base=0x08040000, stack_size=0x1000) == -20   # overlaps load window
    assert e.run(data, heap_base=emu.STACK_BASE + 0x1000) == -20          # heap overlaps stack
    assert e.run(data, load_size=0x100) == -14               # valid ELF, window too small
    assert e.emu_state()["trace_count"] == 0


def test_image_buffer_must_not_overlap_target_windows(images, e):
    data = img(images, "hello_arm")
    e.reset_state()
    e.uc.mem_write(emu.APP_BASE, data)
    rc = e.call("emu_run", (emu.APP_BASE, len(data), emu.APP_BASE, emu.APP_SIZE,
                            emu.STACK_BASE, emu.STACK_SIZE, emu.HEAP_BASE, emu.HEAP_SIZE))
    assert rc == -22
    e.reset_state()
    e.uc.mem_write(emu.STACK_BASE, data)
    rc = e.call("emu_run", (emu.STACK_BASE, len(data), emu.APP_BASE, emu.APP_SIZE,
                            emu.STACK_BASE, emu.STACK_SIZE, emu.HEAP_BASE, emu.HEAP_SIZE))
    assert rc == -22
    e.reset_state()
    e.uc.mem_write(emu.HEAP_BASE, data)
    rc = e.call("emu_run", (emu.HEAP_BASE, len(data), emu.APP_BASE, emu.APP_SIZE,
                            emu.STACK_BASE, emu.STACK_SIZE, emu.HEAP_BASE, emu.HEAP_SIZE))
    assert rc == -22
    assert e.emu_state()["trace_count"] == 0


def test_bad_pointers(images, e):
    data = img(images, "hello_arm")
    assert e.call("emu_run", (0, len(data), emu.APP_BASE, emu.APP_SIZE,
                              emu.STACK_BASE, emu.STACK_SIZE, emu.HEAP_BASE, emu.HEAP_SIZE)) == -1
    e.reset_state()
    e.load_test_image(data)
    assert e.call("emu_validate", (0, len(data), emu.APP_BASE, emu.APP_SIZE)) == -1
    # NULL config (r2=0)
    e.load_test_image(data)
    assert e.call("emu_run", (emu.IMG_BASE, len(data), 0)) == -20
