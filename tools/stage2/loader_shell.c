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
#include "fat_ro.h"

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
static volatile uint32_t g_pixels, g_fills;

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

/* ---- real monotonic millisecond clock: MT6261 GPT4 (26 MHz) -------------
 * Sequence from ALTROM gpt.c (verified timer block at 0xA00C0000): open the
 * GPT clock gate (PDN_CON2 bit 2) and start GPT4 free-running.  Used by
 * api->millis()/delay_ms() so Doom's I_GetTime() runs on real time. */
#define GPT4_CON    (*(volatile uint32_t *)0xA00C0028u)
#define GPT4_DAT    (*(volatile uint32_t *)0xA00C002Cu)
#define GPT_PDN_CLR (*(volatile uint32_t *)0xA0010328u)

static uint32_t gpt_last, gpt_rem, gpt_ms;

static void gpt_init(void)
{
    GPT_PDN_CLR = 1u << 2;
    if ((GPT4_CON & 2u) == 0u) {          /* lock bit: already running */
        GPT4_CON |= 1u;                   /* enable */
    }
    gpt_last = GPT4_DAT;
    gpt_rem = 0;
    gpt_ms = 0;
}

static uint32_t gpt_millis(void)
{
    uint32_t now = GPT4_DAT;
    uint32_t dt = now - gpt_last;
    uint32_t add;

    gpt_last = now;
    gpt_rem += dt;
    add = gpt_rem / 26000u;
    gpt_rem -= add * 26000u;
    gpt_ms += add;
    return gpt_ms;
}

static uint32_t p_millis(void *u)  { (void)u; return gpt_millis(); }

/* ====================================================================== */
/* SD launcher: browse folders and *.ELF on microSD.  UP/DOWN select,     */
/* OK = open folder / run ELF, RSOFT = up one folder, LSOFT = USB mode.   */
/* ====================================================================== */
#define MENU_MAX 24
#define MENU_VISIBLE 10

typedef struct {
    char     short_name[13];   /* 8.3 name used for fat_open()              */
    char     disp[32];         /* shown name (LFN, else 8.3; dirs get '/')  */
    uint32_t size;
    uint8_t  is_dir;
} menu_item_t;

/* Menu table and current path live in PSRAM to keep stage2 BSS small. */
#define MENU_BUF_ADDR 0x00001000u
#define CWD_BUF_ADDR  0x00001600u

static menu_item_t *const g_menu = (menu_item_t *)MENU_BUF_ADDR;
static char *const g_cwd = (char *)CWD_BUF_ADDR;
static int g_menu_count;
static int g_menu_sel;
static fat_file_t g_app_file;
static int g_app_file_open;

static int name_ends_with_elf(const char *n)
{
    int len = slen(n);

    if (len < 4) {
        return 0;
    }
    n += len - 4;
    return n[0] == '.' &&
           (n[1] == 'E' || n[1] == 'e') &&
           (n[2] == 'L' || n[2] == 'l') &&
           (n[3] == 'F' || n[3] == 'f');
}

static void set_disp(menu_item_t *m, const fat_entry_t *e)
{
    const char *s = (e->long_name[0] != '\0') ? e->long_name : e->name;
    int is_dir = (e->attr & FAT_ATTR_DIR) != 0u;
    int max = is_dir ? 20 : 23;
    int i = 0;

    while (i < max && s[i] != '\0') {
        m->disp[i] = s[i];
        i++;
    }
    if (s[i] != '\0') {
        m->disp[i++] = '~';
    }
    if (is_dir && i < 24) {
        m->disp[i++] = '/';
    }
    m->disp[i] = '\0';
}

