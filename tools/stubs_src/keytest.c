/*
 * keytest.c - stage2 diagnostic: watch the X10i keypad registers and print
 * every stable change over BootROM USB.
 *
 * Register map is the MT6261 keypad block (same as ALTROM's defines.h for
 * the Nokia 130 Music): KP_STATUS at 0xA00D0000, KP_MEM1..5 at
 * 0xA00D0004..0xA00D0014.  The X10i ROM (open part) confirms the block base:
 *   0x10026818  reads 0xA00D0004..0xA00D0010 (MEM1..MEM4 as 16-bit halves)
 *   0x1002DAA0  clears 0xA00D0024 after its 5-pin setup loop
 *   0x1002DA7C  keypad init: loops 5 pins from a runtime config struct
 *               (0xF0165B4C, 0xF0165B51), then clears 0xA00D0024.
 * The actual pin numbers and the bit->key layout live in the board/NVRAM
 * config (0xF0xxxxxx RAM), so the matrix can only be mapped on the phone.
 *
 * Two phases:
 *   1) read-only: no writes at all, just watch the registers.
 *   2) write the ALTROM-style keypad mux (0xA0020C10=0x11111100,
 *      0xA0020C20=0x11111111) and watch again.  Those are the reset/default
 *      GPIO mode values of this chip (X10i ROM table at 0x100D338C has
 *      0x11111100 / 0x11111101 here), so the write is low risk.
 *
 * Output through BootROM usb_uart_write (0xFFF00B7F) + flush (0xFFF01CB1).
 * set_plls() is called for timing only (PSRAM is not enabled, no flash/SD).
 * Ends with a watchdog soft reset.
 *
 * License: MIT.
 */
#include <stdint.h>

#define BROM_USB_WRITE  0xFFF00B7Fu
#define BROM_USB_FLUSH  0xFFF01CB1u
#define WDT_TIMER       0xA003001Cu

#define KP_BASE         0xA00D0000u
#define GPIO_MODE_BASE  0xA0020C00u
#define KP_BL_REG       0xA0700C80u

/* PLL registers - same sequence as tools/stubs_src/psram_test.c (proven on
 * the X10i).  Only the clocks are raised; PSRAM/EMI remap is NOT touched.
 * Needed so the busyloops below run at the documented ~166 MHz (the BootROM
 * starts the core on the slow 26 MHz oscillator, where the same loop would
 * be ~6x longer and blow the 40 s host timeout). */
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

/* polling schedule: delay_ms() follows ALTROM's sleep(x*200) ~= x ms */
#define POLL_MS         25u
#define DEBOUNCE_MS     15u
#define PHASE1_POLLS    240u    /* ~6 s read-only                */
#define PHASE2_POLLS    800u    /* ~20 s after writing the mux   */
#define COOLDOWN_POLLS  3       /* >= 100 ms between printed changes */

/* registers we snapshot: 0xA00D0000,04,..,24 (10 words) */
#define KP_WORDS        10
static const char *const kp_names[KP_WORDS] = {
    "STATUS", "MEM1", "MEM2", "MEM3", "MEM4", "MEM5", "R18", "R1C", "R20", "R24"
};

/* ---- output through BootROM USB ---------------------------------------- */
typedef int (*brom_write_t)(const char *data, int bytes, int timeout);
typedef void (*brom_flush_t)(void);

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

/* hex digits are computed arithmetically (no lookup table to truncate) */
static void out_hex32(uint32_t v)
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
        buf[--i] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u && i > 0);
    out_str(&buf[i]);
}

/* ---- MMIO helpers ------------------------------------------------------- */
static uint32_t r32(uint32_t addr) { return *(volatile uint32_t *)addr; }
static void w32(uint32_t addr, uint32_t value) { *(volatile uint32_t *)addr = value; }
static uint16_t r16(uint32_t addr) { return *(volatile uint16_t *)addr; }
static void w16(uint32_t addr, uint16_t value) { *(volatile uint16_t *)addr = value; }

