/*
 * app_runner.c - phone stage2: runs the ELF loader on a bundled test app.
 *
 * Loaded by usb_loader_fernly.bin at 0x70006000 in on-chip SRAM.  It prints
 * through the BootROM's own USB output functions (0xfff00b7f / 0xfff01cb1,
 * the same ones stage2_hello used), executes an embedded ELF32 ARM
 * application (hello_phone.elf, generated app_elf.inc) with mv_loader_exec()
 * and reports the result.  Then it soft-resets the phone.
 *
 * Memory plan (stays inside 0x70000000..0x7000AFFF, the on-chip SRAM region
 * that Fernly's stage1 already proved usable; 0x7000B000+ is not assumed):
 *   0x70006000..0x70009000  this image
 *   0x70009000..0x7000A000  stage2 stack (old usb-loader area, top 0x70009FF0)
 *   0x7000A000..0x7000A800  application load window (one 4 KiB page, 2 KiB used)
 *   0x7000A800..0x7000AC00  application heap
 *   0x7000AC00..0x7000AFF0  application stack (top 0x7000AFF0)
 * BootROM variables (0x70000000..0x70006000, incl. USB state ~0x70004xxx)
 * are never touched.
 *
 * License: MIT.
 */
#include "mv_loader.h"
#include "app_elf.inc"

#define BROM_USB_WRITE  0xFFF00B7Fu   /* int usb_uart_write(const char*, int, int) */
#define BROM_USB_FLUSH  0xFFF01CB1u   /* void usb_uart_flush(void) */

#define APP_LOAD_BASE   0x7000A000u
#define APP_LOAD_SIZE   0x00000800u
#define APP_HEAP_BASE   0x7000A800u
#define APP_HEAP_SIZE   0x00000400u
#define APP_STACK_BASE  0x7000AC00u
#define APP_STACK_SIZE  0x000003F0u

typedef int (*brom_write_t)(const char *data, int bytes, int timeout);
typedef void (*brom_flush_t)(void);

extern void *mv_memcpy(void *dst, const void *src, size_t n);

static void usb_write(const char *s, int n)
{
    ((brom_write_t)BROM_USB_WRITE)(s, n, 0);
    ((brom_flush_t)BROM_USB_FLUSH)();
}

static void out_str(const char *s)
{
    int n = 0;

    while (s[n] != '\0') {
        n++;
    }
    if (n > 0) {
        usb_write(s, n);
    }
}

static void out_hex(uint32_t v)
{
    static const char digits[] = "0123456789ABCDEF";
    char buf[11];
    int i;

    buf[0] = '0';
    buf[1] = 'x';
    for (i = 0; i < 8; i++) {
        buf[2 + i] = digits[(v >> (28 - 4 * i)) & 0xFu];
    }
    buf[10] = '\0';
    out_str(buf);
}

static void out_dec(uint32_t v)
{
    char buf[11];
    int i = 10;

    buf[i] = '\0';
    do {
        buf[--i] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u && i > 0);
    out_str(&buf[i]);
}

/* ------------------------------------------------------------------ */
/* Platform hooks (all local to SRAM; no stock-OS dependencies yet)    */
/* ------------------------------------------------------------------ */
static volatile uint32_t g_pixels;
static volatile uint32_t g_fill_hash;
static volatile uint32_t g_fills;
static volatile uint32_t g_ticks;
static volatile uint32_t g_bss_canary;

static int32_t p_lcd_width(void *user)  { (void)user; return 240; }
static int32_t p_lcd_height(void *user) { (void)user; return 320; }

static void p_lcd_fill_rect(void *user, int32_t x, int32_t y, int32_t w, int32_t h, uint16_t color)
{
    (void)user;
    if (w <= 0 || h <= 0) {
        return;
    }
    g_pixels += (uint32_t)w * (uint32_t)h;
    g_fills++;
    g_fill_hash = (g_fill_hash * 33u) ^ ((uint32_t)x << 24) ^ ((uint32_t)y << 16) ^
                  ((uint32_t)w << 8) ^ (uint32_t)h ^ (uint32_t)color;
}

static int32_t p_key_poll(void *user) { (void)user; return 0; }
static uint32_t p_millis(void *user)  { (void)user; return g_ticks; }

static void p_delay_ms(void *user, uint32_t ms)
{
    volatile uint32_t i;

    (void)user;
    g_ticks += ms;
    for (i = 0; i < ms * 2000u; i++) {
    }
}

/* tiny fake file: "/test.txt" -> "HELLO-FS" on fd 7 (same as the emulator) */
#define FAKE_FD   7
#define FAKE_LEN  8u
static const char fake_data[FAKE_LEN] = { 'H', 'E', 'L', 'L', 'O', '-', 'F', 'S' };
static uint32_t fake_pos;

