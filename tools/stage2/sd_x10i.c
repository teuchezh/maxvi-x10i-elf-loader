/*
 * sd_x10i.c - read-only SD driver for the MAXVI X10i (MT6261D, MSDC0/SD1).
 *
 * Derived from our own tools/stubs_src/sdtest.c (proven on the phone on
 * 25.12.2026: CMD0/CMD8/ACMD41/CMD2/CMD3/CMD7/CMD16/CMD17 all OK on a
 * FAT32 card), with the diagnostic printing stripped out and the sector
 * bounce buffer moved from the stack to PSRAM (SD_BUF_BOUNCE).
 *
 * Only read-path commands are ever issued: CMD0, CMD8, CMD55, ACMD41 (CMD41
 * with the ACMD bit), CMD2, CMD3, CMD7, CMD16, CMD17.  There is no CMD24/25
 * or any other write command in this file.
 *
 * No PLL/PSRAM/GPIO setup besides the SD pins themselves: call hw_set_plls()
 * (and hw_enable_psram() when SD_BUF_BASE is in PSRAM) before sd_init().
 *
 * License: MIT.
 */
#include "sd_x10i.h"

#define GPIO_MODE_BASE  0xA0020C00u
#define REG_CLK_GATE    0xA0010324u   /* bit 3: MSDC clock gate (ALTROM) */
#define REG_VMC_CON0    0xA07001C0u   /* bit 0: card supply, bit 15: ready */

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

#define SCLK_SLOW 80u     /* identification clock (~300 kHz at the PLL clock) */
#define SCLK_FAST 1u      /* after CMD7 (2 gave ~107 KB/s, 1 = fastest divider) */
#define ACMD41_MAX 1000u

static int g_ccs;         /* CCS from ACMD41 OCR: 1 = SDHC/SDXC block addressing */
static int g_inited;
static int g_err;

/* ---- MMIO + timing (same busy-wait as sdtest.c / ALTROM) ---------------- */
static uint32_t r32(uint32_t addr) { return *(volatile uint32_t *)addr; }
static void w32(uint32_t addr, uint32_t value) { *(volatile uint32_t *)addr = value; }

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

/* GPIO_MODE nibble for one pin: 0xA0020C00 + (pin>>3)*0x10, shift (pin&7)*4 */
static void pin_mode(unsigned pin, unsigned mode)
{
    uint32_t addr = GPIO_MODE_BASE + ((uint32_t)pin >> 3) * 0x10u;
    unsigned s = (pin & 7u) * 4u;
    uint32_t keep = ~(0xFu << s);

    w32(addr, (r32(addr) & keep) | (((uint32_t)mode & 0xFu) << s));
}