static int menu_collect_cb(const fat_entry_t *e, void *user)
{
    int i;
    uint8_t is_dir;
    menu_item_t *m;

    (void)user;
    if ((e->attr & (FAT_ATTR_HIDDEN | FAT_ATTR_SYS)) != 0u) {
        return 0;                                   /* keep system folders out */
    }
    is_dir = ((e->attr & FAT_ATTR_DIR) != 0u) ? 1u : 0u;
    if (!is_dir && !name_ends_with_elf(e->name) && !name_ends_with_elf(e->long_name)) {
        return 0;
    }
    if (g_menu_count >= MENU_MAX) {
        return 1;                                   /* stop scanning */
    }
    m = &g_menu[g_menu_count];
    for (i = 0; i < 12 && e->name[i] != '\0'; i++) {
        m->short_name[i] = e->name[i];
    }
    m->short_name[i] = '\0';
    set_disp(m, e);
    m->size = e->size;
    m->is_dir = is_dir;
    g_menu_count++;
    return 0;
}

static void refresh_dir(void)
{
    g_menu_count = 0;
    g_menu_sel = 0;
    (void)fat_list_dir(g_cwd[0] != '\0' ? g_cwd : "/", menu_collect_cb, 0);
}

static void cwd_up(void)
{
    int n = slen(g_cwd);

    while (n > 0 && g_cwd[n - 1] != '/') {
        n--;
    }
    g_cwd[n > 0 ? n - 1 : 0] = '\0';
}

static int cwd_down(const char *name)
{
    int n = slen(g_cwd);
    int m = slen(name);
    int i;

    if (n + 1 + m >= 63) {
        return 0;
    }
    g_cwd[n++] = '/';
    for (i = 0; i < m; i++) {
        g_cwd[n++] = name[i];
    }
    g_cwd[n] = '\0';
    return 1;
}

static char *build_item_path(char *out, const char *name)
{
    const char *d = g_cwd;
    char *p = out;

    while (*d != '\0') {
        *p++ = *d++;
    }
    *p++ = '/';
    while (*name != '\0') {
        *p++ = *name++;
    }
    *p = '\0';
    return out;
}

/* ---- launcher look & feel (modern dark cards) -------------------------- */
#define UI_BG       0x0884u   /* #0b1220 */
#define UI_SURF     0x1106u   /* #172033 */
#define UI_SURF2    0x1947u   /* #1e293b */
#define UI_ACCENT   0x269Du   /* #22d3ee */
#define UI_TEXT     0xE75Eu   /* #e2e8f0 */
#define UI_MUTED    0x63B1u   /* #64748b */
#define UI_LINE     0x320Au   /* #334155 */
#define UI_AMBER    0xFDE4u   /* #fbbf24 */
#define UI_AMBER_BG 0x79A1u   /* #78350f */
#define UI_TEAL_BG  0x0BB2u   /* #0e7490 */
#define UI_GREEN    0x3693u   /* #34d399 */

#define LIST_Y0     68
#define LIST_ROWH   21
#define LIST_H      19
#define LIST_TRACK  208

static char *launcher_put_dec(char *p, uint32_t v)
{
    char tmp[10];
    int n = 0;

    do {
        uint32_t r = v;
        uint32_t q = 0;

        while (r >= 10u) { r -= 10u; q++; }
        tmp[n++] = (char)('0' + r);
        v = q;
    } while (v != 0u && n < 10);
    while (n > 0) {
        *p++ = tmp[--n];
    }
    return p;
}

static uint32_t launcher_udiv(uint32_t num, uint32_t den)
{
    uint32_t q = 0;

    while (num >= den) {
        num -= den;
        q++;
    }
    return q;
}

static int ui_inset(int r, int i)
{
    if (r <= 1) {
        return 0;
    }
    if (r == 2) {
        return (i == 0) ? 1 : 0;
    }
    if (r == 3) {
        return (i == 0) ? 2 : ((i == 1) ? 1 : 0);
    }
    return (i == 0) ? 3 : ((i == 1) ? 1 : ((i == 2) ? 1 : 0));
}

