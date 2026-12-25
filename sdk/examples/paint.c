/*
 * paint.c - interactive MAXVI X10i drawing demo application (SDK example).
 *
 * Arrows move the brush and leave a dot of the current colour, OK cycles the
 * colour (digits 1..7 pick one directly), LSOFT clears the canvas, RSOFT
 * exits back to the loader menu.  Every step is pushed to the real display
 * with lcd_flush().
 *
 * Build into build/phone/paint.elf (tools/build_demo_apps.py); copy to the SD
 * card root as PAINT.ELF.
 *
 * License: MIT.
 */
#include "maxvi_abi.h"

#define COL_BG      0x0000u
#define COL_BAR     0x001Fu
#define COL_WHITE   0xFFFFu
#define COL_GRAY    0x8410u

#define CANVAS_TOP  22
#define CANVAS_BOT  300

static const uint16_t palette[] = {
    0xFFFFu, /* white  */
    0xF800u, /* red    */
    0x07E0u, /* green  */
    0xFFE0u, /* yellow */
    0x07FFu, /* cyan   */
    0xF81Fu, /* magenta*/
    0xFD20u, /* orange */
};
#define PALETTE_N ((int)(sizeof(palette) / sizeof(palette[0])))

static int32_t px = 120;
static int32_t py = 160;
static int   ci = 0;

static void draw_header(mv_api_t *api, int colour_index)
{
    api->lcd_fill_rect(api, 0, 0, 240, CANVAS_TOP, COL_BAR);
    api->lcd_fill_rect(api, 4, 7, 8, 8, palette[colour_index]);
    api->lcd_draw_text(api, 18, 7, "X10i PAINT", COL_WHITE, COL_BAR);
}

static void draw_footer(mv_api_t *api)
{
    api->lcd_fill_rect(api, 0, CANVAS_BOT, 240, 320 - CANVAS_BOT, COL_BAR);
    api->lcd_draw_text(api, 4, 302, "OK=COLOR  LSOFT=CLR", COL_WHITE, COL_BAR);
    api->lcd_draw_text(api, 4, 311, "RSOFT=EXIT 1-7=CLR", COL_GRAY, COL_BAR);
}

static void draw_dot(mv_api_t *api)
{
    api->lcd_fill_rect(api, px - 2, py - 2, 5, 5, palette[ci]);
    api->lcd_flush(api);
}

static void clear_canvas(mv_api_t *api)
{
    api->lcd_fill_rect(api, 0, CANVAS_TOP, 240, CANVAS_BOT - CANVAS_TOP, COL_BG);
    draw_header(api, ci);
    draw_footer(api);
    draw_dot(api);
}

int32_t app_main(mv_app_ctx_t *ctx)
{
    mv_api_t *api = ctx->api;

    api->lcd_fill_rect(api, 0, 0, 240, 320, COL_BG);
    draw_header(api, ci);
    draw_footer(api);
    draw_dot(api);

    for (;;) {
        int32_t k = api->key_wait(api, -1);

        if (k == MV_KEY_NONE) {
            continue;
        }
        if (k == MV_KEY_SOFT2) {
            api->debug_write(api, "[paint] exit\r\n", 14u);
            return 0;
        }
        if (k == MV_KEY_SOFT1) {
            clear_canvas(api);
            continue;
        }
        if (k == MV_KEY_OK) {
            ci = (ci + 1) % PALETTE_N;
            draw_header(api, ci);
            draw_dot(api);
            continue;
        }
        if (k >= MV_KEY_1 && k <= MV_KEY_7) {
            ci = (int)(k - MV_KEY_1);
            draw_header(api, ci);
            draw_dot(api);
            continue;
        }
        if (k == MV_KEY_UP) {
            py -= 4;
        } else if (k == MV_KEY_DOWN) {
            py += 4;
        } else if (k == MV_KEY_LEFT) {
            px -= 4;
        } else if (k == MV_KEY_RIGHT) {
            px += 4;
        } else {
            continue;
        }
        if (px < 2) px = 2;
        if (px > 237) px = 237;
        if (py < CANVAS_TOP + 3) py = CANVAS_TOP + 3;
        if (py > CANVAS_BOT - 3) py = CANVAS_BOT - 3;
        draw_dot(api);
    }
}
