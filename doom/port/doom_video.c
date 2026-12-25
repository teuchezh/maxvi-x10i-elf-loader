/*
 * doom_video.c - Doom 320x200 palette screen -> loader fast LCD path.
 *
 * The engine keeps its native 320x200 palette-indexed screens.  Each frame
 * we build the 256-entry RGB565 palette and hand the frame to the loader's
 * lcd_show_indexed() (ABI v1.3), which runs from SRAM: it rotates/scales
 * 320x200 -> 240x320, converts via the palette and flushes the ST7789V.
 * Doing that loop in the loader (on-chip SRAM) is much faster than running
 * it from the PSRAM application window.
 *
 * License: MIT (doom/port).
 */
#include <stdio.h>
#include <string.h>

#include "doom_port.h"
#include "syscode.h"

#define SRC_W 320
#define SRC_H 200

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

void app_scr_update(uint8_t *src, void *dest)
{
    static uint32_t present_total;
    static unsigned frames;
    uint32_t t0;

    (void)dest;
    if (src == 0) {
        return;
    }

    t0 = sys_timer_ms();
    if (x10i_api != 0 && x10i_api->lcd_show_indexed != 0) {
        x10i_api->lcd_show_indexed(x10i_api, src, pal565, SRC_W, SRC_H);
    }
    if (frames < 10u) {
        present_total += sys_timer_ms() - t0;
        frames++;
        if (frames == 10u) {
            char line[96];

            snprintf(line, sizeof(line), "doom: 10 frames present=%u ms\n",
                     (unsigned)present_total);
            x10i_log(line);
        }
    }
}

/* Called once from I_InitGraphics(): clear the loader framebuffer. */
void sys_start(void)
{
    x10i_log("doom: sys_start (fast 320x200 -> 240x320 in SRAM)\n");
    if (framebuf != 0) {
        memset(framebuf, 0, (size_t)240 * 320 * 2);
    }
}

/* The ST7789V framebuffer is pushed synchronously in app_scr_update(). */
void sys_wait_refresh(void)
{
}

void sys_start_refresh(void)
{
}
