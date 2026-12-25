/*
 * lcd_x10i.c - ST7789V 240x320 display driver for MAXVI X10i (MT6261D).
 *
 * Where the hardware facts come from (details in docs/reverse/display.md):
 *
 *   [X10i ROM]  firmware/x10i_v1.0/прошивка/ROM (VA 0x1000B000 + offset)
 *     LCD_REG init   @ 0x1001E6EC  LCDIF_BASE 0xA0450000, cmd 0xA0450F80,
 *                                  data 0xA0450F90, soft reset via START,
 *                                  INTEN/TECON/GMCCON = 0, WROICON = RGB565.
 *     LCD HW init    @ 0x100393EA  CLK_CONDH bits 6:4 = 0 (LCD clk = MPLL/4),
 *                                  SIF_CON: 4-wire (bit 3 = 0), SDI (bit 4) = 0,
 *                                  HW_CS (bit 24) = 1, 8-bit transfers;
 *                                  SIF0_TIMING = 0x00117711
 *                                  (CSS=1 CSH=1 RD_1ST=7 RD_2ND=7 WR_1ST=1 WR_2ND=1);
 *                                  0xA0020810 bits 10:8 = 3 (via 0x10024A7C(3)).
 *     Panel init     @ 0x1002A8C8  reset pulse 1/10/120 ms on LCDIF_RSTB
 *                                  (0xA0450010), 0x11 + 120 ms, the ST7789V
 *                                  table below, 0x29, 0x2A/0x2B full-screen
 *                                  window, 0x29, 50 ms.
 *     Sleep on/off   @ 0x1002E888 / 0x1002E7F8  cmds 0x11/0x29 and 0x28/0x10.
 *     ID read        @ 0x10021F78  reads 0xA0450F90 (serial data register).
 *
 *   [ALTROM / linux-mt6261] (same MT6261 LCDIF, proven on a Nokia 130 with an
 *     ST7789 panel): pins 45..48 -> mode 1, CNFG_PDN_CON0_CLR (0xA0010320) =
 *     PD_LCD|PD_SLCD = 0x81, SIF_PIX_CON (0xA0450018) setup, plain writes to
 *     SCMD0/SDAT0 need no polling, backlight via PMU ISINK registers.
 *
 * Delays are simple busy loops (no BootROM calls, no interrupts needed).
 * The driver assumes PLLs + PSRAM are already up (hw_init.h): hw_set_plls()
 * then hw_enable_psram(), so 0x003C0000 is PSRAM.
 *
 * License: MIT.
 */
#include <stdint.h>
#include "lcd_x10i.h"

/* ---- LCD controller (MT6261 LCDIF at 0xA0450000) ------------------------ */
#define LCDIF_BASE          0xA0450000u
#define LCDIF_STA           (LCDIF_BASE + 0x00u)   /* u16 status */
#define LCDIF_INTEN         (LCDIF_BASE + 0x04u)   /* u16 */
#define LCDIF_START         (LCDIF_BASE + 0x0Cu)   /* u16, bit0 = soft reset */
#define LCDIF_RSTB          (LCDIF_BASE + 0x10u)   /* u16, bit0 = panel reset */
#define LCDIF_SIF_PIX_CON   (LCDIF_BASE + 0x18u)   /* u16 */
#define LCDIF_SIF0_TIMING   (LCDIF_BASE + 0x1Cu)   /* u32 */
#define LCDIF_SIF_CON       (LCDIF_BASE + 0x28u)   /* u32 */
#define LCDIF_TECON         (LCDIF_BASE + 0x50u)   /* u32 */
#define LCDIF_GMCCON        (LCDIF_BASE + 0x54u)   /* u32 */
#define LCDIF_WROICON       (LCDIF_BASE + 0x80u)   /* u32 */
#define LCDIF_SCMD0         (LCDIF_BASE + 0x0F80u) /* u16, serial command */
#define LCDIF_SDAT0         (LCDIF_BASE + 0x0F90u) /* u16, serial data */
#define LCDIF_UNKNOWN_240   0xA0450240u            /* cleared by the ROM init */

