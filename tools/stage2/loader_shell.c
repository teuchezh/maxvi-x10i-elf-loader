/*
 * loader_shell.c - phone stage2: PSRAM bring-up + ELF loader over USB.
 *
 * Loaded by usb_loader_fernly.bin at 0x70006000 (SRAM).  Sequence:
 *   1. set_plls() + enable_psram(): 4 MiB PSRAM at 0x00000000, SPI flash at
 *      0x10000000 (sequences from Fernly's BSD-2 scripts, checked against
 *      ALTROM's init_hw.c).
 *   2. prints "[stage2] READY ..." and blocks in BootROM usb_uart_read()
 *      waiting for: 4-byte little-endian ELF size, then that many ELF bytes.
 *   3. the ELF is stored at ELF_BUF in PSRAM and executed with
 *      mv_loader_exec(); load window / heap / stack are all in PSRAM.
 *   4. prints the loader return code (or error), display counters and resets.
 *
 * PSRAM layout:
 *   0x00000000..0x0000FFFF  scratch (PSRAM powers up with random data)
 *   0x00010000..0x001FFFFF  ELF file image buffer (up to 1984 KiB)
 *   0x00200000..0x002FFFFF  application PT_LOAD window (1 MiB)
 *   0x00300000..0x0037FFFF  application heap (512 KiB)
 *   0x00380000..0x003BFFFF  application stack (256 KiB, top 0x003C0000)
 *
 * BootROM USB functions (Thumb): read 0xfff00b65, write 0xfff00b7f,
 * flush 0xfff01cb1.  They keep working after the PLL/EMI set-up (proven by
 * psram_test).
 *
 * License: MIT.
 */
#include <stdint.h>
#include "mv_loader.h"
#include "lcd_x10i.h"

#define BROM_USB_READ   0xFFF00B65u
#define BROM_USB_WRITE  0xFFF00B7Fu
#define BROM_USB_FLUSH  0xFFF01CB1u

#define ELF_BUF         0x00010000u
#define ELF_BUF_MAX     0x001F0000u
#define APP_LOAD_BASE   0x00200000u
#define APP_LOAD_SIZE   0x00100000u
#define APP_HEAP_BASE   0x00300000u
#define APP_HEAP_SIZE   0x00080000u
#define APP_STACK_BASE  0x00380000u
#define APP_STACK_SIZE  0x00040000u

typedef int (*brom_read_t)(void *buf, int bytes, int timeout);
typedef int (*brom_write_t)(const char *data, int bytes, int timeout);
typedef void (*brom_flush_t)(void);

/* ---- register definitions (Fernly / ALTROM) ----------------------------- */
#define PLL_CTRL_ADDR        0xA0170000u
#define PLL_CTRL_CON0        (PLL_CTRL_ADDR + 0x40u)
#define PLL_CTRL_CON2        (PLL_CTRL_ADDR + 0x48u)
#define PLL_CTRL_CON3        (PLL_CTRL_ADDR + 0x4Cu)
#define PLL_CTRL_UPLL_CON0   (PLL_CTRL_ADDR + 0x140u)
#define PLL_CTRL_EPLL_CON0   (PLL_CTRL_ADDR + 0x180u)
#define PLL_CTRL_EPLL_CON1   (PLL_CTRL_ADDR + 0x184u)
#define PLL_CTRL_MDDS_CON0   (PLL_CTRL_ADDR + 0x640u)
#define PLL_CTRL_EDDS_CON0   (PLL_CTRL_ADDR + 0x680u)
#define PLL_CTRL_MPLL_CON0   (PLL_CTRL_ADDR + 0x100u)
#define PLL_CLK_ADDR         0x80000100u
#define PLL_CTRL_CLK_CONDB   (PLL_CLK_ADDR + 0x04u)
#define PLL_CTRL_CLK_CONDC   (PLL_CLK_ADDR + 0x08u)
#define PLL_CTRL_CLK_CONDH   (PLL_CLK_ADDR + 0x1Cu)

