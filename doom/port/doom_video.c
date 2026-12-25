/*
 * doom_video.c - Doom 320x200 palette screen -> 240x320 RGB565 LCD.
 *
 * The fpdoom-patched engine calls:
 *   app_pal_update(palette, framebuf, gamma)  on I_SetPalette()
 *   app_scr_update(screens[0], framebuf)      on I_FinishUpdate()
 *   sys_start()                               once from I_InitGraphics()
 *
 * palette is 256 RGB888 triples.  src is 320x200 palette indices, row
 * major (320 bytes per row).  dest is the loader framebuffer: 240x320
 * RGB565, row major, top-left origin.
 *
 * Orientation is compile-time configurable (see docs/doom.md):
 *   DOOM_ROTATE=1 (default)  90 degrees: source columns run down the
 *       display (1:1, 320 source px -> 320 screen rows) and source rows
 *       are scaled 200 -> 240 across (nearest neighbour, 6/5).
 *   DOOM_ROTATE=0            no rotation: 320 -> 240 across, 200 -> 320
 *       down.
 *   DOOM_FLIP_X / DOOM_FLIP_Y  1 mirrors along the display's horizontal /
 *       vertical axis (use after looking at the phone).
 *
 * License: MIT (doom/port).
 */
#include <stdio.h>
#include <string.h>

#include "doom_port.h"
#include "syscode.h"

#ifndef DOOM_ROTATE
#define DOOM_ROTATE 1
#endif
#ifndef DOOM_FLIP_X
#define DOOM_FLIP_X 0
#endif
#ifndef DOOM_FLIP_Y
#define DOOM_FLIP_Y 0
#endif

#define SRC_W 320
#define SRC_H 200
#define DST_W 240
#define DST_H 320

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

#if DOOM_ROTATE
/*
 * Rotated 90 degrees: dest(dx, dy) reads src(sx = dy, sy = dx*200/240).
 * ymap[dx] = dx*5/6 is computed once; the per-frame loop has no divides
 * and no multiplies, just table lookups and the palette lookup.
 */
static uint8_t rot_ymap[DST_W];

static void build_ymap(void)
{
    unsigned acc = 0;
    int dx;

    for (dx = 0; dx < DST_W; dx++) {
        unsigned y = acc / DST_W;      /* 0..199, nearest-down */
        rot_ymap[dx] = (uint8_t)y;
        acc += SRC_H;
    }
}
#else
static uint8_t flat_xmap[DST_W];
static uint8_t flat_ymap[DST_H];

static void build_ymap(void)
{
    unsigned acc = 0;
    int i;

    for (i = 0; i < DST_W; i++) {
        flat_xmap[i] = (uint8_t)(acc / DST_W);
        acc += SRC_W;
    }
    acc = 0;
    for (i = 0; i < DST_H; i++) {
        unsigned y = acc / DST_H;
        flat_ymap[i] = (uint8_t)(y >= SRC_H ? SRC_H - 1 : y);
        acc += SRC_H;
    }
}
#endif

void app_scr_update(uint8_t *src, void *dest)
{
    static int maps_ready;
    static uint32_t conv_total, flush_total;
    static unsigned frames;
    uint32_t t0, t1;
    uint16_t *dst = (uint16_t *)dest;
    int dx, dy;

    if (!maps_ready) {
        build_ymap();
        maps_ready = 1;
    }
    if (src == 0 || dst == 0) {
        return;
    }

    t0 = sys_timer_ms();

#if DOOM_ROTATE
    for (dy = 0; dy < DST_H; dy++) {
        int sx = DOOM_FLIP_Y ? (DST_H - 1 - dy) : dy;  /* 0..319, 1:1 */
        const uint8_t *col = src + sx;
        uint16_t *row = dst + dy * DST_W;

        for (dx = 0; dx < DST_W; dx++) {
            int ix = DOOM_FLIP_X ? (DST_W - 1 - dx) : dx;
            int sy = rot_ymap[ix];                     /* 0..199 */
            row[dx] = pal565[col[sy * SRC_W]];
        }
    }
#else
    for (dy = 0; dy < DST_H; dy++) {
        int iy = DOOM_FLIP_Y ? (DST_H - 1 - dy) : dy;
        int sy = flat_ymap[iy];
        const uint8_t *srow = src + sy * SRC_W;
        uint16_t *drow = dst + dy * DST_W;

        for (dx = 0; dx < DST_W; dx++) {
            int ix = DOOM_FLIP_X ? (DST_W - 1 - dx) : dx;
            drow[dx] = pal565[srow[flat_xmap[ix]]];
        }
    }
#endif

    t1 = sys_timer_ms();
    if (x10i_api != 0 && x10i_api->lcd_flush != 0) {
        x10i_api->lcd_flush(x10i_api);
    }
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

/* Called once from I_InitGraphics(): start from a clean black panel. */
void sys_start(void)
{
    char line[48];

    snprintf(line, sizeof(line), "doom: sys_start rotate=%d flipx=%d flipy=%d\n",
             DOOM_ROTATE, DOOM_FLIP_X, DOOM_FLIP_Y);
    x10i_log(line);
    if (framebuf != 0) {
        memset(framebuf, 0, (size_t)DST_W * DST_H * 2u);
    }
    if (x10i_api != 0 && x10i_api->lcd_flush != 0) {
        x10i_api->lcd_flush(x10i_api);
    }
}

/* The ST7789V framebuffer is pushed synchronously in app_scr_update(). */
void sys_wait_refresh(void)
{
}

void sys_start_refresh(void)
{
}