/* SoC clock / power / GPIO / PMU registers */
#define CNFG_PDN_CON0_CLR   0xA0010320u  /* write 1 = power the block up */
#define PD_LCD              (1u << 0)
#define PD_SLCD             (1u << 7)
#define LCD_CLK_CONDH       0xA001011Cu  /* bits 6:4 = LCD clock mux, 0 = MPLL/4 */
#define CLK_LCD_SEL_REG     0xA0020810u  /* bits 10:8 = 3 (ROM 0x10024A7C) */
#define GPIO_MODE_BASE      0xA0020C00u  /* 8 pins/reg, 4 bits/pin, 0x10 stride */
#define PMU_BASE            0xA0700000u
#define ISINKS_CON0         (PMU_BASE + 0x0C00u) /* u16, bit0 = ISINK sink mode */
#define ISINK0_CON0         (PMU_BASE + 0x0C10u) /* u16, level<<4 | 0x9 */
#define ISINK1_CON0         (PMU_BASE + 0x0C20u) /* second sink in the ROM table */

/* SIF_CON (0xA0450028) bits */
#define SIF0_3WIRE          (1u << 3)
#define SIF0_SDI            (1u << 4)
#define SIF0_HW_CS          (1u << 24)

/* SIF0_TIMING (0xA045001C): CSS=1 CSH=1 RD_1ST=7 RD_2ND=7 WR_1ST=1 WR_2ND=1 */
#define SIF0_TIMING_X10I    0x00117711u

/* LCD pin group.  Default 45..49: CONFIRMED ON THE X10i on 2026-12-25.
 * 4-wire serial (ROM 0x100393EA clears 3WIRE) needs five signals: with only
 * 45..48 (ALTROM/Nokia 130 3-wire pinout) the panel stayed blank white, with
 * 44..48 still blank; adding pin 49 (45..49) made the display test picture
 * appear.  Override with -D LCD_X10I_PIN_LO=... -D LCD_X10I_PIN_HI=... */
#ifndef LCD_X10I_PIN_LO
#define LCD_X10I_PIN_LO 45u
#endif
#ifndef LCD_X10I_PIN_HI
#define LCD_X10I_PIN_HI 49u
#endif

/* ---- compile-time diagnostics (override with -D... if the screen is dark) */
#ifndef LCD_X10I_SIF_3WIRE
#define LCD_X10I_SIF_3WIRE  0   /* 0 = 4-wire (X10i ROM), 1 = 3-wire (ALTROM) */
#endif
#ifndef LCD_X10I_SKP_PIXCON
#define LCD_X10I_SKP_PIXCON 0   /* 1 = leave SIF_PIX_CON (0x18) untouched */
#endif
#ifndef LCD_X10I_SKIP_CLKSEL
#define LCD_X10I_SKIP_CLKSEL 0  /* 1 = do not write 0xA0020810 bits 10:8 = 3 */
#endif

/* 8x8 bitmap font, glyphs 0x20..0x7F, LSB = leftmost pixel (loader/src/mv_font8x8.c) */
extern const uint8_t mv_font8x8[96][8];

static inline void lcd_w16(uint32_t addr, uint16_t v) { *(volatile uint16_t *)addr = v; }
static inline void lcd_w32(uint32_t addr, uint32_t v) { *(volatile uint32_t *)addr = v; }
static inline uint16_t lcd_r16(uint32_t addr) { return *(volatile uint16_t *)addr; }
static inline uint32_t lcd_r32(uint32_t addr) { return *(volatile uint32_t *)addr; }

static inline uint16_t *lcd_fb(void)
{
    return (uint16_t *)LCD_X10I_FB_ADDR;
}

void lcd_x10i_delay_ms(uint32_t ms)
{
    while (ms-- != 0u) {
        volatile uint32_t n = LCD_X10I_MS_LOOPS;

        while (n-- != 0u) {
            __asm__ volatile("nop");
        }
    }
}

/* ---- low-level serial interface ------------------------------------------ */
static void lcd_cmd(uint8_t c)
{
    lcd_w16(LCDIF_SCMD0, (uint16_t)c);
}

static void lcd_dat(uint8_t d)
{
    lcd_w16(LCDIF_SDAT0, (uint16_t)d);
}

