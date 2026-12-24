/*
 * psram_test.c - stage2 test: bring up the 4 MiB PSRAM on MT6261 and test it.
 *
 * Register sequences follow Fernly's BSD-2-Clause scripts scriptic/set-plls.S
 * and scriptic/enable-psram.S (github.com/theverygaming/fernly6261, originally
 * Sean Cross / xobs), cross-checked against linux-dev-arch/ALTROM's
 * init_hw.c (set_plls, enable_psram).  Key detail from ALTROM: EMI_CTRL_REMAP
 * (0xA0510000) is set to 3 at the end: PSRAM at 0x00000000, SPI flash at
 * 0x10000000.  (Our earlier memprobe wrote 0 there, which maps nothing.)
 *
 * Loaded by usb_loader_fernly.bin at 0x70006000; output through BootROM
 * usb_uart_write/flush; ends with a soft reset.
 *
 * License: MIT (the register sequences are hardware facts).
 */
#include <stdint.h>

#define BROM_USB_WRITE  0xFFF00B7Fu
#define BROM_USB_FLUSH  0xFFF01CB1u

/* ---- register addresses (from Fernly defines / ALTROM defines.h) -------- */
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

/* ---- output through BootROM USB ---------------------------------------- */
typedef int (*brom_write_t)(const char *data, int bytes, int timeout);
typedef void (*brom_flush_t)(void);

static void usb_write(const char *s, int n)
{
    ((brom_write_t)BROM_USB_WRITE)(s, n, 0);
    ((brom_flush_t)BROM_USB_FLUSH)();
}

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
    if (slen(s) > 0) {
        usb_write(s, slen(s));
    }
}

static void out_hex(uint32_t v)
{
    char buf[11];
    int i;

    buf[0] = '0';
    buf[1] = 'x';
    /* digits are computed arithmetically: no lookup table in memory */
    for (i = 0; i < 8; i++) {
        uint32_t nib = (v >> (28 - 4 * i)) & 0xFu;
        buf[2 + i] = (char)((nib < 10u) ? ('0' + nib) : ('a' + (nib - 10u)));
    }
    buf[10] = '\0';
    out_str(buf);
}

/* diagnostics: a second copy of the alphabet, printed as decimal byte values */
static const char dbg_digits[] = "0123456789abcdef";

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
static void w32(uint32_t addr, uint32_t value) { *(volatile uint32_t *)addr = value; }
static void w16(uint32_t addr, uint16_t value) { *(volatile uint16_t *)addr = value; }
static uint32_t r32(uint32_t addr) { return *(volatile uint32_t *)addr; }
static uint16_t r16(uint32_t addr) { return *(volatile uint16_t *)addr; }

/* for address 0: keep the constant opaque so GCC -Warray-bounds stays quiet */
static uint32_t r32_opaque(uint32_t addr)
{
    __asm__ volatile("" : "+r"(addr));
    return *(volatile uint32_t *)addr;
}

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

/* ---- PLL setup (Fernly set-plls.S): EIM 166 MHz, SPI 104 MHz ----------- */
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

