/*
 * keydisp.c - stage2 test: show the pressed X10i key on the real LCD.
 *
 * Runs from SRAM at 0x70006800 (crt0_stage2.S + stage2.ld):
 *   python tools\build_keydisp.py
 *   python tools\ram_boot.py COM16 --stub tools\stubs\usb_loader_hi.bin \
 *       --stage2 tools\stubs\keydisp.bin --stage2-timeout 70
 *
 * 1. hw_set_plls() + hw_enable_psram(), lcd_x10i_init(), backlight max.
 * 2. Writes the ALTROM keypad mux values (0xA0020C10=0x11111100,
 *    0xA0020C20=0x11111111) - with them the keys were detected in keytest.
 * 3. Scans KP_MEM1..5 (0xA00D0004..0x14) every ~10 ms for 60 s.
 *    On press (bit goes 1 -> 0) the key name is shown big on screen, plus
 *    raw MEM registers, press count, and the previous few keys.
 * 4. Soft reset.
 *
 * Key map (confirmed 25.12.2026 with keytest, presses in order 0-9 * # arrows
 * OK soft-left soft-right; the last two keys were not pressed in that run):
 *   MEM1: bit0='0' bit3='2' bit9='5' bit12='8' bit15='*'
 *   MEM2: bit2='1' bit8='4' bit11='7' bit14=UP
 *   MEM3: bit1=RIGHT bit4=DOWN bit7=OK bit10=LEFT bit13='#'
 *   MEM4: bit0='3' bit6='6' bit9='9' bit12=LSOFT
 *   MEM5: bit5=RSOFT, bit2 = seen in an earlier run (name unknown)
 * Any other bit is displayed as "M<reg>.<bit>".
 *
 * License: MIT.
 */
#include <stdint.h>
#include "hw_init.h"
#include "lcd_x10i.h"

#define KP_BASE     0xA00D0000u
#define KP_STATUS   (*(volatile uint32_t *)(KP_BASE + 0x00u))
/* n = 1..5 -> MEM1..MEM5 at 0xA00D0004..0xA00D0014 (one-based: no +4 bias!) */
#define KP_MEM(n)   (*(volatile uint32_t *)(KP_BASE + 4u * (n)))

#define GPIO_MODE_0C10  (*(volatile uint32_t *)0xA0020C10u)
#define GPIO_MODE_0C20  (*(volatile uint32_t *)0xA0020C20u)
#define WDT_TIMER       (*(volatile uint32_t *)0xA003001Cu)

#define BROM_USB_WRITE  0xFFF00B7Fu
#define BROM_USB_FLUSH  0xFFF01CB1u
typedef int (*brom_write_t)(const char *data, int bytes, int timeout);
typedef void (*brom_flush_t)(void);

static int slen(const char *s) { int n = 0; while (s[n] != '\0') n++; return n; }
static void out_str(const char *s)
{
    int n = slen(s);
    if (n > 0) {
        ((brom_write_t)BROM_USB_WRITE)(s, n, 0);
        ((brom_flush_t)BROM_USB_FLUSH)();
    }
}

static char *put_str(char *p, const char *s)
{
    while (*s != '\0') {
        *p++ = *s++;
    }
    return p;
}

static char *put_hex4(char *p, uint32_t v)
{
    int i;
    for (i = 0; i < 4; i++) {
        uint32_t nib = (v >> (12 - 4 * i)) & 0xFu;
        *p++ = (char)((nib < 10u) ? ('0' + nib) : ('a' + (nib - 10u)));
    }
    return p;
}

static char *put_dec(char *p, uint32_t v)
{
    char tmp[11];
    int i = 0;
    do {
        uint32_t r = v;
        uint32_t q = 0;
        while (r >= 10u) { r -= 10u; q++; }   /* no __udivsi3 */
        tmp[i++] = (char)('0' + r);
        v = q;
    } while (v != 0u && i < 10);
    while (i > 0) {
        *p++ = tmp[--i];
    }
    return p;
}

typedef struct {
    uint8_t reg;      /* 1..5 = MEM1..MEM5 */
    uint8_t bit;      /* 0..15 */
    const char *name;
} keydef_t;

static const keydef_t g_keys[] = {
    { 1,  0, "0" }, { 2,  2, "1" }, { 1,  3, "2" }, { 4,  0, "3" }, { 2,  8, "4" },
    { 1,  9, "5" }, { 4,  6, "6" }, { 2, 11, "7" }, { 1, 12, "8" }, { 4,  9, "9" },
    { 1, 15, "*" }, { 3, 13, "#" },
    { 2, 14, "UP" }, { 3,  4, "DOWN" }, { 3, 10, "LEFT" }, { 3,  1, "RIGHT" },
    { 3,  7, "OK" }, { 4, 12, "LSOFT" }, { 5,  5, "RSOFT" }, { 5,  2, "GREEN" },
};
#define KEY_COUNT (sizeof(g_keys) / sizeof(g_keys[0]))