static void lcd_set_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    lcd_cmd(0x2Au);                 /* CASET */
    lcd_dat((uint8_t)(x0 >> 8));
    lcd_dat((uint8_t)(x0 & 0xFFu));
    lcd_dat((uint8_t)(x1 >> 8));
    lcd_dat((uint8_t)(x1 & 0xFFu));
    lcd_cmd(0x2Bu);                 /* RASET */
    lcd_dat((uint8_t)(y0 >> 8));
    lcd_dat((uint8_t)(y0 & 0xFFu));
    lcd_dat((uint8_t)(y1 >> 8));
    lcd_dat((uint8_t)(y1 & 0xFFu));
    lcd_cmd(0x2Cu);                 /* RAMWR */
}

/* ---- ST7789V init table from the X10i ROM @ 0x1002A8C8 ------------------- */
/* { cmd, n, data[n] ... } ; 0x00 terminates. */
static const uint8_t st7789v_x10i_init[] = {
    0xB2, 5, 0x0C, 0x0C, 0x00, 0x33, 0x33,                   /* PORCTRL */
    0xB0, 2, 0x00, 0xE0,                                     /* RAMCTRL */
    0x35, 1, 0x00,                                           /* TEON */
    0x36, 1, 0x00,                                           /* MADCTL */
    0x3A, 1, 0x05,                                           /* COLMOD: RGB565 */
    0xB7, 1, 0x65,                                           /* GCTRL */
    0xBB, 1, 0x1A,                                           /* VCOMS */
    0xC0, 1, 0x2C,                                           /* LCMCTRL */
    0xC2, 1, 0x01,                                           /* VDVVRHEN */
    0xC3, 1, 0x13,                                           /* VRHS */
    0xC6, 1, 0x0F,                                           /* FRCTRL2 */
    0xD0, 1, 0xA7,                                           /* PWCTRL1 */
    0xD0, 2, 0xA4, 0xA1,                                     /* PWCTRL1 (2nd) */
    0xD6, 1, 0xA1,
    0xE0, 14, 0xD0, 0x03, 0x0E, 0x13, 0x14, 0x2E, 0x36, 0x44, 0x47,
              0x0E, 0x17, 0x14, 0x18, 0x1B,                   /* PVGAMCTRL */
    0xE1, 14, 0xD0, 0x02, 0x09, 0x0A, 0x0B, 0x26, 0x36, 0x54, 0x48,
              0x38, 0x15, 0x16, 0x1B, 0x1E,                   /* NVGAMCTRL */
    0x29, 0,                                                 /* DISPON */
    0x2A, 4, 0x00, 0x00, 0x00, 0xEF,                         /* CASET 0..239 */
    0x2B, 4, 0x00, 0x00, 0x01, 0x3F,                         /* RASET 0..319 */
    0x29, 0,                                                 /* DISPON */
    0x00
};

static void lcd_pin_mode(unsigned int pin, unsigned int mode)
{
    uint32_t addr = GPIO_MODE_BASE + (pin >> 3) * 0x10u;
    unsigned int shift = (pin & 7u) * 4u;
    uint32_t v = lcd_r32(addr);

    v = (v & ~(0xFu << shift)) | ((uint32_t)mode << shift);
    lcd_w32(addr, v);
}