/* Filled rounded rectangle (radius 0..6). */
static void ui_rrect(int x, int y, int w, int h, int r, uint16_t col)
{
    int i;

    if (r > h / 2) {
        r = h / 2;
    }
    if (r > w / 2) {
        r = w / 2;
    }
    for (i = 0; i < r; i++) {
        int ins = ui_inset(r, i);
        lcd_x10i_fill_rect(x + ins, y + i, w - ins * 2, 1, col);
        lcd_x10i_fill_rect(x + ins, y + h - 1 - i, w - ins * 2, 1, col);
    }
    if (h - r * 2 > 0) {
        lcd_x10i_fill_rect(x, y + r, w, h - r * 2, col);
    }
}

static void ui_dot(int x, int y, int d, uint16_t col)
{
    ui_rrect(x, y, d, d, d > 4 ? 3 : d / 2, col);
}

static void ui_badge(int x, int y, int is_dir, int selected)
{
    uint16_t bg = selected ? UI_BG : (is_dir ? UI_AMBER_BG : UI_TEAL_BG);

    ui_rrect(x, y, 16, 16, 5, bg);
    if (is_dir) {
        lcd_x10i_fill_rect(x + 3, y + 4, 5, 2, UI_AMBER);
        lcd_x10i_fill_rect(x + 3, y + 5, 10, 7, UI_AMBER);
    } else {
        lcd_x10i_fill_rect(x + 4, y + 3, 8, 10, UI_TEXT);
        lcd_x10i_fill_rect(x + 4, y + 3, 8, 2, UI_ACCENT);
        lcd_x10i_fill_rect(x + 6, y + 7, 4, 1, UI_MUTED);
        lcd_x10i_fill_rect(x + 6, y + 10, 4, 1, UI_MUTED);
    }
}

