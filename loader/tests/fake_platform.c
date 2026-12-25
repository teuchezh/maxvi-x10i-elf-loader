/*
 * fake_platform.c + emu_harness.c - ARM-side test harness for the loader
 *
 * Linked together with the loader into loader_emu.elf, which is executed
 * under the Unicorn ARM emulator by tests/.  It implements mv_platform_t
 * against an in-emulator framebuffer and call trace that Python reads back.
 *
 * License: MIT.
 */
#include <stdint.h>
#include <stddef.h>

#include "mv_loader.h"

#define EMU_TRACE_MAX 512

typedef struct emu_trace_entry {
    uint32_t op;
    uint32_t a;
    uint32_t b;
    uint32_t c;
    uint32_t d;
    uint32_t e;
} emu_trace_entry_t;

enum {
    EMU_OP_FILL_RECT = 1,
    EMU_OP_KEY_POLL  = 2,
    EMU_OP_MILLIS    = 3,
    EMU_OP_DELAY     = 4,
    EMU_OP_FILE_OPEN = 5,
    EMU_OP_FILE_READ = 6,
    EMU_OP_FILE_SEEK = 7,
    EMU_OP_FILE_CLOSE = 8,
    EMU_OP_DEBUG     = 9,
    EMU_OP_ICACHE    = 10,
    EMU_OP_LCD_FLUSH = 11
};

typedef struct emu_state {
    uint32_t magic;                 /* 0x454D5531 "EMU1" */
    int32_t  lcd_w;
    int32_t  lcd_h;
    int32_t  key_next;              /* returned once by key_poll, then 0 */
    uint32_t millis_now;
    uint32_t delay_total;
    uint32_t trace_count;
    uint32_t debug_len;
    uint32_t reserved;
    emu_trace_entry_t trace[EMU_TRACE_MAX];
    char     debug_buf[128];
    uint16_t fb[MV_LCD_WIDTH * MV_LCD_HEIGHT];
} emu_state_t;

emu_state_t g_emu;

static void trace(uint32_t op, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e)
{
    uint32_t i = g_emu.trace_count;

    if (i < EMU_TRACE_MAX) {
        g_emu.trace[i].op = op;
        g_emu.trace[i].a = a;
        g_emu.trace[i].b = b;
        g_emu.trace[i].c = c;
        g_emu.trace[i].d = d;
        g_emu.trace[i].e = e;
        g_emu.trace_count = i + 1u;
    }
}

static int32_t fp_lcd_width(void *user)
{
    (void)user;
    return g_emu.lcd_w;
}

static int32_t fp_lcd_height(void *user)
{
    (void)user;
    return g_emu.lcd_h;
}

