/*
 * lcd_x10i.h - ST7789V 240x320 display driver for MAXVI X10i (MT6261D).
 *
 * Software framebuffer in PSRAM (RGB565, 240*320*2 = 153600 bytes at
 * 0x003C0000..0x003E57FF) + flush to the panel through the MT6261 LCD
 * controller's serial interface (commands 0xA0450F80, data 0xA0450F90).
 *
 * Usage (after PLLs + PSRAM are up, see hw_init.h):
 *     hw_set_plls();
 *     hw_enable_psram();
 *     lcd_x10i_init();
 *     lcd_x10i_backlight(0, 7);
 *     lcd_x10i_clear(LCD_RGB565(0, 0, 0));
 *     lcd_x10i_fill_rect(10, 10, 100, 50, LCD_COL_RED);
 *     lcd_x10i_draw_text(10, 80, 1, "Hello", LCD_COL_WHITE, LCD_COL_BLACK);
 *     lcd_x10i_flush_all();
 *
 * Nothing is drawn on the panel until a flush call.  Pixel format: RGB565
 * (COLMOD 0x05), high byte first on the wire.  LCD_RGB565(r,g,b) takes 8-bit
 * components.  0xF800 is red, 0x07E0 green, 0x001F blue, 0xFFFF white.
 *
 * Dependencies: stdint.h only.  lcd_x10i_draw_text() needs the 8x8 font
 * symbol `mv_font8x8[96][8]` (link loader/src/mv_font8x8.c).
 *
 * Memory layout assumption (PSRAM mapped at 0x00000000 by hw_enable_psram):
 *   0x00000000..0x003BFFFF  application (loader window/heap/stack) - untouched
 *   0x003C0000..0x003E57FF  this driver's framebuffer (150 KiB)
 *   0x003E5800..0x003FFFFF  free (106 KiB)
 *
 * License: MIT.
 */
#ifndef LCD_X10I_DRIVER_H
#define LCD_X10I_DRIVER_H
#include <stdint.h>

#define LCD_X10I_W        240
#define LCD_X10I_H        320
#define LCD_X10I_BPP      2u

/* Framebuffer in PSRAM (see the memory plan above). */
#ifndef LCD_X10I_FB_ADDR
#define LCD_X10I_FB_ADDR  0x003C0000u
#endif
#define LCD_X10I_FB_SIZE  ((uint32_t)LCD_X10I_W * (uint32_t)LCD_X10I_H * LCD_X10I_BPP)

/* RGB565 helpers. */
#define LCD_RGB565(r, g, b) \
    ((uint16_t)((((r) & 0xF8u) << 8) | (((g) & 0xFCu) << 3) | ((b) >> 3)))

#define LCD_COL_BLACK     0x0000u
#define LCD_COL_WHITE     0xFFFFu
#define LCD_COL_RED       0xF800u
#define LCD_COL_GREEN     0x07E0u
#define LCD_COL_BLUE      0x001Fu
#define LCD_COL_YELLOW    0xFFE0u
#define LCD_COL_CYAN      0x07FFu
#define LCD_COL_MAGENTA   0xF81Fu
#define LCD_COL_ORANGE    0xFD20u

/*
 * Busy-wait milliseconds.  NOT calibrated to a crystal: one unit is at least
 * ~1 ms at 104-166 MHz (PLLs up).  Delays are only used for panel reset and
 * power-on timings, so "longer than needed" is harmless.
 * Override with -DLCD_X10I_MS_LOOPS=... at build time.
 */
#ifndef LCD_X10I_MS_LOOPS
#define LCD_X10I_MS_LOOPS 20000u
#endif

/* Panel reset + hardware bring-up + ST7789V init table + Display ON. */
void lcd_x10i_init(void);
void lcd_x10i_set_madctl(uint8_t madctl);

/*
 * Backlight through the PMU current sinks (ISINK).
 *   channel: 0 (ISINK0_CON0 @ 0xA0700C10, default) or 1 (0xA0700C20)
 *   level  : 0..7 current step (0 = lowest/4 mA, 7 = brightest); < 0 = off.
 * See docs/reverse/display.md: the register addresses are confirmed present
 * in the X10i ROM table; which sink drives the X10i backlight is a hypothesis.
 */
void lcd_x10i_backlight(int channel, int level);

/* Framebuffer access (PSRAM).  Index = y * 240 + x. */
uint16_t *lcd_x10i_fb(void);
void lcd_x10i_clear(uint16_t color);
void lcd_x10i_pixel(int x, int y, uint16_t color);
void lcd_x10i_fill_rect(int x, int y, int w, int h, uint16_t color);
void lcd_x10i_draw_char(int x, int y, int scale, char ch, uint16_t fg, uint16_t bg);
void lcd_x10i_draw_text(int x, int y, int scale, const char *s, uint16_t fg, uint16_t bg);

/* Send the rectangle (x,y,w,h) of the framebuffer to the panel (clipped). */
void lcd_x10i_flush(int x, int y, int w, int h);
void lcd_x10i_flush_all(void);

void lcd_x10i_delay_ms(uint32_t ms);

#endif /* LCD_X10I_DRIVER_H */
