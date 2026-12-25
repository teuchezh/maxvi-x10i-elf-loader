/*
 * doom_video.c - native 320x240 Doom screen -> RGB565 -> ST7789V (rotated).
 *
 * The engine is told screenheight = 240 (doomdef.h supports up to 240 via the
 * fpdoom patch), so Doom itself renders a 320x240 palette-indexed frame.
 * We convert it sequentially to RGB565 in the loader framebuffer (same
 * 153600 bytes as the native 240x320 panel) and push it through the LCDIF
 * with ST7789V MADCTL rotation (the panel is 240x320 portrait, the image is
 * 320x240 landscape).  This avoids the slow per-pixel rotate/scale pass.
 *
 *   framebuffer: 0x003C0000, 320 pixels per row, 240 rows (153600 bytes)
 *   screens:     0x00010000, 4 pages of 320x240 palette indices
 *   zone:        0x00060000..0x001FFFFF
 *
 * License: MIT (doom/port).
 */
#include <stdio.h>
#include <string.h>

#include "doom_port.h"
#include "syscode.h"

#define SRC_W 320
#define SRC_H 240
#define NPIX  (SRC_W * SRC_H)

/* LCDIF serial interface registers (same as loader lcd_x10i.c). */
#define LCDIF_SCMD0 (*(volatile uint16_t *)0xA0450F80u)
#define LCDIF_SDAT0 (*(volatile uint16_t *)0xA0450F90u)

/* ST7789V MADCTL rotation for a 320x240 image on the 240x320 panel:
 * 0x60 = MX|MV (90 degrees), 0xA0 = MY|MV (270 degrees). */
#ifndef DOOM_MADCTL
#define DOOM_MADCTL 0x60u
#endif

/* Referenced by the fpdoom-patched i_video.c. */
uint16_t *framebuf;

static uint16_t pal565[256];

void app_pal_update(uint8_t *pal, void *dest, const uint8_t *gamma)
{
    int i;

    (void)dest;
    if (pal == 0) {
        return;
    }
    for (i = 0; i < 256; i++) {
        unsigned r = pal[i * 3 + 0];
        unsigned g = pal[i * 3 + 1];
        unsigned b = pal[i * 3 + 2];

        if (gamma != 0) {
            r = gamma[r];
            g = gamma[g];
            b = gamma[b];
        }
        pal565[i] = (uint16_t)(((r & 0xF8u) << 8) |
                               ((g & 0xFCu) << 3) |
                               (b >> 3));
    }
}

static void lcd_cmd(uint8_t c)
{
    LCDIF_SCMD0 = (uint16_t)c;
}

static void lcd_dat(uint8_t d)
{
    LCDIF_SDAT0 = (uint16_t)d;
}

/* Window 0..319 x 0..239 in the rotated (MADCTL) coordinate system. */
static void lcd_set_window(void)
{
    lcd_cmd(0x2Au);
    lcd_dat(0x01u);
    lcd_dat(0x3Fu);          /* 319 */
    lcd_dat(0x00u);
    lcd_dat(0x00u);
    lcd_cmd(0x2Bu);
    lcd_dat(0x00u);
    lcd_dat(0x00u);
    lcd_dat(0x00u);
    lcd_dat(0xEFu);          /* 239 */
    lcd_cmd(0x2Cu);
}

/* Restore the panel to its native 240x320 orientation (called on exit so
 * the loader menu is drawn correctly again). */
void x10i_lcd_shutdown(void)
{
    lcd_cmd(0x36u);
    lcd_dat(0x00u);
}

/* Push the 320x240 RGB565 framebuffer; same byte order as lcd_x10i.c. */
static void x10i_flush_fb(void)
{
    const uint16_t *p = framebuf;
    int i;

    lcd_set_window();
    for (i = 0; i < NPIX; i++) {
        uint16_t c = p[i];

        lcd_dat((uint8_t)(c >> 8));
        lcd_dat((uint8_t)(c & 0xFFu));
    }
}

/*
 * I_FinishUpdate -> app_scr_update: convert 320x240 palette indices to
 * RGB565.  Sequential reads and 32-bit writes to the framebuffer; the
 * palette table is only 512 bytes.
 */
void app_scr_update(uint8_t *src, void *dest)
{
    static uint32_t conv_total, flush_total;
    static unsigned frames;
    uint32_t t0, t1;
    uint32_t *d32 = (uint32_t *)dest;
    int i;

    if (src == 0 || dest == 0) {
        return;
    }

    t0 = sys_timer_ms();
    for (i = 0; i < NPIX / 2; i++) {
        uint32_t lo = pal565[src[i * 2]];
        uint32_t hi = pal565[src[i * 2 + 1]];

        d32[i] = lo | (hi << 16);
    }
    t1 = sys_timer_ms();
    x10i_flush_fb();

    if (frames < 10u) {
        conv_total += t1 - t0;
        flush_total += sys_timer_ms() - t1;
        frames++;
        if (frames == 10u) {
            char line[96];

            snprintf(line, sizeof(line), "doom: 10 frames conv=%u ms flush=%u ms\n",
                     (unsigned)conv_total, (unsigned)flush_total);
            x10i_log(line);
        }
    }
}

/* Called once from I_InitGraphics(): rotate the panel, clear to black. */
void sys_start(void)
{
    char line[64];

    lcd_cmd(0x36u);
    lcd_dat((uint8_t)DOOM_MADCTL);
    snprintf(line, sizeof(line), "doom: sys_start 320x240 madctl=0x%02x\n",
             (unsigned)DOOM_MADCTL);
    x10i_log(line);
    if (framebuf != 0) {
        memset(framebuf, 0, (size_t)NPIX * 2u);
    }
    x10i_flush_fb();
}

/* The ST7789V framebuffer is pushed synchronously in app_scr_update(). */
void sys_wait_refresh(void)
{
}

void sys_start_refresh(void)
{
}