static void launcher_draw(const char *status)
{
    int i, first = 0;
    const char *msg;

    lcd_x10i_clear(UI_BG);

    /* header: brand chip, big title, SD pill */
    lcd_x10i_draw_text(12, 8, 1, "X10i", UI_ACCENT, UI_BG);
    lcd_x10i_draw_text(12, 18, 2, "ELF Loader", UI_TEXT, UI_BG);
    ui_rrect(188, 18, 42, 18, 5, UI_SURF2);
    ui_dot(196, 25, 5, UI_GREEN);
    lcd_x10i_draw_text(206, 23, 1, "SD", UI_ACCENT, UI_SURF2);

    /* path pill */
    ui_rrect(10, 46, 220, 18, 5, UI_SURF);
    ui_dot(18, 52, 6, UI_ACCENT);
    lcd_x10i_draw_text(30, 51, 1, g_cwd[0] != '\0' ? g_cwd : "/", UI_TEXT, UI_SURF);

    if (g_menu_count == 0) {
        ui_rrect(98, 112, 44, 44, 10, UI_SURF2);
        lcd_x10i_fill_rect(110, 128, 13, 5, UI_AMBER);
        lcd_x10i_fill_rect(107, 132, 27, 13, UI_AMBER);
        msg = (g_cwd[0] != '\0') ? "Empty folder" : "No .ELF files on SD root";
        lcd_x10i_draw_text((240 - slen(msg) * 8) >> 1, 172, 1, msg, UI_TEXT, UI_BG);
        msg = (g_cwd[0] != '\0') ? "LSOFT / RSOFT = UP" : "LSOFT = USB mode";
        lcd_x10i_draw_text((240 - slen(msg) * 8) >> 1, 190, 1, msg, UI_MUTED, UI_BG);
    } else {
        first = g_menu_sel - MENU_VISIBLE / 2;
        if (first > g_menu_count - MENU_VISIBLE) {
            first = g_menu_count - MENU_VISIBLE;
        }
        if (first < 0) {
            first = 0;
        }
        for (i = first; i < g_menu_count && i < first + MENU_VISIBLE; i++) {
            int k = i - first;
            int sel = (i == g_menu_sel);
            int y = LIST_Y0 + k * LIST_ROWH;

            ui_rrect(8, y, 224, LIST_H, 5, sel ? UI_ACCENT : UI_SURF);
            ui_badge(12, y + 2, g_menu[i].is_dir, sel);
            lcd_x10i_draw_text(34, y + 6, 1, g_menu[i].disp,
                               sel ? UI_BG : UI_TEXT,
                               sel ? UI_ACCENT : UI_SURF);
            if (g_menu[i].is_dir) {
                lcd_x10i_draw_text(216, y + 6, 1, ">",
                                   sel ? UI_BG : UI_MUTED,
                                   sel ? UI_ACCENT : UI_SURF);
            }
        }

        /* bottom info card: type/size + position */
        {
            char line[28];
            char *p = line;
            char cnt[12];
            char *q = cnt;

            ui_rrect(10, 278, 220, 18, 5, UI_SURF2);
            if (g_menu[g_menu_sel].is_dir) {
                const char *s = "Folder";

                while (*s != '\0') {
                    *p++ = *s++;
                }
            } else {
                const char *s = "ELF";

                while (*s != '\0') {
                    *p++ = *s++;
                }
                *p++ = ' ';
                *p++ = ' ';
                p = launcher_put_dec(p, g_menu[g_menu_sel].size);
                *p++ = ' ';
                *p++ = 'b';
            }
            *p = '\0';
            lcd_x10i_draw_text(18, 283, 1, line,
                               g_menu[g_menu_sel].is_dir ? UI_AMBER : UI_TEXT, UI_SURF2);

            q = launcher_put_dec(q, (uint32_t)(g_menu_sel + 1));
            *q++ = '/';
            q = launcher_put_dec(q, (uint32_t)g_menu_count);
            *q = '\0';
            lcd_x10i_draw_text(222 - slen(cnt) * 8, 283, 1, cnt, UI_ACCENT, UI_SURF2);

            if (g_menu_count > MENU_VISIBLE) {
                int max_first = g_menu_count - MENU_VISIBLE;
                int thumb_h = (int)launcher_udiv((uint32_t)LIST_TRACK * MENU_VISIBLE,
                                                 (uint32_t)g_menu_count);
                int thumb_y;

                if (thumb_h < 18) {
                    thumb_h = 18;
                }
                thumb_y = LIST_Y0 + (int)launcher_udiv(
                    (uint32_t)(LIST_TRACK - thumb_h) * (uint32_t)first, (uint32_t)max_first);
                ui_rrect(236, LIST_Y0, 3, LIST_TRACK, 1, UI_LINE);
                ui_rrect(236, thumb_y, 3, thumb_h, 1, UI_ACCENT);
            }
        }
    }

    /* hint line + gesture bar */
    if (status == 0) {
        msg = (g_cwd[0] != '\0') ? "OK=RUN  LSOFT/RSOFT=UP" : "UP/DN OK=RUN  LSOFT=USB";
        lcd_x10i_draw_text((240 - slen(msg) * 8) >> 1, 302, 1, msg, UI_MUTED, UI_BG);
    } else {
        lcd_x10i_draw_text((240 - slen(status) * 8) >> 1, 302, 1, status, UI_AMBER, UI_BG);
    }
    ui_rrect(84, 314, 72, 3, 1, UI_LINE);
    lcd_x10i_flush_all();
}

