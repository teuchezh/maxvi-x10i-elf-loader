/*
 * keys.c - interactive MAXVI X10i keypad demo application (SDK example).
 *
 * Draws the name of every key pressed, a short history and the key code on
 * the real display.  Uses key_wait() and lcd_flush() so each press is shown
 * immediately.  LSOFT exits back to the loader menu.
 *
 * Build into build/phone/keys.elf (tools/build_demo_apps.py); copy to the SD
 * card root as KEYS.ELF.
 *
 * License: MIT.
 */
#include "maxvi_abi.h"

#define COL_BG     0x0000u
#define COL_BAR    0x001Fu
#define COL_WHITE  0xFFFFu
#define COL_GRAY   0x8410u
#define COL_GREEN  0x07E0u
#define COL_YELLOW 0xFFE0u

#define HIST_MAX   5

static char hist[HIST_MAX][6];
static int  hist_n;

static void s_copy(char *dst, const char *src, int max)
{
    int i = 0;

    while (i < max - 1 && src[i] != '\0') {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static const char *known_name(int32_t k)
{
    switch (k) {
    case MV_KEY_UP:    return "UP";
    case MV_KEY_DOWN:  return "DOWN";
    case MV_KEY_LEFT:  return "LEFT";
    case MV_KEY_RIGHT: return "RIGHT";
    case MV_KEY_OK:    return "OK";
    case MV_KEY_SOFT1: return "LSOFT";
    case MV_KEY_SOFT2: return "RSOFT";
    case MV_KEY_CALL:  return "CALL";
    case MV_KEY_END:   return "END";
    case MV_KEY_STAR:  return "STAR";
    case MV_KEY_HASH:  return "HASH";
    default:
        break;
    }
    if (k >= MV_KEY_0 && k <= MV_KEY_9) {
        static const char digits[] = "0123456789";
        static char dbuf[2];
        dbuf[0] = digits[k - MV_KEY_0];
        dbuf[1] = '\0';
        return dbuf;
    }
    return 0;
}

/* Unknown key: "Kxxx" (low 12 bits in hex). */
static const char *key_label(int32_t k)
{
    static char buf[6];
    const char *known = known_name(k);
    uint32_t v;
    int i;

    if (known != 0) {
        return known;
    }
    v = (uint32_t)k & 0xFFFu;
    buf[0] = 'K';
    buf[4] = '\0';
    for (i = 3; i >= 1; i--) {
        uint32_t d = v & 0xFu;
        buf[i] = (char)(d < 10u ? ('0' + d) : ('A' + (d - 10u)));
        v >>= 4;
    }
    return buf;
}

static char *put_dec(char *p, uint32_t v)
{
    char tmp[11];
    int n = 0;

    do {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u && n < 10);
    while (n > 0) {
        *p++ = tmp[--n];
    }
    return p;
}

static char *put_str(char *p, const char *s)
{
    while (*s != '\0') {
        *p++ = *s++;
    }
    return p;
}

static char *put_hex3(char *p, uint32_t v)
{
    int i;

    v &= 0xFFFu;
    for (i = 0; i < 3; i++) {
        uint32_t d = (v >> (8 - i * 4)) & 0xFu;
        *p++ = (char)(d < 10u ? ('0' + d) : ('A' + (d - 10u)));
    }
    return p;
}

static void debug_key(mv_api_t *api, const char *label)
{
    char line[24];
    char *p = line;

    p = put_str(p, "[keys] ");
    p = put_str(p, label);
    *p++ = '\r';
    *p++ = '\n';
    *p = '\0';
    api->debug_write(api, line, (uint32_t)(p - line));
}

static void remember(const char *label)
{
    int i;

    if (hist_n < HIST_MAX) {
        s_copy(hist[hist_n], label, 6);
        hist_n++;
        return;
    }
    for (i = 1; i < HIST_MAX; i++) {
        s_copy(hist[i - 1], hist[i], 6);
    }
    s_copy(hist[HIST_MAX - 1], label, 6);
}

static void draw(mv_api_t *api, int32_t last, uint32_t count)
{
    char line[31];
    char *p;
    char codebuf[16];
    int i;

    api->lcd_fill_rect(api, 0, 0, 240, 320, COL_BG);
    api->lcd_fill_rect(api, 0, 0, 240, 22, COL_BAR);
    api->lcd_draw_text(api, 6, 7, "X10i KEY TEST", COL_WHITE, COL_BAR);

    if (last == 0) {
        api->lcd_draw_text(api, 8, 60, "Press any key ...", COL_GRAY, COL_BG);
        api->lcd_draw_text(api, 8, 80, "LSOFT = exit", COL_GREEN, COL_BG);
    } else {
        const char *label = key_label(last);

        api->lcd_draw_text(api, 8, 46, "LAST KEY:", COL_GRAY, COL_BG);
        api->lcd_draw_text(api, 8, 64, label, COL_YELLOW, COL_BG);

        p = codebuf;
        p = put_str(p, "code: 0x");
        p = put_hex3(p, (uint32_t)last);
        *p = '\0';
        api->lcd_draw_text(api, 8, 94, codebuf, COL_WHITE, COL_BG);

        p = codebuf;
        p = put_str(p, "count: ");
        p = put_dec(p, count);
        *p = '\0';
        api->lcd_draw_text(api, 8, 112, codebuf, COL_WHITE, COL_BG);
    }

    api->lcd_draw_text(api, 8, 160, "HISTORY:", COL_GREEN, COL_BG);
    p = line;
    for (i = 0; i < hist_n; i++) {
        if (i > 0) {
            *p++ = ' ';
        }
        p = put_str(p, hist[i]);
    }
    *p = '\0';
    if (hist_n > 0) {
        api->lcd_draw_text(api, 8, 180, line, COL_WHITE, COL_BG);
    }

    api->lcd_fill_rect(api, 0, 296, 240, 24, COL_BAR);
    api->lcd_draw_text(api, 6, 304, "LSOFT = EXIT", COL_WHITE, COL_BAR);
    api->lcd_flush(api);
}

int32_t app_main(mv_app_ctx_t *ctx)
{
    mv_api_t *api = ctx->api;
    int32_t last = 0;
    uint32_t count = 0;

    draw(api, 0, 0);
    for (;;) {
        int32_t k = api->key_wait(api, -1);

        if (k == MV_KEY_NONE) {
            continue;
        }
        if (k == MV_KEY_SOFT1) {
            api->debug_write(api, "[keys] exit\r\n", 13u);
            return 0;
        }
        last = k;
        count++;
        debug_key(api, key_label(k));
        remember(key_label(k));
        draw(api, last, count);
    }
}