static void lcd_hw_init(void)
{
    unsigned int p;
    uint16_t pix;
    uint32_t con;

    /* 1. LCD pins 45..48 (reset, CS, clock, data) -> LCD interface mode.
     *    MT6261 pin table from ALTROM/linux-mt6261 (same SoC). */
    for (p = LCD_X10I_PIN_LO; p <= LCD_X10I_PIN_HI; p++) {
        lcd_pin_mode(p, 1u);
    }

#if !LCD_X10I_SKIP_CLKSEL
    /* 2. LCD clock mux: bits 10:8 of 0xA0020810 = 3 (X10i ROM 0x10024A7C(3)). */
    {
        uint32_t v = lcd_r32(CLK_LCD_SEL_REG);

        v = (v & ~(0x7u << 8)) | (3u << 8);
        lcd_w32(CLK_LCD_SEL_REG, v);
    }
#endif

    /* 3. Power up LCD + serial-LCD blocks (write-1-to-clear, not RMW!). */
    lcd_w16(CNFG_PDN_CON0_CLR, (uint16_t)(PD_LCD | PD_SLCD));

    /* 4. LCD clock = MPLL / 4 (bits 6:4 = 0). */
    {
        uint32_t v = lcd_r32(LCD_CLK_CONDH);

        v &= ~0x70u;
        lcd_w32(LCD_CLK_CONDH, v);
    }

    /* 5. LCDIF soft reset, interrupts off, timers/GE off, WROI off. */
    lcd_w16(LCDIF_START, 1u);
    lcd_w16(LCDIF_START, 0u);
    lcd_w16(LCDIF_INTEN, 0u);
    lcd_w32(LCDIF_TECON, 0u);
    lcd_w32(LCDIF_GMCCON, 0u);
    lcd_w32(LCDIF_UNKNOWN_240, 0u);
    lcd_w32(LCDIF_WROICON, 0u);

    /* 6. SIF pixel config: stock MT6261 ST7789 serial setup (ALTROM /
     *    linux-mt6261; the X10i ROM clears bits 6 and 7 as well). */
#if !LCD_X10I_SKP_PIXCON
    pix = lcd_r16(LCDIF_SIF_PIX_CON);
    pix |= 0x10u;
    pix &= (uint16_t)~0x07u;
    pix |= 0x02u;
    pix &= (uint16_t)~0xC0u;
    lcd_w16(LCDIF_SIF_PIX_CON, pix);
#else
    pix = 0;
#endif
    (void)pix;

    /* 7. Serial timing: X10i ROM 0x100393EA -> 0x00117711. */
    lcd_w32(LCDIF_SIF0_TIMING,
            (lcd_r32(LCDIF_SIF0_TIMING) & ~0x00FFFFFFu) | SIF0_TIMING_X10I);

    /* 8. Serial interface: 4-wire (D/C line), hardware CS, 8-bit transfers.
     *    X10i ROM 0x100393EA clears 3WIRE/SDI, sets HW_CS, clears size[2:0]. */
    con = lcd_r32(LCDIF_SIF_CON);
    con &= ~(SIF0_SDI | 0x07u);
#if LCD_X10I_SIF_3WIRE
    con |= SIF0_3WIRE;
#else
    con &= ~SIF0_3WIRE;
#endif
    con |= SIF0_HW_CS;
    lcd_w32(LCDIF_SIF_CON, con);
}

void lcd_x10i_init(void)
{
    const uint8_t *t = st7789v_x10i_init;

    lcd_hw_init();

    /* Panel hardware reset: high 1 ms, low 10 ms, high 120 ms (ROM 0x1002A8C8). */
    lcd_w16(LCDIF_RSTB, 1u);
    lcd_x10i_delay_ms(1u);
    lcd_w16(LCDIF_RSTB, 0u);
    lcd_x10i_delay_ms(10u);
    lcd_w16(LCDIF_RSTB, 1u);
    lcd_x10i_delay_ms(120u);

    /* Sleep out + 120 ms. */
    lcd_cmd(0x11u);
    lcd_x10i_delay_ms(120u);

    while (t[0] != 0u) {
        uint8_t cmd = t[0];
        uint8_t n = t[1];
        const uint8_t *d = &t[2];
        uint8_t i;

        lcd_cmd(cmd);
        for (i = 0; i < n; i++) {
            lcd_dat(d[i]);
        }
        t += 2u + (unsigned int)n;
    }

    /* The ROM finishes with 50 ms after the last Display ON. */
    lcd_x10i_delay_ms(50u);

    /* Framebuffer: leave PSRAM random content -> start black. */
    lcd_x10i_clear(LCD_COL_BLACK);
}

void lcd_x10i_backlight(int channel, int level)
{
    uint32_t reg = (channel == 1) ? ISINK1_CON0 : ISINK0_CON0;
    uint16_t cur = lcd_r16(reg);

    if (level < 0) {
        /* Off: clear the channel level/config bits. */
        lcd_w16(reg, (uint16_t)(cur & ~0x007Fu));
        if (channel != 1) {
            lcd_w16(ISINKS_CON0, (uint16_t)(lcd_r16(ISINKS_CON0) & ~0x0001u));
        }
        return;
    }
    if (level > 7) {
        level = 7;
    }
    /* ISINKS_CON0 bit0 = sink mode; ISINKx_CON0: level<<4 | enable(0x1) | bias(0x8). */
    if (channel != 1) {
        lcd_w16(ISINKS_CON0, (uint16_t)(lcd_r16(ISINKS_CON0) | 0x0001u));
    }
    lcd_w16(reg, (uint16_t)((cur & ~0x007Fu) | ((uint16_t)level << 4) | 0x0009u));
}