static void launcher_run_file(const mv_exec_config_t *cfg, const menu_item_t *it)
{
    char path[80];
    fat_file_t f;
    uint32_t sz = it->size;
    int rc;

    build_item_path(path, it->short_name);
    out_str("[stage2] open ");
    out_str(path);
    out_str("\r\n");
    launcher_draw("LOADING ...");
    rc = fat_open(path, &f);
    if (rc == FAT_OK && sz != 0u && sz <= ELF_BUF_MAX) {
        rc = fat_read(&f, (void *)ELF_BUF, sz);
        if (rc == (int)sz) {
            g_fills = 0;
            g_pixels = 0;
            out_str("[stage2] running mv_loader_exec ...\r\n");
            g_app_file_open = 0;
            rc = mv_loader_exec((const void *)ELF_BUF, sz, cfg, 0);
            g_app_file_open = 0;
            lcd_x10i_set_madctl(0u);    /* apps may rotate the panel; restore menu */
            out_str("[stage2] mv_loader_exec rc = ");
            if (rc < 0) {
                out_str("-");
                out_dec((uint32_t)(-rc));
                out_str(" (");
                out_str(mv_loader_strerror(rc));
                out_str(")");
            } else {
                out_dec((uint32_t)rc);
            }
            out_str("\r\n");
            if (rc < 0) {
                launcher_draw("LOADER ERROR - see USB log");
                lcd_x10i_delay_ms(1500u);
            }
            return;                                 /* menu drawn immediately */
        }
        out_str("[stage2] fat_read failed rc = ");
        out_dec((uint32_t)(rc < 0 ? -rc : rc));
        out_str("\r\n");
        launcher_draw("READ ERROR - see USB log");
        lcd_x10i_delay_ms(1500u);
        return;
    }
    out_str("[stage2] fat_open/size failed rc = ");
    out_dec((uint32_t)(rc < 0 ? -rc : rc));
    out_str("\r\n");
    launcher_draw("OPEN ERROR - see USB log");
    lcd_x10i_delay_ms(1500u);
}

/* Returns only when the user presses LSOFT (switch to USB upload mode) or
 * when the card has no usable entries at all (then USB mode starts). */
static void sd_launcher(const mv_exec_config_t *cfg)
{
    int key;
    int rc;

    out_str("[stage2] mount microSD ...\r\n");
    g_cwd[0] = '\0';
    g_menu_count = 0;
    g_menu_sel = 0;
    rc = fat_mount();
    if (rc != FAT_OK) {
        out_str("[stage2] SD mount failed rc=");
        out_dec((uint32_t)(-rc));
        out_str(" -> USB upload mode\r\n");
        /* Clean screen: uninitialised ST7789 GRAM looks like colour noise. */
        launcher_draw("USB upload mode");
        return;
    }
    refresh_dir();
    out_str("[stage2] entries: ");
    out_dec((uint32_t)g_menu_count);
    out_str("\r\n");
    if (g_menu_count == 0) {
        out_str("[stage2] nothing on SD -> USB upload mode\r\n");
        launcher_draw("USB upload mode");
        return;
    }

    launcher_draw(0);
    for (;;) {
        key = p_key_poll(0);
        if (key == MV_KEY_NONE) {
            lcd_x10i_delay_ms(5u);
            continue;
        }
        if (key == MV_KEY_SOFT1 && g_cwd[0] == '\0') {
            out_str("[stage2] LSOFT: USB mode\r\n");
            return;
        }
        if (key == MV_KEY_UP) {
            if (g_menu_sel > 0) {
                g_menu_sel--;
                launcher_draw(0);
            }
        } else if (key == MV_KEY_DOWN) {
            if (g_menu_sel < g_menu_count - 1) {
                g_menu_sel++;
                launcher_draw(0);
            }
        } else if ((key == MV_KEY_SOFT1 || key == MV_KEY_SOFT2) && g_cwd[0] != '\0') {
            /* Inside a folder both soft keys go up one level (left = Back);
             * LSOFT switches to USB mode only at the root. */
            cwd_up();
            out_str("[stage2] up ");
            out_str(g_cwd[0] != '\0' ? g_cwd : "/");
            out_str("\r\n");
            refresh_dir();
            launcher_draw(0);
        } else if (key == MV_KEY_OK && g_menu_count > 0) {
            if (g_menu[g_menu_sel].is_dir) {
                if (cwd_down(g_menu[g_menu_sel].short_name)) {
                    out_str("[stage2] cd ");
                    out_str(g_cwd);
                    out_str("\r\n");
                    refresh_dir();
                    launcher_draw(0);
                }
            } else {
                launcher_run_file(cfg, &g_menu[g_menu_sel]);
                refresh_dir();
                launcher_draw(0);
            }
        }
    }
}

