/*
 * sdtest.c - stage2 diagnostic: bring up the MT6261 SD controller (MSDC0/SD1
 * at 0xA0130000), print CMD0/CMD8/ACMD41/CMD2/CMD3 responses, read sector 0
 * and dump its first 64 bytes.  READ-ONLY: only CMD0, CMD8, CMD55, CMD41,
 * CMD2, CMD3, CMD7, CMD16, CMD17 are issued - nothing is ever written to
 * the card.
 *
 * Written from scratch for the X10i loader (MIT); the register layout and
 * the bring-up sequence are hardware facts cross-checked against the open
 * part of the X10i ROM (0xA0130000 literals at 0x1000F7B8/0x1000F800, the
 * IOCON/IOCON1 setup at 0x1000F77A, the PMU register 0xA07001C0) and against
 * ALTROM's sd.c (Nokia 130 Music, same MT6261): pins 31..36 -> mode 1,
 * MSDC clock gate bit 3 at 0xA0010324, card supply 0xA07001C0 = 0x443.
 *
 * Pinmux pins 31..36 are the SoC-level MSDC0 alternate function; they were
 * proven on a Nokia 130, not yet on the X10i - see docs/reverse/input-sd.md.
 * set_plls() is called at start for the clock/delay base (proven on the X10i
 * by psram_test), but PSRAM itself is NOT enabled: the sector buffer lives in
 * .bss and nothing at 0x00000000..0x003FFFFF is touched.
 *
 * Output through BootROM usb_uart_write (0xFFF00B7F) + flush (0xFFF01CB1).
 * Ends with a watchdog soft reset.
 *
 * License: MIT.
 */
#include <stdint.h>

#define BROM_USB_WRITE  0xFFF00B7Fu
#define BROM_USB_FLUSH  0xFFF01CB1u
#define WDT_TIMER       0xA003001Cu

#define GPIO_MODE_BASE  0xA0020C00u
#define REG_CLK_GATE    0xA0010324u   /* bit 3: MSDC clock gate (ALTROM) */
#define REG_VMC_CON0    0xA07001C0u   /* bit 0: card supply, bit 15: ready */

/* PLL registers - same sequence as tools/stubs_src/psram_test.c (proven on
 * the X10i).  Clocks only: PSRAM/EMI remap is NOT touched.  With the PLL on,
 * the SD host clock matches ALTROM's proven setup (fhost/(4*SCLKF)) and the
 * busy-wait delays below are in the documented ~1 ms range; the BootROM's
 * 26 MHz start-up clock would make every wait ~6x longer. */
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

#define SD_BASE         0xA0130000u
#define SD_CFG          (*(volatile uint32_t *)(SD_BASE + 0x00u))
#define SD_STA          (*(volatile uint32_t *)(SD_BASE + 0x04u))
#define SD_PS           (*(volatile uint32_t *)(SD_BASE + 0x0Cu))
#define SD_DAT          (*(volatile uint32_t *)(SD_BASE + 0x10u))
#define SD_IOCON        (*(volatile uint32_t *)(SD_BASE + 0x14u))
#define SD_IOCON1       (*(volatile uint32_t *)(SD_BASE + 0x18u))
#define SD_SDCCFG       (*(volatile uint32_t *)(SD_BASE + 0x20u))
#define SD_CMD          (*(volatile uint32_t *)(SD_BASE + 0x24u))
#define SD_ARG          (*(volatile uint32_t *)(SD_BASE + 0x28u))
#define SD_SDCSTA       (*(volatile uint32_t *)(SD_BASE + 0x2Cu))
#define SD_RESP0        (*(volatile uint32_t *)(SD_BASE + 0x30u))
#define SD_RESP1        (*(volatile uint32_t *)(SD_BASE + 0x34u))
#define SD_RESP2        (*(volatile uint32_t *)(SD_BASE + 0x38u))
#define SD_RESP3        (*(volatile uint32_t *)(SD_BASE + 0x3Cu))
#define SD_CMDSTA       (*(volatile uint32_t *)(SD_BASE + 0x40u)) /* read-to-clear */
#define SD_DATSTA       (*(volatile uint32_t *)(SD_BASE + 0x44u)) /* read-to-clear */