static void fp_lcd_fill_rect(void *user, int32_t x, int32_t y, int32_t w, int32_t h, uint16_t color)
{
    int32_t row, col;

    (void)user;
    trace(EMU_OP_FILL_RECT, (uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h, color);
    for (row = y; row < y + h; row++) {
        if (row < 0 || row >= g_emu.lcd_h) {
            continue;
        }
        for (col = x; col < x + w; col++) {
            if (col < 0 || col >= g_emu.lcd_w) {
                continue;
            }
            g_emu.fb[row * g_emu.lcd_w + col] = color;
        }
    }
}

static int32_t fp_key_poll(void *user)
{
    int32_t k;

    (void)user;
    k = g_emu.key_next;
    g_emu.key_next = 0;
    trace(EMU_OP_KEY_POLL, (uint32_t)k, 0, 0, 0, 0);
    return k;
}

static uint32_t fp_millis(void *user)
{
    (void)user;
    trace(EMU_OP_MILLIS, g_emu.millis_now, 0, 0, 0, 0);
    return g_emu.millis_now;
}

static void fp_delay_ms(void *user, uint32_t ms)
{
    (void)user;
    g_emu.millis_now += ms;
    g_emu.delay_total += ms;
    trace(EMU_OP_DELAY, ms, 0, 0, 0, 0);
}

/* --- tiny fake filesystem: one file "/test.txt" = "HELLO-FS" --------- */
#define FAKE_FD     7
#define FAKE_LEN    8u
static uint32_t fake_pos;
static const char fake_data[FAKE_LEN] = { 'H', 'E', 'L', 'L', 'O', '-', 'F', 'S' };

static int32_t fp_file_open(void *user, const char *path, uint32_t flags)
{
    uint32_t tag = 0;
    const char *p = path;

    (void)user;
    /* tag = first 4 chars of the path, for trace readability */
    for (int i = 0; i < 4 && p[i] != '\0'; i++) {
        tag |= (uint32_t)(uint8_t)p[i] << (8 * i);
    }
    trace(EMU_OP_FILE_OPEN, (uint32_t)flags, tag, 0, 0, 0);
    if (path[0] == '/' && path[1] == 't' && path[2] == 'e' && path[3] == 's' &&
        path[4] == 't' && path[5] == '.' && path[6] == 't' && path[7] == 'x' &&
        path[8] == 't' && path[9] == '\0') {
        fake_pos = 0;
        return FAKE_FD;
    }
    return -1;
}

static int32_t fp_file_read(void *user, int32_t fd, void *buf, uint32_t len)
{
    uint32_t n = 0;
    uint8_t *d = (uint8_t *)buf;

    (void)user;
    trace(EMU_OP_FILE_READ, (uint32_t)fd, len, 0, 0, 0);
    if (fd != FAKE_FD || buf == 0) {
        return -1;
    }
    while (n < len && fake_pos < FAKE_LEN) {
        d[n++] = (uint8_t)fake_data[fake_pos++];
    }
    return (int32_t)n;
}

static int32_t fp_file_write(void *user, int32_t fd, const void *buf, uint32_t len)
{
    (void)user;
    (void)fd;
    (void)buf;
    (void)len;
    return -1;
}

static int32_t fp_file_seek(void *user, int32_t fd, int32_t offset, uint32_t whence)
{
    int32_t base;

    (void)user;
    trace(EMU_OP_FILE_SEEK, (uint32_t)fd, (uint32_t)offset, whence, 0, 0);
    if (fd != FAKE_FD) {
        return -1;
    }
    base = (whence == MV_SEEK_SET) ? 0 : (whence == MV_SEEK_CUR) ? (int32_t)fake_pos : (int32_t)FAKE_LEN;
    if (base + offset < 0 || base + offset > (int32_t)FAKE_LEN) {
        return -1;
    }
    fake_pos = (uint32_t)(base + offset);
    return (int32_t)fake_pos;
}

static int32_t fp_file_close(void *user, int32_t fd)
{
    (void)user;
    trace(EMU_OP_FILE_CLOSE, (uint32_t)fd, 0, 0, 0, 0);
    return fd == FAKE_FD ? 0 : -1;
}

static void fp_debug_write(void *user, const char *text, uint32_t len)
{
    uint32_t i;

    (void)user;
    trace(EMU_OP_DEBUG, len, 0, 0, 0, 0);
    for (i = 0; i < len && g_emu.debug_len < sizeof(g_emu.debug_buf) - 1u; i++) {
        g_emu.debug_buf[g_emu.debug_len++] = text[i];
    }
    g_emu.debug_buf[g_emu.debug_len] = '\0';
}

static void fp_lcd_flush(void *user)
{
    (void)user;
    g_emu.reserved++;            /* exposed as emu_state()["flush_count"] */
    trace(EMU_OP_LCD_FLUSH, 0, 0, 0, 0, 0);
}

static uint16_t *fp_lcd_framebuffer(void *user)
{
    (void)user;
    return g_emu.fb;
}

static void fp_lcd_show_indexed(void *user, const uint8_t *src,
                                const uint16_t *pal565, int32_t w, int32_t h)
{
    int32_t x, y;

    (void)user;
    trace(EMU_OP_LCD_FLUSH, (uint32_t)w, (uint32_t)h, 0, 0, 0);
    for (y = 0; y < h && y < g_emu.lcd_h; y++) {
        for (x = 0; x < w && x < g_emu.lcd_w; x++) {
            g_emu.fb[y * g_emu.lcd_w + x] = pal565[src[y * w + x]];
        }
    }
    g_emu.reserved++;
}

static void fp_icache_invalidate(void *user)
{
    (void)user;
    trace(EMU_OP_ICACHE, 0, 0, 0, 0, 0);
}

static const mv_platform_t g_fake_platform = {
    0,
    fp_lcd_width,
    fp_lcd_height,
    fp_lcd_fill_rect,
    fp_key_poll,
    fp_millis,
    fp_delay_ms,
    fp_file_open,
    fp_file_read,
    fp_file_write,
    fp_file_seek,
    fp_file_close,
    fp_debug_write,
    fp_icache_invalidate,
    fp_lcd_flush,
    fp_lcd_framebuffer,
    fp_lcd_show_indexed
};

/* --- test entry points called from Python through Unicorn ------------- */

int32_t emu_run(const uint8_t *img, uint32_t size,
                uint32_t load_base, uint32_t load_size,
                uint32_t stack_base, uint32_t stack_size,
                uint32_t heap_base, uint32_t heap_size)
{
    mv_exec_config_t cfg;
    mv_load_report_t rep;

    cfg.load_base  = load_base;
    cfg.load_size  = load_size;
    cfg.stack_base = stack_base;
    cfg.stack_size = stack_size;
    cfg.heap_base  = heap_base;
    cfg.heap_size  = heap_size;
    cfg.platform   = &g_fake_platform;
    return mv_loader_exec(img, size, &cfg, &rep);
}

int32_t emu_validate(const uint8_t *img, uint32_t size,
                     uint32_t load_base, uint32_t load_size)
{
    mv_load_report_t rep;

    return mv_loader_validate(img, size, load_base, load_size, &rep);
}

/* Fetch the last report for inspection (copy out). */
int32_t emu_last_report(mv_load_report_t *out)
{
    mv_exec_config_t cfg;
    mv_load_report_t rep;

    cfg.load_base  = 0x08040000u;
    cfg.load_size  = 0x00080000u;
    cfg.stack_base = 0x20000000u;
    cfg.stack_size = 0x00010000u;
    cfg.heap_base  = 0x20100000u;
    cfg.heap_size  = 0x00020000u;
    cfg.platform   = &g_fake_platform;
    (void)mv_loader_exec(0, 0, &cfg, &rep);
    if (out != 0) {
        *out = rep;
    }
    return rep.code;
}

/* Not used, but gives the linker a defined entry symbol. */
void emu_default_entry(void)
{
    for (;;) {
    }
}