static void w16_masked(uint32_t addr, uint16_t value, uint16_t mask)
{
    uint16_t tmp = r16(addr);

    tmp = (uint16_t)((tmp & (uint16_t)~mask) | (value & mask));
    w16(addr, tmp);
}

/* same busy-wait style as ALTROM's sleep(): ~1 unit = ~5 us on MT6261 */
static void sleep_units(uint32_t n)
{
    volatile uint32_t i;

    while (n-- != 0u) {
        for (i = 0; i < 100u; i++) {
            __asm__ volatile("nop");
        }
    }
}

static void delay_ms(uint32_t ms)
{
    while (ms-- != 0u) {
        sleep_units(200u);
    }
}

/* same as psram_test.c set_plls(): clocks only, no EMI/PSRAM changes */
static void set_plls(void)
{
    w16(PLL_CTRL_CON2, 0);
    w16(PLL_CTRL_CON3, 0);
    w16(PLL_CTRL_CON0, 0);
    sleep_units(3);

    w16_masked(PLL_CTRL_UPLL_CON0, 1, 1);

    w16(PLL_CTRL_EPLL_CON0, 0x1840);
    w16_masked(PLL_CTRL_EPLL_CON1, 0x100, 0x100);

    w16(PLL_CTRL_MDDS_CON0, 1);
    w16_masked(PLL_CTRL_MPLL_CON0, 1, 1);
    sleep_units(1);

    w16(PLL_CTRL_EDDS_CON0, 1);
    w16_masked(PLL_CTRL_EPLL_CON0, 1, 1);
    sleep_units(70);

    w16_masked(PLL_CTRL_CLK_CONDB, 0x4000, 0x4000);
    sleep_units(1);
    w32(PLL_CTRL_CLK_CONDC, 0x8048);
    w32(PLL_CTRL_CLK_CONDH, 0xD002);
    w32(PLL_CTRL_CLK_CONDC, 0xB6A0);
}

/* ---- keypad register access -------------------------------------------- */
static void kp_read(uint32_t *out)
{
    int i;

    for (i = 0; i < KP_WORDS; i++) {
        out[i] = r32(KP_BASE + (uint32_t)i * 4u);
    }
}

static int kp_same(const uint32_t *a, const uint32_t *b)
{
    int i;

    for (i = 0; i < KP_WORDS; i++) {
        if (a[i] != b[i]) {
            return 0;
        }
    }
    return 1;
}

static void kp_print(const char *tag, const uint32_t *v)
{
    out_str(tag);
    out_str(": STATUS="); out_hex32(v[0]);
    out_str(" MEM1="); out_hex32(v[1]);
    out_str(" MEM2="); out_hex32(v[2]);
    out_str(" MEM3="); out_hex32(v[3]);
    out_str("\r\n");
    out_str("    MEM4="); out_hex32(v[4]);
    out_str(" MEM5="); out_hex32(v[5]);
    out_str(" R18="); out_hex32(v[6]);
    out_str(" R1C="); out_hex32(v[7]);
    out_str(" R20="); out_hex32(v[8]);
    out_str(" R24="); out_hex32(v[9]);
    out_str("\r\n");
}

/* print changed registers and the individual bits that toggled */
static void kp_diff(const uint32_t *oldv, const uint32_t *newv)
{
    int i, b;

    for (i = 0; i < KP_WORDS; i++) {
        uint32_t ch = oldv[i] ^ newv[i];
        uint32_t set = newv[i] & ch;
        uint32_t clr = oldv[i] & ch;

        if (ch == 0u) {
            continue;
        }
        out_str("    CHG "); out_str(kp_names[i]);
        out_str(": "); out_hex32(oldv[i]);
        out_str(" -> "); out_hex32(newv[i]);
        out_str(" setBits="); out_hex32(set);
        out_str(" clrBits="); out_hex32(clr);
        for (b = 0; b < 32; b++) {
            uint32_t m = 1u << b;
            if ((set & m) != 0u) {
                out_str(" +"); out_str(kp_names[i]); out_str("["); out_dec((uint32_t)b); out_str("]");
            } else if ((clr & m) != 0u) {
                out_str(" -"); out_str(kp_names[i]); out_str("["); out_dec((uint32_t)b); out_str("]");
            }
        }
        out_str("\r\n");
    }
}

