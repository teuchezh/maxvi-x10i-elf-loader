/*
 * display_test.c - stage2 test: real ST7789V display output on MAXVI X10i.
 *
 * Runs from on-chip SRAM at 0x70006800 (crt0_stage2.S + stage2.ld), uploaded
 * by tools/ram_boot.py:
 *
 *   python tools\build_display_test.py
 *   python tools\ram_boot.py COM16 --stub tools\stubs\usb_loader_hi.bin \
 *       --stage2 tools\stubs\display_test.bin
 *
 * Sequence:
 *   1. print a short banner over BootROM USB (usb_uart_write/flush),
 *   2. hw_set_plls() + hw_enable_psram() (PSRAM 4 MiB at 0x00000000,
 *      framebuffer at 0x003C0000),
 *   3. lcd_x10i_init(): MT6261 LCDIF bring-up + ST7789V init table from the
 *      X10i ROM + Display ON,
 *   4. lcd_x10i_backlight(0, 7),
 *   5. draw colour bars, a framed box, 8x8 text into the PSRAM framebuffer,
 *      flush it to the panel,
 *   6. print register read-backs and "DISPLAY TEST DONE",
 *   7. keep the picture for ~10 s, then soft reset (0xA003001C = 0x1209).
 *
 * Nothing is written to flash.  USB TX keeps working after PLL/PSRAM init
 * (proven by psram_test); only a few lines are printed.
 *
 * License: MIT.
 */
#include <stdint.h>
#include "hw_init.h"
#include "lcd_x10i.h"

#define BROM_USB_WRITE  0xFFF00B7Fu
#define BROM_USB_FLUSH  0xFFF01CB1u
#define WDT_TIMER       0xA003001Cu
#define WDT_RST_VAL     0x1209u

typedef int (*brom_write_t)(const char *data, int bytes, int timeout);
typedef void (*brom_flush_t)(void);

/* ---- output through BootROM USB ----------------------------------------- */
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
        buf[--i] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u && i > 0);
    out_str(&buf[i]);
}

/* ---- register read-back for the log ------------------------------------- */
static void dump_regs(const char *tag)
{
    out_str(tag);
    out_str(" PDN=");
    out_hex(hw_r16(0xA0010320u) & 0xFFFFu);
    out_str(" CLK_CONDH=");
    out_hex(hw_r32(0xA001011Cu));
    out_str(" CLK_SEL=");
    out_hex(hw_r32(0xA0020810u));
    out_str("\r\n          PIX_CON=");
    out_hex(hw_r16(0xA0450018u));
    out_str(" TIMING=");
    out_hex(hw_r32(0xA045001Cu));
    out_str(" SIF_CON=");
    out_hex(hw_r32(0xA0450028u));
    out_str(" RSTB=");
    out_hex(hw_r16(0xA0450010u));
    out_str("\r\n          WROICON=");
    out_hex(hw_r32(0xA0450080u));
    out_str(" ISINKS=");
    out_hex(hw_r16(0xA0700C00u));
    out_str(" ISINK0=");
    out_hex(hw_r16(0xA0700C10u));
    out_str(" ISINK1=");
    out_hex(hw_r16(0xA0700C20u));
    out_str("\r\n");
}