static int32_t p_file_open(void *user, const char *path, uint32_t flags)
{
    (void)user;
    (void)flags;
    if (path == 0 || path[0] != '/' || path[1] != 't' || path[2] != 'e' || path[3] != 's' ||
        path[4] != 't' || path[5] != '.' || path[6] != 't' || path[7] != 'x' || path[8] != 't' ||
        path[9] != '\0') {
        return -1;
    }
    fake_pos = 0;
    return FAKE_FD;
}

static int32_t p_file_read(void *user, int32_t fd, void *buf, uint32_t len)
{
    uint8_t *d = (uint8_t *)buf;
    uint32_t n = 0;

    (void)user;
    if (fd != FAKE_FD || buf == 0) {
        return -1;
    }
    while (n < len && fake_pos < FAKE_LEN) {
        d[n++] = (uint8_t)fake_data[fake_pos++];
    }
    return (int32_t)n;
}

static int32_t p_file_write(void *user, int32_t fd, const void *buf, uint32_t len)
{
    (void)user; (void)fd; (void)buf; (void)len;
    return -1;
}

static int32_t p_file_seek(void *user, int32_t fd, int32_t offset, uint32_t whence)
{
    int32_t base;

    (void)user;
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

static int32_t p_file_close(void *user, int32_t fd)
{
    (void)user;
    return fd == FAKE_FD ? 0 : -1;
}

static void p_debug_write(void *user, const char *text, uint32_t len)
{
    (void)user;
    if (text != 0 && len > 0u) {
        usb_write(text, (int)len);
    }
}

static void p_icache(void *user) { (void)user; }

static const mv_platform_t g_phone_platform = {
    0,
    p_lcd_width, p_lcd_height, p_lcd_fill_rect,
    p_key_poll, p_millis, p_delay_ms,
    p_file_open, p_file_read, p_file_write, p_file_seek, p_file_close,
    p_debug_write, p_icache
};

/* ------------------------------------------------------------------ */
void stage2_main(void)
{
    mv_exec_config_t cfg;
    mv_load_report_t rep;
    volatile uint32_t *res = (volatile uint32_t *)APP_RESULTS_ADDR;
    int32_t rc;
    volatile uint32_t spin;          /* volatile: -Os must not delete the delay loop */

    g_bss_canary = 0x12345678u;      /* must read back intact: .bss zeroed by crt0 */

    out_str("\r\n[stage2] MAXVI X10i ELF loader demo, RAM 0x70006000\r\n");
    out_str("[stage2] embedded ELF: ");
    out_dec((uint32_t)APP_ELF_SIZE);
    out_str(" bytes, image base ");
    out_hex(APP_LOAD_BASE);
    out_str("\r\n");

    cfg.load_base  = APP_LOAD_BASE;
    cfg.load_size  = APP_LOAD_SIZE;
    cfg.stack_base = APP_STACK_BASE;
    cfg.stack_size = APP_STACK_SIZE;
    cfg.heap_base  = APP_HEAP_BASE;
    cfg.heap_size  = APP_HEAP_SIZE;
    cfg.platform   = &g_phone_platform;

    rc = mv_loader_exec(app_elf, (uint32_t)APP_ELF_SIZE, &cfg, &rep);
    out_str("\r\n[stage2] mv_loader_exec rc = ");   /* new line after app's debug output */
    if (rc < 0) {
        out_str("-");
        out_dec((uint32_t)(-rc));
        out_str(" (loader error: ");
        out_str(mv_loader_strerror(rc));
        out_str(")");
    } else {
        out_dec((uint32_t)rc);
        out_str(" (app exit code)");
    }
    out_str("\r\n");

    if (rc >= 0) {
        out_str("[stage2] app_results: magic="); out_dec(res[0]);
        out_str(" data="); out_dec(res[6]);
        out_str(" bss_nonzero="); out_dec(res[7]);
        out_str(" heap="); out_dec(res[8]);
        out_str(" file="); out_dec(res[12]);
        out_str(" rect="); out_dec(res[17]);
        out_str(" delay="); out_dec(res[20]);
        out_str("\r\n");
        out_str("[stage2] display: fills="); out_dec(g_fills);
        out_str(" pixels="); out_dec(g_pixels);
        out_str(" hash="); out_hex(g_fill_hash);
        out_str("\r\n");
    }

    out_str("[stage2] bss canary="); out_hex(g_bss_canary);
    out_str(", resetting phone in ~2 s...\r\n");

    for (spin = 0; spin < 0x08000000u; spin++) {
    }

    *(volatile uint32_t *)0xA003001Cu = 0x1209u;   /* soft reset */
    for (;;) {
    }
}