#define EMI_CTRL_ADDR        0xA0050000u
#define EMI_CTRL_CONB        (EMI_CTRL_ADDR + 0x08u)
#define EMI_CTRL_CONF        (EMI_CTRL_ADDR + 0x28u)
#define EMI_CTRL_GENA        (EMI_CTRL_ADDR + 0x70u)
#define EMI_CTRL_RDCT        (EMI_CTRL_ADDR + 0x88u)
#define EMI_CTRL_DLLV        (EMI_CTRL_ADDR + 0x90u)
#define EMI_CTRL_IDLA        (EMI_CTRL_ADDR + 0xC0u)
#define EMI_CTRL_IDLB        (EMI_CTRL_ADDR + 0xC8u)
#define EMI_CTRL_IDLC        (EMI_CTRL_ADDR + 0xD0u)
#define EMI_CTRL_IDLD        (EMI_CTRL_ADDR + 0xD8u)
#define EMI_CTRL_IDLE        (EMI_CTRL_ADDR + 0xE0u)
#define EMI_CTRL_ODLA        (EMI_CTRL_ADDR + 0xE8u)
#define EMI_CTRL_ODLB        (EMI_CTRL_ADDR + 0xF0u)
#define EMI_CTRL_ODLC        (EMI_CTRL_ADDR + 0xF8u)
#define EMI_CTRL_ODLD        (EMI_CTRL_ADDR + 0x100u)
#define EMI_CTRL_ODLE        (EMI_CTRL_ADDR + 0x108u)
#define EMI_CTRL_IOA         (EMI_CTRL_ADDR + 0x130u)
#define EMI_CTRL_IOB         (EMI_CTRL_ADDR + 0x138u)
#define EMI_CTRL_DSRAM       (EMI_CTRL_ADDR + 0x150u)
#define EMI_CTRL_ARBA        (EMI_CTRL_ADDR + 0x170u)
#define EMI_CTRL_ARBB        (EMI_CTRL_ADDR + 0x178u)
#define EMI_CTRL_ARBC        (EMI_CTRL_ADDR + 0x180u)
#define EMI_CTRL_REMAP       0xA0510000u

/* ---- output (hex computed arithmetically; no lookup tables) ------------- */
static int slen(const char *s)
{
    int n = 0;

    while (s[n] != '\0') {
        n++;
    }
    return n;
}

static void out_str(const char *s)
{
    int n = slen(s);

    if (n > 0) {
        ((brom_write_t)BROM_USB_WRITE)(s, n, 0);
        ((brom_flush_t)BROM_USB_FLUSH)();
    }
}

static void out_hex(uint32_t v)
{
    char buf[11];
    int i;

    buf[0] = '0';
    buf[1] = 'x';
    for (i = 0; i < 8; i++) {
        uint32_t nib = (v >> (28 - 4 * i)) & 0xFu;
        buf[2 + i] = (char)((nib < 10u) ? ('0' + nib) : ('a' + (nib - 10u)));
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
        /* Division by repeated subtraction; volatile stops GCC from turning
         * the loop back into a call to __udivsi3 (~240 bytes we cannot spare
         * in this size-critical stage2). */
        volatile uint32_t r = v;
        uint32_t q = 0;

        while (r >= 10u) {
            r -= 10u;
            q++;
        }
        buf[--i] = (char)('0' + (uint32_t)r);
        v = q;
    } while (v != 0u && i > 0);
    out_str(&buf[i]);
}

/* ---- MMIO helpers ------------------------------------------------------- */
static void w32(uint32_t addr, uint32_t value) { *(volatile uint32_t *)addr = value; }
static void w16(uint32_t addr, uint16_t value) { *(volatile uint16_t *)addr = value; }
static uint32_t r32(uint32_t addr) { return *(volatile uint32_t *)addr; }
static uint16_t r16(uint32_t addr) { return *(volatile uint16_t *)addr; }

static void w16_masked(uint32_t addr, uint16_t value, uint16_t mask)
{
    uint16_t tmp = r16(addr);
    tmp = (uint16_t)((tmp & (uint16_t)~mask) | (value & mask));
    w16(addr, tmp);
}

static void w32_masked(uint32_t addr, uint32_t value, uint32_t mask)
{
    uint32_t tmp = r32(addr);
    tmp = (tmp & ~mask) | (value & mask);
    w32(addr, tmp);
}

static void sleep_cycles(unsigned int n)
{
    volatile unsigned int i;

    while (n-- != 0u) {
        for (i = 0; i < 100u; i++) {
            __asm__ volatile("nop");
        }
    }
}