/* ---- test picture ------------------------------------------------------- */
static void draw_test_picture(void)
{
    const int bar_h = 80;

    /* Four 80-pixel bars: red, green, blue, white. */
    lcd_x10i_fill_rect(0, 0, LCD_X10I_W, bar_h, LCD_COL_RED);
    lcd_x10i_fill_rect(0, bar_h, LCD_X10I_W, bar_h, LCD_COL_GREEN);
    lcd_x10i_fill_rect(0, 2 * bar_h, LCD_X10I_W, bar_h, LCD_COL_BLUE);
    lcd_x10i_fill_rect(0, 3 * bar_h, LCD_X10I_W, bar_h, LCD_COL_WHITE);

    /* 2-pixel black frame around the whole screen. */
    lcd_x10i_fill_rect(0, 0, LCD_X10I_W, 2, LCD_COL_BLACK);
    lcd_x10i_fill_rect(0, LCD_X10I_H - 2, LCD_X10I_W, 2, LCD_COL_BLACK);
    lcd_x10i_fill_rect(0, 0, 2, LCD_X10I_H, LCD_COL_BLACK);
    lcd_x10i_fill_rect(LCD_X10I_W - 2, 0, 2, LCD_X10I_H, LCD_COL_BLACK);

    /* Centred black panel with yellow border: crosses the green/blue bars. */
    lcd_x10i_fill_rect(20, 100, 200, 120, LCD_COL_YELLOW);
    lcd_x10i_fill_rect(22, 102, 196, 116, LCD_COL_BLACK);

    /* Text: 8x8 font, LSB = leftmost pixel. */
    lcd_x10i_draw_text(40, 110, 2, "MAXVI X10i", LCD_COL_WHITE, LCD_COL_BLACK);
    lcd_x10i_draw_text(56, 138, 1, "ST7789V  240x320", LCD_COL_CYAN, LCD_COL_BLACK);
    lcd_x10i_draw_text(56, 154, 1, "PSRAM FB  RGB565", LCD_COL_CYAN, LCD_COL_BLACK);
    lcd_x10i_draw_text(56, 176, 1, "DISPLAY TEST OK", LCD_COL_YELLOW, LCD_COL_BLACK);
    lcd_x10i_draw_text(56, 192, 1, "RED GREEN BLUE", LCD_COL_GREEN, LCD_COL_BLACK);

    /* 24x24 yellow square in the white bar (bottom-right) as an orientation mark. */
    lcd_x10i_fill_rect(200, 280, 24, 24, LCD_COL_YELLOW);
    lcd_x10i_fill_rect(206, 286, 12, 12, LCD_COL_BLACK);
}

void stage2_main(void)
{
    volatile uint32_t spin;
    uint32_t i;
    uint32_t sum = 0;
    int fb_ok;
    volatile uint16_t *fb = lcd_x10i_fb();

    out_str("\r\n[display] MAXVI X10i ST7789V display test\r\n");
    out_str("[display] hw_set_plls() + hw_enable_psram() ...\r\n");
    hw_set_plls();
    hw_enable_psram();
    out_str("[display] remap=");
    out_hex(hw_r32(0xA0510000u));
    out_str("  flash[0x10000000]=");
    out_hex(hw_r32(0x10000000u));
    out_str("\r\n");

    /* Framebuffer PSRAM sanity check (first and last pixel). */
    fb[0] = 0xA55Au;
    fb[(uint32_t)LCD_X10I_W * (uint32_t)LCD_X10I_H - 1u] = 0x5AA5u;
    __asm__ volatile("" ::: "memory");
    fb_ok = (fb[0] == 0xA55Au) &&
            (fb[(uint32_t)LCD_X10I_W * (uint32_t)LCD_X10I_H - 1u] == 0x5AA5u);
    out_str("[display] fb @");
    out_hex(LCD_X10I_FB_ADDR);
    out_str(" size=");
    out_dec(LCD_X10I_FB_SIZE);
    out_str(fb_ok ? " bytes, PSRAM rw OK\r\n" : " bytes, PSRAM rw FAIL\r\n");

    dump_regs("[display] regs before:");

    out_str("[display] lcd_x10i_init() ...\r\n");
    lcd_x10i_init();

    out_str("[display] lcd_x10i_backlight: ISINK0 level 7 + ISINK1 level 7\r\n");
    lcd_x10i_backlight(0, 7);
    lcd_x10i_backlight(1, 7);

    dump_regs("[display] regs after: ");

    out_str("[display] drawing test picture ...\r\n");
    draw_test_picture();

    /* Checksum of the drawn framebuffer (for the log). */
    for (i = 0; i < (uint32_t)LCD_X10I_W * (uint32_t)LCD_X10I_H; i++) {
        sum += fb[i];
    }
    out_str("[display] fb sum=");
    out_hex(sum);
    out_str("\r\n[display] flushing 240x320 to panel ...\r\n");
    lcd_x10i_flush_all();

    out_str("[display] DISPLAY TEST DONE (image held ~10 s, then soft reset)\r\n");

    /* Hold the picture; busy-loop, no interrupts/timers involved. */
    for (i = 0; i < 8u; i++) {
        lcd_x10i_delay_ms(1000u);
    }

    out_str("[display] resetting ...\r\n");
    *(volatile uint32_t *)WDT_TIMER = WDT_RST_VAL;
    for (spin = 0; ; spin++) {
    }
}
