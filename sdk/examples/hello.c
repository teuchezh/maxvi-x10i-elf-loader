/*
 * hello.c - SDK example / loader integration test application.
 *
 * Uses every loader service once and records the results in app_results[],
 * which the host test harness reads back from emulated memory.  Built twice:
 *   hello_arm.elf   (-marm)   -> returns 42
 *   hello_thumb.elf (-mthumb) -> returns 43
 * so both ARM and Thumb entry points and interworking are exercised.
 */
#include "maxvi_abi.h"

static const char hello_text[] = "Hello X10i ELF!";
static const uint32_t data_pattern[4] = {
    0x11223344u, 0x55667788u, 0x99AABBCCu, 0xDDEEFF00u
};
static uint32_t bss_area[64];

/* Written by the app, inspected by the test harness after the run. */
volatile uint32_t app_results[26];

enum {
    R_MAGIC = 0, R_ABI_VERSION, R_STRUCT_SIZE, R_CTX_VERSION, R_IMAGE_BASE, R_IMAGE_SIZE,
    R_DATA_OK, R_BSS_NONZERO, R_HEAP_ALIGNED, R_HEAP_DISTINCT, R_HEAP_REUSE,
    R_FILE_OPEN, R_FILE_READ_OK, R_FILE_SEEK_OK, R_FILE_CLOSE, R_LCD_W, R_LCD_H,
    R_RECT_OK, R_KEY_POLL, R_KEY_WAIT, R_DELAY_MS, R_EXIT_CODE, R_LCD_FLUSH,
    R_LCD_FB, R_LCD_IDX = 25
};

static int data_ok(void)
{
    return data_pattern[0] == 0x11223344u && data_pattern[1] == 0x55667788u &&
           data_pattern[2] == 0x99AABBCCu && data_pattern[3] == 0xDDEEFF00u;
}

static uint32_t count_bss_nonzero(void)
{
    uint32_t i, n = 0;

    for (i = 0; i < 64u; i++) {
        if (bss_area[i] != 0u) {
            n++;
        }
    }
    return n;
}

static void test_heap_external(mv_api_t *api)
{
    uint8_t *p1 = (uint8_t *)api->mem_alloc(api, 100);
    uint8_t *p2 = (uint8_t *)api->mem_alloc(api, 200);
    uint8_t *p3 = (uint8_t *)api->mem_alloc(api, 50);
    uint8_t *p4, *p5;
    uint32_t i, aligned = 1, distinct = 1, intact = 1;

    if (p1 == 0 || p2 == 0 || p3 == 0) {
        app_results[R_HEAP_ALIGNED] = 0;
        return;
    }
    if (((uintptr_t)p1 & 7u) || ((uintptr_t)p2 & 7u) || ((uintptr_t)p3 & 7u)) {
        aligned = 0;
    }
    if (!(p1 + 100 <= p2 || p2 + 200 <= p1)) distinct = 0;
    if (!(p2 + 200 <= p3 || p3 + 50 <= p2)) distinct = 0;
    if (!(p1 + 100 <= p3 || p3 + 50 <= p1)) distinct = 0;
    for (i = 0; i < 100u; i++) p1[i] = 0xA5;
    api->mem_free(api, p2);
    p4 = (uint8_t *)api->mem_alloc(api, 150);       /* should reuse p2's hole */
    for (i = 0; i < 100u; i++) if (p1[i] != 0xA5) intact = 0;
    api->mem_free(api, p1);
    api->mem_free(api, p3);
    api->mem_free(api, p4);
    api->mem_free(api, p4);                         /* double free: must be ignored */
    p5 = (uint8_t *)api->mem_alloc(api, 400);       /* needs coalesced space */
    app_results[R_HEAP_ALIGNED] = aligned;
    app_results[R_HEAP_DISTINCT] = distinct && intact;
    app_results[R_HEAP_REUSE] = (p4 == p2) ? 1u : 0u;
    app_results[24] = (p5 != 0) ? 1u : 0u;
    api->mem_free(api, p5);
}