/* ---- PLL + PSRAM bring-up (same as psram_test.c) ------------------------ */
static void set_plls(void)
{
    w16(PLL_CTRL_CON2, 0);
    w16(PLL_CTRL_CON3, 0);
    w16(PLL_CTRL_CON0, 0);
    sleep_cycles(3);

    w16_masked(PLL_CTRL_UPLL_CON0, 1, 1);

    w16(PLL_CTRL_EPLL_CON0, 0x1840);
    w16_masked(PLL_CTRL_EPLL_CON1, 0x100, 0x100);

    w16(PLL_CTRL_MDDS_CON0, 1);
    w16_masked(PLL_CTRL_MPLL_CON0, 1, 1);
    sleep_cycles(1);

    w16(PLL_CTRL_EDDS_CON0, 1);
    w16_masked(PLL_CTRL_EPLL_CON0, 1, 1);
    sleep_cycles(70);

    w16_masked(PLL_CTRL_CLK_CONDB, 0x4000, 0x4000);
    sleep_cycles(1);
    w32(PLL_CTRL_CLK_CONDC, 0x8048);
    w32(PLL_CTRL_CLK_CONDH, 0xD002);
    w32(PLL_CTRL_CLK_CONDC, 0xB6A0);
}

static void enable_psram(void)
{
    w32(EMI_CTRL_CONB, 0x39320D61u);
    w32_masked(EMI_CTRL_CONF, 0x400u, 0x400u);
    w32(EMI_CTRL_GENA, 0x401u);

    w32(EMI_CTRL_REMAP, 2u);          /* EMI -> 0x10000000, SPI -> 0 */

    (void)r16(0x1FFFFFFEu);
    sleep_cycles(50);
    (void)r16(0x1FFFFFFEu);
    sleep_cycles(50);
    w16(0x1FFFFFFEu, 1);
    sleep_cycles(50);
    w16(0x1FFFFFFEu, 0x2B13);
    sleep_cycles(50);
    (void)r16(0x1FFFFFFEu);
    sleep_cycles(50);
    (void)r16(0x1FFFFFFEu);
    sleep_cycles(50);
    w16(0x1FFFFFFEu, 0);
    sleep_cycles(50);
    w16(0x1FFFFFFEu, 0x10);
    sleep_cycles(50);

    w32(EMI_CTRL_CONB, 0xA0000000u);
    w32(EMI_CTRL_CONF, 0xB2024419u);
    sleep_cycles(50);
    w32_masked(EMI_CTRL_GENA, 0x400u, 0x400u);

    w32(EMI_CTRL_REMAP, 3u);          /* PSRAM -> 0x00000000, SPI -> 0x10000000 */
    sleep_cycles(50);

    w32(EMI_CTRL_RDCT, 0x20004001u);
    w32(EMI_CTRL_DSRAM, 0x5111u);
    w32(EMI_CTRL_IDLA, 0);
    w32(EMI_CTRL_IDLB, 0);
    w32(EMI_CTRL_IDLC, 0);
    w32(EMI_CTRL_IDLD, 0);
    w32(EMI_CTRL_IDLE, 0);
    w32(EMI_CTRL_ODLA, 0);
    w32(EMI_CTRL_ODLB, 0);
    w32(EMI_CTRL_ODLC, 0);
    w32(EMI_CTRL_ODLD, 0);
    w32(EMI_CTRL_ODLE, 0);
    w32(EMI_CTRL_IOA, 0x00010001u);
    w32(EMI_CTRL_IOB, 0x00010001u);
    sleep_cycles(50);

    w32(EMI_CTRL_DLLV, 0x300F0000u);
    while ((r32(EMI_CTRL_DLLV) & 0x80u) != 0x80u) {
    }
    w32(EMI_CTRL_DLLV, 0x700F0000u);
    while ((r32(EMI_CTRL_DLLV) & 0x80u) != 0u) {
    }
    w32(EMI_CTRL_DLLV, 0x100F0000u);

    w32(EMI_CTRL_ARBA, 0x5426u);
    w32(EMI_CTRL_ARBB, 0x5009u);
    w32(EMI_CTRL_ARBC, 0x5051u);
}

/* ---- platform hooks: real ST7789V display (framebuffer in PSRAM) ------- */
static volatile uint32_t g_pixels, g_fills, g_ticks;

static int32_t p_lcd_width(void *u)  { (void)u; return 240; }
static int32_t p_lcd_height(void *u) { (void)u; return 320; }

static void p_fill(void *u, int32_t x, int32_t y, int32_t w, int32_t h, uint16_t c)
{
    (void)u;
    if (w > 0 && h > 0) {
        g_pixels += (uint32_t)w * (uint32_t)h;
        g_fills++;
        lcd_x10i_fill_rect(x, y, w, h, c);      /* into the PSRAM framebuffer */
    }
}