/* Extra keypad-block registers watched for changes (the red/end key was not
 * seen in MEM1..MEM5): 0xA00D0018, 1C, 20, 24, 28.  Any changed bit is shown
 * as "R18.<bit>", "R24.<bit>" ... together with old/new values in the log. */
static const uint32_t g_extra_addr[5] = {
    0xA00D0018u, 0xA00D001Cu, 0xA00D0020u, 0xA00D0024u, 0xA00D0028u
};
static const char *const g_extra_name[5] = { "R18", "R1C", "R20", "R24", "R28" };

static const char *name_for_extra(int idx, int bit)
{
    static char ebuf[10];
    char *p = ebuf;
    const char *s = g_extra_name[idx];
    while (*s != '\0') {
        *p++ = *s++;
    }
    *p++ = '.';
    if (bit >= 10) {
        *p++ = (char)('0' + bit / 10);
        *p++ = (char)('0' + bit % 10);
    } else {
        *p++ = (char)('0' + bit);
    }
    *p = '\0';
    return ebuf;
}

#define HISTORY 5
static char g_hist[HISTORY][8];
static int g_hist_n;

static void push_hist(const char *name)
{
    int i;
    int len = slen(name);
    if (len > 7) len = 7;
    for (i = HISTORY - 1; i > 0; i--) {
        int k;
        for (k = 0; k < 8; k++) g_hist[i][k] = g_hist[i - 1][k];
    }
    for (i = 0; i < len; i++) g_hist[0][i] = name[i];
    g_hist[0][len] = '\0';
    if (g_hist_n < HISTORY) g_hist_n++;
}

static const char *name_for(uint32_t reg, int bit)
{
    unsigned int i;
    static char tmp[8];
    for (i = 0; i < KEY_COUNT; i++) {
        if (g_keys[i].reg == reg && g_keys[i].bit == (uint8_t)bit) {
            return g_keys[i].name;
        }
    }
    /* "M<reg>.<bit>" */
    tmp[0] = 'M';
    tmp[1] = (char)('0' + reg);
    tmp[2] = '.';
    if (bit >= 10) {
        tmp[3] = '1';
        tmp[4] = (char)('0' + (bit - 10));
        tmp[5] = '\0';
    } else {
        tmp[3] = (char)('0' + bit);
        tmp[4] = '\0';
    }
    return tmp;
}

static void draw_screen(const char *last, int count, int remain, const uint32_t mem[5])
{
    char line[48];
    char *p;
    int i;

    lcd_x10i_clear(0x0000u);                           /* black */
    lcd_x10i_fill_rect(0, 0, 240, 22, 0x001Fu);        /* blue title bar */
    lcd_x10i_draw_text(6, 7, 1, "X10i KEY TEST", 0xFFFFu, 0x001Fu);

    if (last == 0) {
        lcd_x10i_draw_text(24, 70, 2, "PRESS A KEY", 0xFFFFu, 0x0000u);
    } else {
        lcd_x10i_draw_text(8, 44, 1, "LAST KEY:", 0x07E0u, 0x0000u);
        /* big: scale 4 (32 px per glyph), centred, yellow */
        {
            int n = slen(last);
            int x = (240 - n * 32) / 2;
            if (x < 4) x = 4;
            lcd_x10i_fill_rect(4, 62, 232, 48, 0x0000u);
            lcd_x10i_draw_text(x, 68, 4, last, 0xFFE0u, 0x0000u);
            lcd_x10i_draw_text(8, 124, 1, "raw:", 0x8410u, 0x0000u);
            {
                int j;
                for (j = 0; j < 5; j++) {
                    int bx = 8 + (j % 3) * 78;
                    int by = 136 + (j / 3) * 12;
                    p = line;
                    p = put_str(p, "M");
                    *p++ = (char)('1' + j);
                    *p++ = '=';
                    p = put_hex4(p, (~mem[j]) & 0xFFFFu);   /* raw register value */
                    *p = '\0';
                    lcd_x10i_draw_text(bx, by, 1, line, 0xFFFFu, 0x0000u);
                }
            }
        }
    }

    /* history */
    lcd_x10i_draw_text(8, 170, 1, "HISTORY:", 0x07E0u, 0x0000u);
    for (i = 0; i < g_hist_n; i++) {
        int x = 8 + i * 46;
        lcd_x10i_fill_rect(x - 2, 186, 42, 14, 0x0010u);
        lcd_x10i_draw_text(x, 189, 1, g_hist[i], 0xFFFFu, 0x0010u);
    }

    /* footer */
    lcd_x10i_fill_rect(0, 300, 240, 20, 0x001Fu);
    p = line;
    p = put_str(p, "COUNT ");
    p = put_dec(p, (uint32_t)count);
    p = put_str(p, "   ENDS IN ");
    p = put_dec(p, (uint32_t)(remain > 0 ? remain : 0));
    p = put_str(p, " s");
    *p = '\0';
    lcd_x10i_draw_text(6, 307, 1, line, 0xFFFFu, 0x001Fu);
    lcd_x10i_flush_all();
}