static void p_delay_ms(void *u, uint32_t ms)
{
    uint32_t t0, n;

    (void)u;
    if (ms == 0u) {
        return;
    }
    t0 = GPT4_DAT;
    n = ms * 26000u;
    while ((GPT4_DAT - t0) < n) {
    }
}

/* ---- application file API backed by the read-only FAT driver ----------
 * One open read-only file at a time (enough for config/WAD streaming and
 * for any single-file app).  Handles are 1 (open) or -1; g_app_file and
 * g_app_file_open are declared with the launcher above. */
static int32_t p_file_open(void *u, const char *p, uint32_t flags)
{
    int r;

    (void)u;
    if (p == 0 || g_app_file_open || flags == 0u ||
        (flags & ~MV_OPEN_READ) != 0u || (flags & MV_OPEN_READ) == 0u) {
        return -1;
    }
    r = fat_open(p, &g_app_file);
    if (r != FAT_OK) {
        return -1;
    }
    g_app_file_open = 1;
    return 1;
}

static int32_t p_file_read(void *u, int32_t fd, void *buf, uint32_t len)
{
    int r;

    (void)u;
    if (fd != 1 || !g_app_file_open || buf == 0) {
        return -1;
    }
    r = fat_read(&g_app_file, buf, len);
    return (r < 0) ? -1 : r;
}

static int32_t p_file_write(void *u, int32_t fd, const void *buf, uint32_t len)
{
    (void)u; (void)fd; (void)buf; (void)len;
    return -1;                              /* SD is mounted read-only */
}

static int32_t p_file_seek(void *u, int32_t fd, int32_t off, uint32_t whence)
{
    int32_t base, pos;

    (void)u;
    if (fd != 1 || !g_app_file_open) {
        return -1;
    }
    base = (whence == MV_SEEK_SET) ? 0 :
           (whence == MV_SEEK_CUR) ? (int32_t)g_app_file.pos :
           (whence == MV_SEEK_END) ? (int32_t)g_app_file.size : 0;
    if (whence != MV_SEEK_SET && whence != MV_SEEK_CUR && whence != MV_SEEK_END) {
        return -1;
    }
    pos = base + off;
    if (pos < 0) {
        return -1;
    }
    if (fat_seek(&g_app_file, (uint32_t)pos) != FAT_OK) {
        return -1;
    }
    return pos;
}

static int32_t p_file_close(void *u, int32_t fd)
{
    (void)u;
    if (fd != 1 || !g_app_file_open) {
        return -1;
    }
    g_app_file_open = 0;
    g_app_file.valid = 0;
    return 0;
}

static void p_debug_write(void *u, const char *text, uint32_t len)
{
    (void)u;
    if (text != 0 && len > 0u) {
        ((brom_write_t)BROM_USB_WRITE)(text, (int)len, 0);
        ((brom_flush_t)BROM_USB_FLUSH)();
    }
}

static void p_lcd_flush(void *u)
{
    (void)u;
    lcd_x10i_flush_all();
}

static uint16_t *p_lcd_framebuffer(void *u)
{
    (void)u;
    return lcd_x10i_fb();
}

/* Fast path for palette-indexed 320x200 frames (Doom): runs from SRAM at
 * full speed, rotates 90 degrees clockwise (the orientation that was
 * upright with the software rotator), scales 200 -> 240 rows, converts
 * palette indices to RGB565 and flushes the LCD. */
static uint16_t g_show_pal[256];
static uint8_t g_show_line[320];