/* ---- keypad (X10i matrix, confirmed on hardware 25.12.2026) ------------- */
#define KP_BASE_ADDR    0xA00D0000u
#define KP_REG(n)       (*(volatile uint32_t *)(KP_BASE_ADDR + 4u * (n)))   /* n=1..5 -> MEM1..MEM5 */
#define KEYPAD_MUX_0C10 (*(volatile uint32_t *)0xA0020C10u)
#define KEYPAD_MUX_0C20 (*(volatile uint32_t *)0xA0020C20u)

typedef struct { uint8_t reg; uint8_t bit; uint16_t code; } kp_map_t;
static const kp_map_t g_kp_map[] = {
    { 1,  0, MV_KEY_0 },     { 2,  2, MV_KEY_1 },     { 1,  3, MV_KEY_2 },     { 4,  0, MV_KEY_3 },
    { 2,  8, MV_KEY_4 },     { 1,  9, MV_KEY_5 },     { 4,  6, MV_KEY_6 },     { 2, 11, MV_KEY_7 },
    { 1, 12, MV_KEY_8 },     { 4,  9, MV_KEY_9 },     { 1, 15, MV_KEY_STAR },  { 3, 13, MV_KEY_HASH },
    { 2, 14, MV_KEY_UP },    { 3,  4, MV_KEY_DOWN },  { 3, 10, MV_KEY_LEFT },  { 3,  1, MV_KEY_RIGHT },
    { 3,  7, MV_KEY_OK },    { 4, 12, MV_KEY_SOFT1 }, { 5,  5, MV_KEY_SOFT2 }, { 5,  2, MV_KEY_CALL },
};
#define KP_MAP_COUNT (sizeof(g_kp_map) / sizeof(g_kp_map[0]))
static uint32_t g_kp_prev[5];

static void keypad_init(void)
{
    uint32_t i;

    KEYPAD_MUX_0C10 = 0x11111100u;
    KEYPAD_MUX_0C20 = 0x11111111u;
    for (i = 0; i < 5u; i++) {
        g_kp_prev[i] = (~KP_REG(i + 1u)) & 0xFFFFu;      /* 1 = pressed (active low) */
    }
}

/* Returns a MV_KEY_* code on a new key press, MV_KEY_NONE otherwise. */
static int32_t p_key_poll(void *u)
{
    uint32_t i, now[5];

    (void)u;
    for (i = 0; i < 5u; i++) {
        now[i] = (~KP_REG(i + 1u)) & 0xFFFFu;
    }
    for (i = 0; i < KP_MAP_COUNT; i++) {
        uint32_t r = (uint32_t)g_kp_map[i].reg - 1u;
        uint32_t mask = 1u << g_kp_map[i].bit;
        if ((now[r] & mask) != 0u && (g_kp_prev[r] & mask) == 0u) {
            uint32_t j;
            for (j = 0; j < 5u; j++) {
                g_kp_prev[j] = now[j];
            }
            return (int32_t)g_kp_map[i].code;
        }
    }
    for (i = 0; i < 5u; i++) {
        g_kp_prev[i] = now[i];
    }
    return MV_KEY_NONE;
}

static uint32_t p_millis(void *u)  { (void)u; return g_ticks; }

static void p_delay_ms(void *u, uint32_t ms)
{
    volatile uint32_t i;

    (void)u;
    g_ticks += ms;
    for (i = 0; i < ms * 2000u; i++) {
    }
}

static const char fake_data[8] = { 'H', 'E', 'L', 'L', 'O', '-', 'F', 'S' };
static uint32_t fake_pos;