void stage2_main(void)
{
    uint32_t prev[5];
    uint32_t mem[5];
    uint32_t prev_extra[5];
    int count = 0;
    int sec, tick;
    const char *last = 0;
    static char last_copy[8];
    const int total_sec = 60;

    out_str("\r\n[keydisp] X10i on-screen key test (60 s)\r\n");
    hw_set_plls();
    hw_enable_psram();
    lcd_x10i_init();
    lcd_x10i_backlight(0, 7);
    lcd_x10i_backlight(1, 7);

    /* same mux values as keytest phase 2 (keys were detected with them) */
    GPIO_MODE_0C10 = 0x11111100u;
    GPIO_MODE_0C20 = 0x11111111u;

    for (sec = 0; sec < 5; sec++) {
        prev[sec] = ~KP_MEM(sec + 1);                         /* pressed = bit 0 */
        prev_extra[sec] = *(volatile uint32_t *)g_extra_addr[sec];
    }
    for (sec = 0; sec < 5; sec++) mem[sec] = prev[sec];
    draw_screen(0, 0, total_sec, (const uint32_t *)mem);      /* show raw idle state */

    for (sec = 0; sec < total_sec; sec++) {
        for (tick = 0; tick < 100; tick++) {      /* 100 x 10 ms = 1 s */
            int r, b;
            int changed = 0;
            for (r = 0; r < 5; r++) {
                mem[r] = ~KP_MEM(r + 1);          /* 1 = pressed */
            }
            for (r = 0; r < 5; r++) {
                uint32_t pressed_now = mem[r] & ~prev[r];
                if (pressed_now != 0u) {
                    changed = 1;
                    for (b = 0; b < 16; b++) {
                        if ((pressed_now & (1u << b)) != 0u) {
                            const char *nm = name_for((uint32_t)(r + 1), b);
                            int k;
                            for (k = 0; k < 8; k++) last_copy[k] = 0;
                            for (k = 0; k < 7 && nm[k] != '\0'; k++) last_copy[k] = nm[k];
                            last = last_copy;
                            count++;
                            push_hist(last_copy);
                            out_str("[keydisp] key: ");
                            out_str(last_copy);
                            out_str("\r\n");
                        }
                    }
                }
            }
            for (r = 0; r < 5; r++) prev[r] = mem[r];

            /* watch the extra keypad-block registers for any bit change */
            for (r = 0; r < 5; r++) {
                uint32_t cur = *(volatile uint32_t *)g_extra_addr[r];
                uint32_t diff = cur ^ prev_extra[r];
                if (diff != 0u) {
                    int b;
                    for (b = 0; b < 32; b++) {
                        if ((diff & (1u << b)) != 0u) {
                            const char *nm = name_for_extra(r, b);
                            int k;
                            for (k = 0; k < 8; k++) last_copy[k] = 0;
                            for (k = 0; k < 7 && nm[k] != '\0'; k++) last_copy[k] = nm[k];
                            last = last_copy;
                            count++;
                            push_hist(last_copy);
                            out_str("[keydisp] extra ");
                            out_str(last_copy);
                            out_str("\r\n");
                            changed = 1;
                        }
                    }
                    prev_extra[r] = cur;
                }
            }
            if (changed) {
                draw_screen(last, count, total_sec - sec, (const uint32_t *)mem);
            }
            lcd_x10i_delay_ms(10u);
        }
        /* refresh countdown once a second */
        draw_screen(last, count, total_sec - sec - 1, (const uint32_t *)mem);
    }

    lcd_x10i_clear(0x0000u);
    lcd_x10i_draw_text(40, 140, 2, "TEST DONE", 0xFFFFu, 0x0000u);
    lcd_x10i_flush_all();
    lcd_x10i_delay_ms(1500u);
    WDT_TIMER = 0x1209u;
    for (;;) {
    }
}