static void p_lcd_show_indexed(void *u, const uint8_t *src, const uint16_t *pal,
                               int32_t src_w, int32_t src_h)
{
    uint16_t *fb = lcd_x10i_fb();
    int sy, dx, dy, i, ix0, ix1;
    const uint16_t *p = g_show_pal;

    (void)u;
    if (src == 0 || pal == 0 || fb == 0 || src_w != 320 || src_h != 200) {
        return;
    }
    for (i = 0; i < 256; i++) {
        g_show_pal[i] = pal[i];
    }
    /* Orientation: dest column dx = 239 - ix, source row sy = ix*200/240
     * (90 degrees clockwise, the orientation verified upright on the phone).
     * Process one source row at a time: read 320 bytes sequentially (32-bit
     * copies) into an SRAM line buffer, then scatter the 1-2 destination
     * columns that this source row contributes. */
    for (sy = 0; sy < 200; sy++) {
        const uint32_t *sw = (const uint32_t *)(src + sy * 320);
        uint32_t *lw = (uint32_t *)g_show_line;

        for (i = 0; i < 80; i++) {
            lw[i] = sw[i];
        }
        ix0 = (sy * 6 + 4) / 5;              /* first ix with ymap[ix] == sy */
        ix1 = ((sy + 1) * 6 + 4) / 5 - 1;    /* last  ix with ymap[ix] == sy */
        if (ix0 > 239) {
            ix0 = 239;
        }
        if (ix1 > 239) {
            ix1 = 239;
        }
        if (ix0 > ix1) {
            continue;
        }
        dx = 239 - ix0;
        if (ix0 == ix1) {
            uint16_t *row = fb + dx;

            for (dy = 0; dy < 320; dy++, row += 240) {
                *row = p[g_show_line[dy]];
            }
        } else {
            int dx2 = 239 - ix1;
            uint16_t *r1 = fb + dx;
            uint16_t *r2 = fb + dx2;

            for (dy = 0; dy < 320; dy++, r1 += 240, r2 += 240) {
                uint16_t v = p[g_show_line[dy]];

                *r1 = v;
                *r2 = v;
            }
        }
    }
    lcd_x10i_flush_all();
}

static void p_icache(void *u) { (void)u; }

static const mv_platform_t g_plat = {
    0,
    p_lcd_width, p_lcd_height, p_fill,
    p_key_poll, p_millis, p_delay_ms,
    p_file_open, p_file_read, p_file_write, p_file_seek, p_file_close,
    p_debug_write, p_icache, p_lcd_flush, p_lcd_framebuffer, p_lcd_show_indexed
};

void stage2_main(void)
{
    volatile uint32_t spin;
    mv_exec_config_t cfg;
    mv_load_report_t rep;
    uint8_t sizebuf[4];
    uint32_t size;
    int32_t rc;

    out_str("\r\n[stage2] X10i ELF loader\r\n");
    out_str("[stage2] PLL+PSRAM ...\r\n");
    set_plls();
    enable_psram();
    gpt_init();
    out_str("[stage2] PSRAM ready, remap=");
    out_hex(r32(EMI_CTRL_REMAP));
    out_str(" flash@0x10000000=");
    out_hex(r32(0x10000000u));
    out_str("\r\n");

    out_str("[stage2] LCD init (pins 45..49) ...\r\n");
    lcd_x10i_init();
    /* Paint GRAM black before the backlight turns on: uninitialised ST7789
     * GRAM otherwise flashes as colour noise. */
    lcd_x10i_clear(0x0000u);
    lcd_x10i_flush_all();
    lcd_x10i_backlight(0, 7);
    lcd_x10i_backlight(1, 7);
    out_str("[stage2] LCD ready, framebuffer @");
    out_hex(LCD_X10I_FB_ADDR);
    out_str("\r\n");
    keypad_init();
    out_str("[stage2] keypad ready (20 keys)\r\n");

    cfg.load_base = APP_LOAD_BASE;
    cfg.load_size = APP_LOAD_SIZE;
    cfg.stack_base = APP_STACK_BASE;
    cfg.stack_size = APP_STACK_SIZE;
    cfg.heap_base = APP_HEAP_BASE;
    cfg.heap_size = APP_HEAP_SIZE;
    cfg.platform = &g_plat;

    /* Interactive SD launcher (blocks until LSOFT or no .ELF files). */
    sd_launcher(&cfg);

    out_str("[stage2] USB upload mode\r\n");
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