/* ---- PSRAM bring-up (Fernly enable-psram.S + ALTROM init_hw.c) --------- */
static void enable_psram(void)
{
    w32(EMI_CTRL_CONB, 0x39320D61u);
    w32_masked(EMI_CTRL_CONF, 0x400u, 0x400u);
    w32(EMI_CTRL_GENA, 0x401u);

    /* Remap EMI to 0x10000000, SPI to 0x00000000 */
    w32(EMI_CTRL_REMAP, 2u);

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

    /* Now map EMI (PSRAM) to 0x00000000 and SPI to 0x10000000 */
    w32(EMI_CTRL_REMAP, 3u);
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

    /* Calibrate DQ in delay */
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

static int rw_test(uint32_t addr, uint32_t pattern)
{
    volatile uint32_t *p = (volatile uint32_t *)addr;
    uint32_t rb;

    out_str("  @");
    out_hex(addr);
    out_str(": write ");
    out_hex(pattern);
    *p = pattern;
    __asm__ volatile("" ::: "memory");
    rb = *p;
    out_str(" -> read ");
    out_hex(rb);
    if (rb == pattern) {
        out_str("  PASS\r\n");
        return 1;
    }
    out_str("  FAIL\r\n");
    return 0;
}

void stage2_main(void)
{
    volatile uint32_t spin;
    int pass = 0, fail = 0;
    uint32_t f0, f1, f2, f3;

    out_str("\r\n[psram] MT6261 PSRAM bring-up test\r\n");
    {
        int di;
        out_str("[psram] alphabet literal: 0123456789abcdef\r\n");
        out_str("[psram] dbg_digits bytes (dec):");
        for (di = 0; di < 17; di++) {
            out_str(" ");
            out_dec((uint32_t)(uint8_t)dbg_digits[di]);
        }
        out_str("\r\n");
    }
    out_str("[psram] remap before = ");
    out_hex(r32(EMI_CTRL_REMAP));
    out_str("\r\n");

    out_str("[psram] set_plls() ...\r\n");
    set_plls();
    out_str("[psram] PLLs set; remap now = ");
    out_hex(r32(EMI_CTRL_REMAP));
    out_str("\r\n");

    out_str("[psram] enable_psram() ...\r\n");
    enable_psram();
    out_str("[psram] PSRAM init done; remap = ");
    out_hex(r32(EMI_CTRL_REMAP));
    out_str("\r\n");

    /* after remap=3, SPI flash should be visible at 0x10000000: "SF_BOOT" */
    f0 = *(volatile uint32_t *)0x10000000u;
    f1 = *(volatile uint32_t *)0x10000004u;
    f2 = *(volatile uint32_t *)0x10000008u;
    f3 = *(volatile uint32_t *)0x1000000Cu;
    out_str("[psram] flash@0x10000000: ");
    out_hex(f0); out_str(" "); out_hex(f1); out_str(" "); out_hex(f2); out_str(" "); out_hex(f3);
    out_str(((f0 == 0x425F4653u) && (f1 == 0x00544F4Fu)) ? "  (SF_BOOT header - OK)\r\n" : "  (unexpected)\r\n");

    out_str("[psram] reading PSRAM @0: ");
    out_hex(r32_opaque(0x00000000u)); out_str(" ");
    out_hex(r32_opaque(0x00000004u)); out_str(" ");
    out_hex(r32_opaque(0x00000008u)); out_str(" ");
    out_hex(r32_opaque(0x0000000Cu)); out_str("\r\n");

    out_str("[psram] write/read tests:\r\n");
    if (rw_test(0x00100000u, 0x11112222u)) pass++; else fail++;
    if (rw_test(0x00200000u, 0x33334444u)) pass++; else fail++;
    if (rw_test(0x00300000u, 0x55556666u)) pass++; else fail++;
    if (rw_test(0x003FF000u, 0x77778888u)) pass++; else fail++;
    /* independence: earlier pattern must survive later writes */
    if (*(volatile uint32_t *)0x00100000u == 0x11112222u) {
        out_str("  @0x00100000 still 0x11112222  PASS\r\n");
        pass++;
    } else {
        out_str("  @0x00100000 changed  FAIL\r\n");
        fail++;
    }
    /* top of the 4 MiB: byte/word write at the last word */
    {
        volatile uint8_t *top = (volatile uint8_t *)0x003FFFFCu;
        top[0] = 0xDE; top[1] = 0xAD; top[2] = 0xBE; top[3] = 0xEF;
        __asm__ volatile("" ::: "memory");
        out_str("  @0x003ffffc: write deadbeef -> read ");
        out_hex(*(volatile uint32_t *)0x003FFFFCu);
        if (*(volatile uint32_t *)0x003FFFFCu == 0xEFBEADDEu) {
            out_str("  PASS\r\n");
            pass++;
        } else {
            out_str("  FAIL\r\n");
            fail++;
        }
    }

    out_str("[psram] RESULT: pass=");
    out_dec((uint32_t)pass);
    out_str(" fail=");
    out_dec((uint32_t)fail);
    out_str(((fail == 0) && (pass == 6)) ? "  => PSRAM 4 MiB WORKS\r\n" : "  => PSRAM problem\r\n");

    out_str("[psram] resetting in ~2 s...\r\n");
    for (spin = 0; spin < 0x08000000u; spin++) {
    }
    *(volatile uint32_t *)0xA003001Cu = 0x1209u;
    for (;;) {
    }
}