/* ---- SD command / block read -------------------------------------------- */
/* returns 0 = CMDRDY, -1 = timeout/CRC error */
static int sd_cmd(uint32_t word, uint32_t arg)
{
    uint32_t t, i, st;

    (void)SD_CMDSTA;                   /* clear stale flags (read-to-clear) */
    (void)SD_DATSTA;
    for (t = 0; t < 5000u && (SD_SDCSTA & 0x1Fu) != 0u; t++) {
    }
    SD_ARG = arg;
    SD_CMD = word;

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

/* CMD17 single-block read: 0 = ok, <0 = SD_E_* code */
static int sd_read_block(uint32_t lba, uint8_t *dst)
{
    uint32_t t, st, i;
    volatile uint32_t *words = (volatile uint32_t *)SD_BUF_BOUNCE;

    SD_STA = SD_FIFOCLR;
    for (t = 0; t < 30000u && (SD_STA & SD_FIFOCLR) != 0u; t++) {
    }
    if (sd_cmd(CMDW(17, RSP_R1) | DT_SINGLE, g_ccs ? lba : (lba << 9)) != 0) {
        return SD_E_CMD17;
    }
    for (i = 0; i < 128u; i++) {
        t = 0;
        while (((SD_STA >> 4) & 0xFu) == 0u) {
            if (++t > 3000000u) {
                return SD_E_FIFO_TO;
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
                return SD_E_DAT_TO;
            }
            if ((st & SD_DATCRC) != 0u) {
                return SD_E_DAT_CRC;
            }
            if ((st & SD_BLKDONE) != 0u) {
                return SD_OK;
            }
        }
    }
    return SD_E_BLK_TO;
}

/* ---- public API ---------------------------------------------------------- */
int sd_init(void)
{
    uint32_t i, ocr = 0, p;
    int r, v2 = 0, ok = 0, f55 = 0, f41 = 0;

    g_inited = 0;
    g_ccs = 0;
    g_err = 0;

    /* 1. pins 31..36 (CLK, CMD, DAT0..3) -> mode 1 (MSDC0 alternate function) */
    for (p = 31u; p <= 36u; p++) {
        pin_mode(p, 1u);
    }

    /* 2. MSDC clock gate open, card supply on, wait for power-good */
    w32(REG_CLK_GATE, r32(REG_CLK_GATE) | (1u << 3));
    w32(REG_VMC_CON0, 0x443u);
    for (i = 0; i < 100u && (r32(REG_VMC_CON0) & 0x8000u) == 0u; i++) {
        wait_ms(1);
    }
    wait_ms(50);

    /* 3. controller reset + configuration, slow identification clock */
    SD_CFG = 0x2u;
    SD_CFG = 0x0u;
    SD_IOCON = 0x012800C3u;
    SD_IOCON1 = 0x00022222u;
    SD_SDCCFG = 0x50018200u;
    SD_CFG = 0x04000001u | (SCLK_SLOW << 8);
    wait_ms(20);

    /* 4. CMD0 twice (the first may be ignored while the card powers up) */
    (void)sd_cmd(CMDW(0, RSP_NONE), 0);
    wait_ms(5);
    r = sd_cmd(CMDW(0, RSP_NONE), 0);
    if (r != 0) {
        g_err = SD_E_CMD0;
        return SD_E_CMD0;
    }
    wait_ms(5);

    /* 5. CMD8: v2 cards answer 0x1AA; v1 cards ignore it (timeout is normal) */
    for (i = 0; i < 3u && v2 == 0; i++) {
        r = sd_cmd(CMDW(8, RSP_R1), 0x1AAu);
        if (r == 0 && (SD_RESP0 & 0xFFFu) == 0x1AAu) {
            v2 = 1;
        }
        wait_ms(2);
    }

    /* 6. ACMD41 until OCR bit 31 (ready).  Bit 30 of OCR = CCS. */
    for (i = 0; i < ACMD41_MAX; i++) {
        wait_ms(2);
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
                if ((ocr & 0x80000000u) != 0u) {
                    break;
                }
                continue;
            }
        }
        if (ok == 0 && (f55 + f41) >= 50) {
            break;                     /* no card / wrong pins / no power */
        }
    }
    if (ok == 0 || (ocr & 0x80000000u) == 0u) {
        g_err = SD_E_NOCARD;
        return SD_E_NOCARD;
    }
    g_ccs = (int)((ocr >> 30) & 1u);

    /* 7. CMD2 -> CID, CMD3 -> RCA */
    if (sd_cmd_retry(CMDW(2, RSP_R2), 0, 3) != 0) {
        g_err = SD_E_CMD2;
        return SD_E_CMD2;
    }
    if (sd_cmd_retry(CMDW(3, RSP_R6), 0, 3) != 0) {
        g_err = SD_E_CMD3;
        return SD_E_CMD3;
    }

    /* 8. CMD7 select card (R1b), wait until not busy */
    {
        uint32_t rca = (SD_RESP0 >> 16) & 0xFFFFu;

        if (sd_cmd_retry(CMDW(7, RSP_R1B), rca << 16, 3) != 0) {
            g_err = SD_E_CMD7;
            return SD_E_CMD7;
        }
        for (i = 0; i < 300000u && (SD_SDCSTA & SD_BUSY) != 0u; i++) {
        }
    }

    /* 9. SDSC needs an explicit 512-byte block length; SDHC/SDXC is fixed */
    if (!g_ccs) {
        if (sd_cmd(CMDW(16, RSP_R1), 512u) != 0) {
            g_err = SD_E_CMD16;
            return SD_E_CMD16;
        }
    }

    /* 10. faster clock for data transfers (still read-only) */
    SD_CFG = (SD_CFG & ~0xFF00u) | (SCLK_FAST << 8);

    g_inited = 1;
    return SD_OK;
}

int sd_read_sector(uint32_t lba, void *buf)
{
    int r;

    if (buf == 0) {
        g_err = SD_E_ARG;
        return SD_E_ARG;
    }
    if (!g_inited) {
        g_err = SD_E_NOTINIT;
        return SD_E_NOTINIT;
    }
    r = sd_read_block(lba, (uint8_t *)buf);
    if (r != SD_OK) {
        g_err = r;
    }
    return r;
}

int sd_is_sdhc(void)
{
    return g_ccs;
}

int sd_last_error(void)
{
    return g_err;
}