/* ---- framebuffer --------------------------------------------------------- */
void lcd_x10i_set_madctl(uint8_t madctl)
{
    lcd_cmd(0x36u);
    lcd_dat(madctl);
}

uint16_t *lcd_x10i_fb(void)
{
    return lcd_fb();
}

void lcd_x10i_clear(uint16_t color)
{
    volatile uint16_t *fb = lcd_fb();
    uint32_t i;

    for (i = 0; i < (uint32_t)LCD_X10I_W * (uint32_t)LCD_X10I_H; i++) {
        fb[i] = color;
    }
}

void lcd_x10i_pixel(int x, int y, uint16_t color)
{
    if ((unsigned int)x < (unsigned int)LCD_X10I_W &&
        (unsigned int)y < (unsigned int)LCD_X10I_H) {
        lcd_fb()[y * LCD_X10I_W + x] = color;
    }
}

void lcd_x10i_fill_rect(int x, int y, int w, int h, uint16_t color)
{
    int col, row;

    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > LCD_X10I_W) { w = LCD_X10I_W - x; }
    if (y + h > LCD_X10I_H) { h = LCD_X10I_H - y; }
    if (w <= 0 || h <= 0) {
        return;
    }
    for (row = 0; row < h; row++) {
        volatile uint16_t *p = &lcd_fb()[(y + row) * LCD_X10I_W + x];

        for (col = 0; col < w; col++) {
            p[col] = color;
        }
    }
}

void lcd_x10i_draw_char(int x, int y, int scale, char ch, uint16_t fg, uint16_t bg)
{
    unsigned int c = (unsigned char)ch;
    const uint8_t *glyph;
    int row, col, sy, sx;

    if (scale < 1) {
        scale = 1;
    }
    if (c < 0x20u || c > 0x7Fu) {
        c = (unsigned int)'?';
    }
    glyph = mv_font8x8[c - 0x20u];
    for (row = 0; row < 8; row++) {
        uint8_t bits = glyph[row];

        for (col = 0; col < 8; col++) {
            uint16_t color = ((bits >> col) & 1u) ? fg : bg;

            for (sy = 0; sy < scale; sy++) {
                for (sx = 0; sx < scale; sx++) {
                    lcd_x10i_pixel(x + col * scale + sx, y + row * scale + sy, color);
                }
            }
        }
    }
}

void lcd_x10i_draw_text(int x, int y, int scale, const char *s, uint16_t fg, uint16_t bg)
{
    int cx = x;

    if (scale < 1) {
        scale = 1;
    }
    while (*s != '\0') {
        lcd_x10i_draw_char(cx, y, scale, *s, fg, bg);
        cx += 8 * scale;
        s++;
    }
}

/* ---- flush: framebuffer -> panel GRAM ----------------------------------- */
void lcd_x10i_flush(int x, int y, int w, int h)
{
    int col, row;

    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > LCD_X10I_W) { w = LCD_X10I_W - x; }
    if (y + h > LCD_X10I_H) { h = LCD_X10I_H - y; }
    if (w <= 0 || h <= 0) {
        return;
    }

    lcd_set_window((uint16_t)x, (uint16_t)y,
                   (uint16_t)(x + w - 1), (uint16_t)(y + h - 1));

    for (row = 0; row < h; row++) {
        const volatile uint16_t *p = &lcd_fb()[(y + row) * LCD_X10I_W + x];

        for (col = 0; col < w; col++) {
            uint16_t c = p[col];

            /* RGB565, high byte first (as ALTROM / ST7789V RAMWR expects). */
            lcd_dat((uint8_t)(c >> 8));
            lcd_dat((uint8_t)(c & 0xFFu));
        }
    }
}

void lcd_x10i_flush_all(void)
{
    lcd_x10i_flush(0, 0, LCD_X10I_W, LCD_X10I_H);
}