#define SD_FIFOCLR      (1u << 14)
#define SD_CMDRDY       (1u << 0)
#define SD_CMDTO        (1u << 1)
#define SD_RSPCRC       (1u << 2)
#define SD_BLKDONE      (1u << 0)
#define SD_DATTO        (1u << 1)
#define SD_DATCRC       0x3FCu
#define SD_BUSY         (1u << 0)

#define RSP_NONE 0u
#define RSP_R1   1u
#define RSP_R2   2u
#define RSP_R3   3u
#define RSP_R6   6u
#define RSP_R1B  7u
#define CMDW(i, r) ((uint32_t)(i) | ((uint32_t)(r) << 7))
#define DT_SINGLE (1u << 11)

#define SCLK_SLOW 80u
#define SCLK_FAST 4u
#define ACMD41_MAX 1000u

static uint8_t g_sector[512];
static uint8_t g_sector2[512];
static uint32_t g_cmdsta, g_sdcsta, g_msta, g_ps;
static int g_ccs;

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

static void out_ch(char c)
{
    ((brom_write_t)BROM_USB_WRITE)(&c, 1, 0);
    ((brom_flush_t)BROM_USB_FLUSH)();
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

static void out_hex8(uint32_t v)
{
    uint32_t nib = v & 0xFu;

    out_ch((char)((nib < 10u) ? ('0' + nib) : ('a' + (nib - 10u))));
}

static void out_hex16(uint32_t v)
{
    out_hex8(v >> 12);
    out_hex8(v >> 8);
    out_hex8(v >> 4);
    out_hex8(v);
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

static void out_sdec(int32_t v)
{
    if (v < 0) {
        out_ch('-');
        out_dec((uint32_t)(-v));
    } else {
        out_dec((uint32_t)v);
    }
}

/* ---- MMIO + timing ------------------------------------------------------ */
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

/* same busy-wait style as ALTROM's sleep(): 1 unit ~100 nop loops (~5 us
 * at the PLL clock) */
static void sleep_units(uint32_t n)
{
    volatile uint32_t i;

    while (n-- != 0u) {
        for (i = 0; i < 100u; i++) {
            __asm__ volatile("nop");
        }
    }
}

/* x*200 units ~= x ms at the PLL clock */
static void wait_ms(uint32_t ms)
{
    sleep_units(ms * 200u);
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

static void print_gpio_mode(const char *tag)
{
    int i;

    out_str(tag);
    for (i = 0; i < 7; i++) {
        out_str(" "); out_hex32(r32(GPIO_MODE_BASE + (uint32_t)i * 0x10u));
    }
    out_str("\r\n");
}

/* GPIO_MODE nibble for one pin: 0xA0020C00 + (pin>>3)*0x10, shift (pin&7)*4 */
static void pin_mode(unsigned pin, unsigned mode)
{
    uint32_t addr = GPIO_MODE_BASE + ((uint32_t)pin >> 3) * 0x10u;
    unsigned s = (pin & 7u) * 4u;
    uint32_t keep = ~(0xFu << s);

    w32(addr, (r32(addr) & keep) | (((uint32_t)mode & 0xFu) << s));
}

static void out_live(const char *tag)
{
    out_str(tag);
    out_str(" SDC_STA="); out_hex32(SD_SDCSTA);
    out_str(" MSDC_STA="); out_hex32(SD_STA);
    out_str(" MSDC_PS="); out_hex32(SD_PS);
    out_str("\r\n");
}

static void out_diag(const char *tag)
{
    out_str(tag);
    out_str(" lastCMDSTA="); out_hex32(g_cmdsta);
    out_str(" SDC_STA="); out_hex32(g_sdcsta);
    out_str(" MSDC_STA="); out_hex32(g_msta);
    out_str(" MSDC_PS="); out_hex32(g_ps);
    out_str("\r\n");
}

/* ---- SD command / block read ------------------------------------------- */
/* returns 0 = CMDRDY, -1 = timeout/CRC error (details in g_cmdsta) */
static int sd_cmd(uint32_t word, uint32_t arg)
{
    uint32_t t, i, st;

    (void)SD_CMDSTA;                   /* clear stale flags (read-to-clear) */
    (void)SD_DATSTA;
    for (t = 0; t < 5000u && (SD_SDCSTA & 0x1Fu) != 0u; t++) {
    }
    SD_ARG = arg;
    SD_CMD = word;

    st = 0;
    for (i = 0; i < 30000u; i++) {
        st = SD_CMDSTA;
        if (st != 0u) {
            if ((st & SD_CMDTO) != 0u) {
                break;
            }
            if ((st & SD_RSPCRC) != 0u) {
                break;
            }
            if ((st & SD_CMDRDY) != 0u) {
                return 0;
            }
        }
    }
    g_cmdsta = st;
    g_sdcsta = SD_SDCSTA;
    g_msta = SD_STA;
    g_ps = SD_PS;
    return -1;
}

static int sd_cmd_retry(uint32_t word, uint32_t arg, int tries)
{
    int r = -1;

    while (tries-- > 0) {
        wait_ms(2);
        r = sd_cmd(word, arg);
        if (r == 0) {
            break;
        }
    }
    return r;
}

/* CMD17 single block read; 0 = ok, <0 = error code */
static int sd_read_block(uint32_t lba, uint8_t *dst)
{
    uint32_t t, st, i;
    uint32_t words[128];

    SD_STA = SD_FIFOCLR;
    for (t = 0; t < 30000u && (SD_STA & SD_FIFOCLR) != 0u; t++) {
    }
    if (sd_cmd(CMDW(17, RSP_R1) | DT_SINGLE, g_ccs ? lba : (lba << 9)) != 0) {
        return -1;
    }
    for (i = 0; i < 128u; i++) {
        t = 0;
        while (((SD_STA >> 4) & 0xFu) == 0u) {
            if (++t > 3000000u) {
                return -2;
            }
        }
        words[i] = SD_DAT;
    }
    for (i = 0; i < 128u; i++) {
        uint32_t w = words[i];
        dst[4u * i + 0u] = (uint8_t)(w & 0xFFu);
        dst[4u * i + 1u] = (uint8_t)((w >> 8) & 0xFFu);
        dst[4u * i + 2u] = (uint8_t)((w >> 16) & 0xFFu);
        dst[4u * i + 3u] = (uint8_t)((w >> 24) & 0xFFu);
    }
    for (t = 0; t < 30000u; t++) {
        st = SD_DATSTA;
        if (st != 0u) {
            if ((st & SD_DATTO) != 0u) {
                return -3;
            }
            if ((st & SD_DATCRC) != 0u) {
                return -4;
            }
            if ((st & SD_BLKDONE) != 0u) {
                return 0;
            }
        }
    }
    return -5;
}

/* ---- little-endian helpers + sector dump -------------------------------- */
static uint32_t le16(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8); }
static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void dump_hex(const uint8_t *b, uint32_t n)
{
    uint32_t i;

    for (i = 0; i < n; i++) {
        if ((i & 15u) == 0u) {
            out_str("\r\n    "); out_hex16(i); out_str(":");
        }
        out_ch(' ');
        out_hex8(b[i] >> 4);
        out_hex8(b[i]);
    }
    out_str("\r\n");
}

static void out_label(const uint8_t *p, uint32_t n)
{
    uint32_t i;

    for (i = 0; i < n; i++) {
        uint8_t c = p[i];
        out_ch((c >= 32u && c < 127u) ? (char)c : '.');
    }
}

static int bpb_ok(const uint8_t *b)
{
    uint32_t bps = le16(b + 11);
    uint32_t spc = b[13];
    uint32_t rsv = le16(b + 14);
    uint32_t nf = b[16];

    if (bps != 512u || spc == 0u || (spc & (spc - 1u)) != 0u || rsv == 0u) {
        return 0;
    }
    if (nf != 1u && nf != 2u) {
        return 0;
    }
    if (le16(b + 22) == 0u && le32(b + 36) == 0u) {
        return 0;                      /* neither FAT16 nor FAT32 size */
    }
    return 1;
}

static void print_bpb(const uint8_t *b, const char *tag)
{
    uint32_t fatsz = le16(b + 22) ? le16(b + 22) : le32(b + 36);
    uint32_t tot = le16(b + 19) ? le16(b + 19) : le32(b + 32);

    out_str(tag);
    out_str(" bytes/sector="); out_dec(le16(b + 11));
    out_str(" sec/clus="); out_dec(b[13]);
    out_str(" reserved="); out_dec(le16(b + 14));
    out_str(" fats="); out_dec(b[16]);
    out_str(" total="); out_dec(tot);
    out_str(" fat_size="); out_dec(fatsz);
    out_str(" root_clus="); out_dec(le32(b + 44));
    out_str(le16(b + 22) ? " (FAT12/16-sized FAT)" : " (FAT32-sized FAT)");
    out_str("\r\n");
    out_str(tag); out_str(" label='"); out_label(b + 43, 11);
    out_str("' fs16='"); out_label(b + 54, 8);
    out_str("' fs32='"); out_label(b + 82, 8); out_str("'\r\n");
}

static void fail_reset(void)
{
    volatile uint32_t spin;

    out_str("[sdtest] done, resetting via 0xA003001C=0x1209 ...\r\n");
    for (spin = 0; spin < 0x04000000u; spin++) {
    }
    w32(WDT_TIMER, 0x1209u);
    for (;;) {
    }
}

/* ---- main --------------------------------------------------------------- */
void stage2_main(void)
{
    uint32_t i, ocr = 0, before;
    int r, v2 = 0, attempts = 0, ok = 0, f55 = 0, f41 = 0;
    int part_lba = -1;
    unsigned p;

    out_str("\r\n[sdtest] MAXVI X10i MSDC0 (SD1 @0xA0130000) read-only probe\r\n");
    out_str("[sdtest] set_plls() (clocks only, no PSRAM/EMI changes) ...\r\n");
    set_plls();
    out_str("[sdtest] PLLs set; no card writes; sector buffer in .bss\r\n");

    out_str("[sdtest] GPIO mode 0..0x60 before:\r\n");
    print_gpio_mode("[sdtest]  mode:");
    before = r32(REG_CLK_GATE);
    out_str("[sdtest] CLK_GATE(0xA0010324) before="); out_hex32(before);
    out_str(" VMC_CON0(0xA07001C0) before="); out_hex32(r32(REG_VMC_CON0));
    out_str("\r\n");

    /* 1. pins 31..36 (CLK, CMD, DAT0..3) -> mode 1 (MSDC0 alternate function) */
    for (p = 31u; p <= 36u; p++) {
        pin_mode(p, 1u);
    }
    out_str("[sdtest] set pins 31..36 to mode 1; GPIO mode after:\r\n");
    print_gpio_mode("[sdtest]  mode:");

    /* 2. MSDC clock gate open, card supply on */
    w32(REG_CLK_GATE, r32(REG_CLK_GATE) | (1u << 3));
    out_str("[sdtest] CLK_GATE after="); out_hex32(r32(REG_CLK_GATE));
    out_str("\r\n");
    w32(REG_VMC_CON0, 0x443u);
    for (i = 0; i < 100u && (r32(REG_VMC_CON0) & 0x8000u) == 0u; i++) {
        wait_ms(1);
    }
    out_str("[sdtest] VMC_CON0 after="); out_hex32(r32(REG_VMC_CON0));
    out_str(" (waited "); out_dec(i); out_str(" ms for bit15)\r\n");
    wait_ms(50);

    /* 3. controller reset + config */
    SD_CFG = 0x2u;
    SD_CFG = 0x0u;
    SD_IOCON = 0x012800C3u;
    SD_IOCON1 = 0x00022222u;
    SD_SDCCFG = 0x50018200u;
    SD_CFG = 0x04000001u | (SCLK_SLOW << 8);
    wait_ms(20);
    out_str("[sdtest] MSDC regs: CFG="); out_hex32(SD_CFG);
    out_str(" IOCON="); out_hex32(SD_IOCON);
    out_str(" IOCON1="); out_hex32(SD_IOCON1);
    out_str("\r\n[sdtest]            SDCCFG="); out_hex32(SD_SDCCFG);
    out_str("\r\n");
    out_live("[sdtest] idle:");

    /* 4. CMD0 twice */
    r = sd_cmd(CMDW(0, RSP_NONE), 0);
    wait_ms(5);
    r = sd_cmd(CMDW(0, RSP_NONE), 0);
    out_str("[sdtest] CMD0 -> "); out_str(r == 0 ? "OK" : "FAIL"); out_str("\r\n");
    if (r != 0) {
        out_diag("[sdtest] FAIL at CMD0:");
        fail_reset();
    }
    wait_ms(5);

    /* 5. CMD8 (v2 cards answer 0x1AA) */
    for (i = 0; i < 3u && v2 == 0; i++) {
        r = sd_cmd(CMDW(8, RSP_R1), 0x1AAu);
        out_str("[sdtest] CMD8 try "); out_dec(i + 1u);
        out_str(" -> "); out_str(r == 0 ? "OK" : "no-response");
        out_str(" RESP0="); out_hex32(SD_RESP0);
        out_str("\r\n");
        if (r == 0 && (SD_RESP0 & 0xFFFu) == 0x1AAu) {
            v2 = 1;
        }
        wait_ms(2);
    }
    out_str("[sdtest] card is "); out_str(v2 ? "v2 (CMD8 answered)" : "v1 / silent (CMD8 ignored)");
    out_str("\r\n");

    /* 6. ACMD41 until OCR bit 31 (ready) */
    for (i = 0; i < ACMD41_MAX; i++) {
        wait_ms(2);
        attempts++;
        if (sd_cmd(CMDW(55, RSP_R1), 0) != 0) {
            f55++;
        } else {
            wait_ms(2);
            r = sd_cmd(CMDW(41, RSP_R3), v2 ? 0x40FF8000u : 0x00FF8000u);
            if (r != 0) {
                f41++;
            } else {
                ok++;
                ocr = SD_RESP0;
                if (i < 2u || (i % 100u) == 0u) {
                    out_str("[sdtest] ACMD41 attempt "); out_dec(i + 1u);
                    out_str(" OCR="); out_hex32(ocr);
                    out_str("\r\n");
                }
                if ((ocr & 0x80000000u) != 0u) {
                    break;
                }
                continue;
            }
        }
        if (ok == 0 && (f55 + f41) >= 50) {
            break;
        }
    }
    out_str("[sdtest] ACMD41: attempts="); out_dec(attempts);
    out_str(" ok="); out_dec((uint32_t)ok);
    out_str(" cmd55_fail="); out_dec((uint32_t)f55);
    out_str(" cmd41_fail="); out_dec((uint32_t)f41);
    out_str(" OCR="); out_hex32(ocr);
    out_str("\r\n");
    if (ok == 0 || (ocr & 0x80000000u) == 0u) {
        out_diag("[sdtest] FAIL at ACMD41 (no card / wrong pins / no power):");
        out_str("[sdtest] hint: MSDC_PS bits 0..7 are the CMD/DAT line levels; SD_DRV_LOCK in stock ROM means the card was not in use\r\n");
        fail_reset();
    }
    g_ccs = (int)((ocr >> 30) & 1u);
    out_str("[sdtest] card ready: CCS="); out_dec((uint32_t)g_ccs);
    out_str(g_ccs ? " (SDHC/SDXC, sector addressing)" : " (SDSC, byte addressing)");
    out_str("\r\n");

    /* 7. CMD2 -> CID */
    r = sd_cmd_retry(CMDW(2, RSP_R2), 0, 3);
    out_str("[sdtest] CMD2 -> "); out_str(r == 0 ? "OK" : "FAIL"); out_str("\r\n");
    if (r != 0) {
        out_diag("[sdtest] FAIL at CMD2:");
        fail_reset();
    }
    out_str("[sdtest] CID (RESP3..0)="); out_hex32(SD_RESP3);
    out_str(" "); out_hex32(SD_RESP2);
    out_str(" "); out_hex32(SD_RESP1);
    out_str(" "); out_hex32(SD_RESP0);
    out_str("\r\n");

    /* 8. CMD3 -> RCA */
    r = sd_cmd_retry(CMDW(3, RSP_R6), 0, 3);
    out_str("[sdtest] CMD3 -> "); out_str(r == 0 ? "OK" : "FAIL"); out_str("\r\n");
    if (r != 0) {
        out_diag("[sdtest] FAIL at CMD3:");
        fail_reset();
    }
    {
        uint32_t rca = (SD_RESP0 >> 16) & 0xFFFFu;

        out_str("[sdtest] RESP0="); out_hex32(SD_RESP0);
        out_str(" RCA=0x"); out_hex16(rca); out_str("\r\n");

        /* 9. CMD7 select card, wait not busy */
        r = sd_cmd_retry(CMDW(7, RSP_R1B), rca << 16, 3);
        out_str("[sdtest] CMD7 -> "); out_str(r == 0 ? "OK" : "FAIL"); out_str("\r\n");
        if (r != 0) {
            out_diag("[sdtest] FAIL at CMD7:");
            fail_reset();
        }
        for (i = 0; i < 300000u && (SD_SDCSTA & SD_BUSY) != 0u; i++) {
        }
    }

    /* 10. SDSC needs explicit 512-byte block length */
    if (!g_ccs) {
        r = sd_cmd(CMDW(16, RSP_R1), 512u);
        out_str("[sdtest] CMD16(512) -> "); out_str(r == 0 ? "OK" : "FAIL"); out_str("\r\n");
    }

    /* 11. switch to faster clock (still read-only) */
    SD_CFG = (SD_CFG & ~0xFF00u) | (SCLK_FAST << 8);
    out_str("[sdtest] CFG now="); out_hex32(SD_CFG); out_str("\r\n");

    /* 12. read sector 0 */
    out_str("[sdtest] reading sector 0 (CMD17) ...\r\n");
    r = sd_read_block(0, g_sector);
    out_str("[sdtest] CMD17 sector 0 -> "); out_sdec(r);
    out_str(r == 0 ? " (OK)\r\n" : " (error)\r\n");
    if (r != 0) {
        out_diag("[sdtest] read failed:");
        fail_reset();
    }
    out_str("[sdtest] sector 0, first 64 bytes:");
    dump_hex(g_sector, 64u);
    {
        const int sig_ok = (g_sector[510] == 0x55u && g_sector[511] == 0xAAu);

        out_str("[sdtest] sector 0 signature [510..511]=0x");
        out_hex16((uint32_t)g_sector[510]);
        out_hex16((uint32_t)g_sector[511]);
        out_str(sig_ok ? " (0x55AA OK)\r\n" : " (no 0x55AA: raw card?)\r\n");

        /* 13. interpret the boot sector: MBR partition table or bare FAT BPB */
        if (sig_ok && bpb_ok(g_sector)) {
            out_str("[sdtest] sector 0 is a bare FAT boot sector:\r\n");
            print_bpb(g_sector, "[sdtest]  BPB:");
        } else if (!sig_ok) {
            out_str("[sdtest] no boot signature: not an MBR/FAT boot sector\r\n");
        } else {
            for (i = 0; i < 4u; i++) {
                const uint8_t *e = g_sector + 446u + i * 16u;
                uint8_t type = e[4];

                if (type == 0u) {
                    continue;
                }
                out_str("[sdtest] MBR entry "); out_dec(i);
                out_str(": type=0x"); out_hex8(type >> 4); out_hex8(type);
                out_str(" lba="); out_dec(le32(e + 8));
                out_str(" sectors="); out_dec(le32(e + 12));
                out_str("\r\n");
                if ((type == 0x04u || type == 0x06u || type == 0x0Eu || type == 0x0Bu || type == 0x0Cu) && part_lba < 0) {
                    part_lba = (int)le32(e + 8);
                }
            }
            if (part_lba >= 0) {
                out_str("[sdtest] reading partition boot sector at lba "); out_dec((uint32_t)part_lba);
                out_str(" ...\r\n");
                r = sd_read_block((uint32_t)part_lba, g_sector2);
                if (r == 0 && g_sector2[510] == 0x55u && g_sector2[511] == 0xAAu && bpb_ok(g_sector2)) {
                    out_str("[sdtest] FAT volume found (MBR -> FAT16/32):\r\n");
                    print_bpb(g_sector2, "[sdtest]  BPB:");
                } else {
                    out_str("[sdtest] partition boot sector: read="); out_sdec(r);
                    out_str(" sig=0x"); out_hex16((uint32_t)g_sector2[510]); out_hex16((uint32_t)g_sector2[511]);
                    out_str(" bpb_ok="); out_dec((uint32_t)bpb_ok(g_sector2));
                    out_str("\r\n");
                }
            } else {
                out_str("[sdtest] no FAT partition entry and no BPB in sector 0 (exFAT? unpartitioned?)\r\n");
            }
        }
    }

    out_str("[sdtest] SD READ PATH OK\r\n");
    fail_reset();
}