static void test_files(mv_api_t *api)
{
    char buf[16];
    int32_t fd, n, s, c;
    uint32_t ok = 0;

    fd = api->file_open(api, "/test.txt", MV_OPEN_READ);
    app_results[R_FILE_OPEN] = (uint32_t)fd;
    n = api->file_read(api, fd, buf, 8);
    if (n == 8 && buf[0] == 'H' && buf[1] == 'E' && buf[2] == 'L' && buf[3] == 'L' &&
        buf[4] == 'O' && buf[5] == '-' && buf[6] == 'F' && buf[7] == 'S') {
        ok = 1;
    }
    app_results[R_FILE_READ_OK] = ok;
    s = api->file_seek(api, fd, 2, MV_SEEK_SET);
    n = api->file_read(api, fd, buf, 3);
    app_results[R_FILE_SEEK_OK] = (s == 2 && n == 3 && buf[0] == 'L' && buf[1] == 'L' && buf[2] == 'O') ? 1u : 0u;
    c = api->file_close(api, fd);
    app_results[R_FILE_CLOSE] = (c == 0) ? 1u : 0u;
}

static void test_display(mv_api_t *api)
{
    int32_t w = api->lcd_width(api);
    int32_t h = api->lcd_height(api);

    app_results[R_LCD_W] = (uint32_t)w;
    app_results[R_LCD_H] = (uint32_t)h;
    api->lcd_fill_rect(api, 0, 0, w, h, 0x001Fu);          /* blue background */
    api->lcd_fill_rect(api, 10, 10, 4, 6, 0xF800u);        /* red patch        */
    api->lcd_draw_text(api, 8, 20, "HI", 0xFFFFu, 0x0000u);/* white on black   */
    api->lcd_fill_rect(api, -3, -3, 5, 5, 0x07E0u);        /* clipped top-left */
    app_results[R_RECT_OK] = (w == 240 && h == 320) ? 1u : 0u;
}

int32_t app_main(mv_app_ctx_t *ctx)
{
    mv_api_t *api = ctx->api;
    uint32_t t0, t1;

    app_results[R_MAGIC]        = (api->magic == MV_ABI_MAGIC) ? 1u : 0u;
    app_results[R_ABI_VERSION]  = (api->abi_version == MV_ABI_VERSION) ? 1u : 0u;
    app_results[R_STRUCT_SIZE]  = (api->struct_size == MV_API_SIZE) ? 1u : 0u;
    app_results[R_CTX_VERSION]  = (ctx->abi_version == MV_ABI_VERSION) ? 1u : 0u;
    app_results[R_IMAGE_BASE]   = ctx->image_base;
    app_results[R_IMAGE_SIZE]   = ctx->image_size;
    app_results[R_DATA_OK]      = data_ok() ? 1u : 0u;
    app_results[R_BSS_NONZERO]  = count_bss_nonzero();

    test_heap_external(api);
    test_files(api);
    test_display(api);
    app_results[R_LCD_FLUSH] = (api->lcd_flush != 0) ? 1u : 0u;
    api->lcd_flush(api);
    app_results[R_LCD_IDX] = (api->lcd_show_indexed != 0) ? 1u : 0u;
    app_results[R_LCD_FB] = (api->lcd_framebuffer != 0) ? 1u : 0u;
    if (api->lcd_framebuffer != 0) {
        uint16_t *fb = api->lcd_framebuffer(api);

        app_results[R_LCD_FB] = (fb != 0) ? 1u : 0u;
        if (fb != 0) {
            fb[200 * MV_LCD_WIDTH + 200] = 0x1234u;   /* direct write test */
        }
    }

    t0 = api->millis(api);
    app_results[R_KEY_WAIT] = (uint32_t)api->key_wait(api, 3);
    app_results[R_KEY_POLL] = (uint32_t)api->key_poll(api);
    api->delay_ms(api, 5u);
    t1 = api->millis(api);
    app_results[R_DELAY_MS] = t1 - t0;

    api->debug_write(api, hello_text, (uint32_t)(sizeof(hello_text) - 1u));

#ifdef APP_RETURN_CODE
    app_results[R_EXIT_CODE] = (uint32_t)APP_RETURN_CODE;
    return APP_RETURN_CODE;
#else
    app_results[R_EXIT_CODE] = 42u;
    return 42;
#endif
}