static int streq(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static int32_t p_file_open(void *u, const char *p, uint32_t flags)
{
    (void)u;
    (void)flags;
    if (p == 0 || !streq(p, "/test.txt")) {
        return -1;
    }
    fake_pos = 0;
    return 7;
}

static int32_t p_file_read(void *u, int32_t fd, void *buf, uint32_t len)
{
    uint8_t *d = (uint8_t *)buf;
    uint32_t n = 0;

    (void)u;
    if (fd != 7 || buf == 0) {
        return -1;
    }
    while (n < len && fake_pos < 8u) {
        d[n++] = (uint8_t)fake_data[fake_pos++];
    }
    return (int32_t)n;
}

static int32_t p_file_write(void *u, int32_t fd, const void *buf, uint32_t len)
{
    (void)u; (void)fd; (void)buf; (void)len;
    return -1;
}

static int32_t p_file_seek(void *u, int32_t fd, int32_t off, uint32_t whence)
{
    int32_t base;

    (void)u;
    if (fd != 7) {
        return -1;
    }
    base = (whence == MV_SEEK_SET) ? 0 : (whence == MV_SEEK_CUR) ? (int32_t)fake_pos : 8;
    if (base + off < 0 || base + off > 8) {
        return -1;
    }
    fake_pos = (uint32_t)(base + off);
    return (int32_t)fake_pos;
}

static int32_t p_file_close(void *u, int32_t fd)
{
    (void)u;
    return fd == 7 ? 0 : -1;
}

static void p_debug_write(void *u, const char *text, uint32_t len)
{
    (void)u;
    if (text != 0 && len > 0u) {
        ((brom_write_t)BROM_USB_WRITE)(text, (int)len, 0);
        ((brom_flush_t)BROM_USB_FLUSH)();
    }
}

static void p_icache(void *u) { (void)u; }

static const mv_platform_t g_plat = {
    0,
    p_lcd_width, p_lcd_height, p_fill,
    p_key_poll, p_millis, p_delay_ms,
    p_file_open, p_file_read, p_file_write, p_file_seek, p_file_close,
    p_debug_write, p_icache
};

void stage2_main(void)
{
    volatile uint32_t spin;
    mv_exec_config_t cfg;
    mv_load_report_t rep;
    uint8_t sizebuf[4];
    uint32_t size;
    int32_t rc;

    out_str("\r\n[stage2] MAXVI X10i ELF loader shell\r\n");
    out_str("[stage2] set_plls + enable_psram ...\r\n");
    set_plls();
    enable_psram();
    out_str("[stage2] PSRAM ready, remap=");
    out_hex(r32(EMI_CTRL_REMAP));
    out_str(" flash@0x10000000=");
    out_hex(r32(0x10000000u));
    out_str("\r\n");

    out_str("[stage2] LCD ST7789V init (4-wire, pins 45..49) ...\r\n");
    lcd_x10i_init();
    lcd_x10i_backlight(0, 7);
    lcd_x10i_backlight(1, 7);
    out_str("[stage2] LCD ready, framebuffer @");
    out_hex(LCD_X10I_FB_ADDR);
    out_str("\r\n");
    keypad_init();
    out_str("[stage2] keypad ready (20 keys; red/end key not mapped yet)\r\n");

    out_str("[stage2] READY: send 4-byte little-endian ELF size, then the ELF (max ");
    out_dec(ELF_BUF_MAX);
    out_str(" bytes)\r\n");

    /* The ELF is received straight into PSRAM now (no more 3840-byte SRAM
     * buffer): BootROM usb_uart_read still works after the PLL/PSRAM init as
     * long as the host drains our output (see ram_boot.py --elf). */
    ((brom_read_t)BROM_USB_READ)(sizebuf, 4, -1);
    size = (uint32_t)sizebuf[0] | ((uint32_t)sizebuf[1] << 8) |
           ((uint32_t)sizebuf[2] << 16) | ((uint32_t)sizebuf[3] << 24);
    out_str("[stage2] ELF size: ");
    out_dec(size);
    out_str("\r\n");

    if (size == 0u || size > ELF_BUF_MAX) {
        out_str("[stage2] bad ELF size, aborting\r\n");
    } else {
        out_str("[stage2] receiving ELF into PSRAM @");
        out_hex(ELF_BUF);
        out_str(" ...\r\n");
        ((brom_read_t)BROM_USB_READ)((void *)ELF_BUF, (int)size, -1);
        out_str("[stage2] ELF received, running mv_loader_exec ...\r\n");

        cfg.load_base = APP_LOAD_BASE;
        cfg.load_size = APP_LOAD_SIZE;
        cfg.stack_base = APP_STACK_BASE;
        cfg.stack_size = APP_STACK_SIZE;
        cfg.heap_base = APP_HEAP_BASE;
        cfg.heap_size = APP_HEAP_SIZE;
        cfg.platform = &g_plat;

        rc = mv_loader_exec((const void *)ELF_BUF, size, &cfg, &rep);
        out_str("\r\n[stage2] mv_loader_exec rc = ");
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
        out_str("[stage2] display: fills=");
        out_dec(g_fills);
        out_str(" pixels=");
        out_dec(g_pixels);
        out_str("\r\n");
        out_str("[stage2] flushing framebuffer to LCD ...\r\n");
        lcd_x10i_flush_all();
        out_str("[stage2] picture is on the LCD now\r\n");
    }

    out_str("[stage2] done, holding picture ~5 s, then reset...\r\n");
    for (spin = 0; spin < 0x14000000u; spin++) {
    }
    *(volatile uint32_t *)0xA003001Cu = 0x1209u;
    for (;;) {
    }
}