static void print_gpio_mode(const char *tag)
{
    int i;

    out_str(tag);
    for (i = 0; i < 7; i++) {
        out_str(" "); out_hex32(r32(GPIO_MODE_BASE + (uint32_t)i * 0x10u));
    }
    out_str("\r\n");
}

/* watch the registers for `polls` intervals of POLL_MS; prints stable changes */
static void watch(const char *phase, uint32_t polls)
{
    uint32_t stable[KP_WORDS], cur[KP_WORDS], again[KP_WORDS];
    uint32_t n;
    int cooldown = 0;

    kp_read(stable);
    out_str(phase);
    out_str(" baseline\r\n");
    kp_print("  KP", stable);

    for (n = 0; n < polls; n++) {
        delay_ms(POLL_MS);
        if (cooldown > 0) {
            cooldown--;
            continue;
        }
        kp_read(cur);
        if (kp_same(cur, stable)) {
            continue;
        }
        delay_ms(DEBOUNCE_MS);
        kp_read(again);
        if (!kp_same(again, cur)) {
            continue;               /* still bouncing; re-check next poll */
        }
        kp_print("  KP", again);  /* full snapshot of the new stable state */
        kp_diff(stable, again);
        {
            int i;
            for (i = 0; i < KP_WORDS; i++) {
                stable[i] = again[i];
            }
        }
        cooldown = COOLDOWN_POLLS;
    }
}

void stage2_main(void)
{
    volatile uint32_t spin;

    out_str("\r\n[keytest] MAXVI X10i keypad register probe (read-only + mux phase)\r\n");
    out_str("[keytest] set_plls() (clocks only, no PSRAM/EMI changes) ...\r\n");
    set_plls();
    out_str("[keytest] PLLs set; KP_STATUS=0xA00D0000, KP_MEM1..5=0xA00D0004..0xA00D0014\r\n");
    out_str("[keytest] GPIO mode 0xA0020C00..0xA0020C60 (before):\r\n");
    print_gpio_mode("[keytest]  mode:");
    out_str("[keytest] KP_BL(0xA0700C80)="); out_hex32(r32(KP_BL_REG));
    out_str("\r\n");
    out_str("[keytest] PHASE 1 (~6 s, NO writes): press keys one by one, release each, WAIT\r\n");

    watch("PHASE1", PHASE1_POLLS);

    out_str("[keytest] PHASE 2: writing keypad mux: 0xA0020C10=0x11111100, 0xA0020C20=0x11111111\r\n");
    {
        uint32_t m0 = r32(GPIO_MODE_BASE + 0x10u);
        uint32_t m1 = r32(GPIO_MODE_BASE + 0x20u);

        out_str("[keytest]  before: 0C10="); out_hex32(m0);
        out_str(" 0C20="); out_hex32(m1);
        out_str("\r\n");
        w32(GPIO_MODE_BASE + 0x10u, 0x11111100u);
        w32(GPIO_MODE_BASE + 0x20u, 0x11111111u);
        out_str("[keytest]  after:  0C10="); out_hex32(r32(GPIO_MODE_BASE + 0x10u));
        out_str(" 0C20="); out_hex32(r32(GPIO_MODE_BASE + 0x20u));
        out_str("\r\n");
    }
    print_gpio_mode("[keytest]  mode:");
    out_str("[keytest] PHASE 2 (~20 s): press keys one by one again (0-9, *, #, up/down/left/right, OK,\r\n");
    out_str("[keytest]  left/right soft, green, red), release each, WAIT ~0.3 s between keys\r\n");

    watch("PHASE2", PHASE2_POLLS);

    out_str("[keytest] done, resetting via 0xA003001C=0x1209 ...\r\n");
    for (spin = 0; spin < 0x04000000u; spin++) {
    }
    w32(WDT_TIMER, 0x1209u);
    for (;;) {
    }
}
