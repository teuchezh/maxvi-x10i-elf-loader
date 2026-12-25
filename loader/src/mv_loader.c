/*
 * mv_loader.c - MAXVI X10i ELF Loader v0.1 runtime
 *
 * License: MIT (see LICENSE).
 * Freestanding C99: no libc, no dynamic allocation except the loader heap.
 */
#include "mv_loader.h"
#include "mv_heap.h"

/* ------------------------------------------------------------------ */
/* Assembly trampoline interface (mv_arch_arm.S)                      */
/* ------------------------------------------------------------------ */
typedef struct mv_arch_state {
    uint32_t regs[8];   /* r4..r11 */
    uint32_t sp;
    uint32_t lr;
} mv_arch_state_t;

int32_t mv_arch_enter(mv_arch_state_t *state, uint32_t entry,
                      void *arg0, uint32_t stack_top);
void    mv_arch_exit(mv_arch_state_t *state, int32_t code);

mv_arch_state_t *volatile g_mv_arch_state;

extern const uint8_t mv_font8x8[96][8];

void *mv_memcpy(void *dst, const void *src, size_t n);
void *mv_memset(void *dst, int c, size_t n);

/* ------------------------------------------------------------------ */
/* Loader state                                                       */
/* ------------------------------------------------------------------ */
static struct {
    mv_api_t             api;
    mv_app_ctx_t         ctx;
    mv_heap_t            heap;
    mv_arch_state_t      state;
    const mv_platform_t *plat;
    uint32_t             load_base;
    uint32_t             load_end;
    uint32_t             stack_base;
    uint32_t             stack_end;
    uint32_t             heap_base;
    uint32_t             heap_end;
    uint8_t              active;
} g_mv;

static int32_t err(int32_t code)
{
    return code;
}

/* ------------------------------------------------------------------ */
/* Display                                                            */
/* ------------------------------------------------------------------ */
static void blit_fill(int32_t x, int32_t y, int32_t w, int32_t h, uint16_t color)
{
    int32_t W, H;

    if (g_mv.plat == 0 || g_mv.plat->lcd_fill_rect == 0) {
        return;
    }
    if (w <= 0 || h <= 0) {
        return;
    }
    W = g_mv.plat->lcd_width != 0 ? g_mv.plat->lcd_width(g_mv.plat->user) : 0;
    H = g_mv.plat->lcd_height != 0 ? g_mv.plat->lcd_height(g_mv.plat->user) : 0;
    if (W <= 0 || H <= 0) {
        return;
    }
    /* Clip against [0,W) x [0,H) without signed overflow. */
    if (x >= W || y >= H) {
        return;
    }
    if (x < 0) {
        if (x <= -w) {
            return;
        }
        w += x;
        x = 0;
    }
    if (y < 0) {
        if (y <= -h) {
            return;
        }
        h += y;
        y = 0;
    }
    if (w > W - x) {
        w = W - x;
    }
    if (h > H - y) {
        h = H - y;
    }
    if (w <= 0 || h <= 0) {
        return;
    }
    g_mv.plat->lcd_fill_rect(g_mv.plat->user, x, y, w, h, color);
}

static void blit_text(int32_t x, int32_t y, const char *text,
                      uint16_t fg, uint16_t bg)
{
    int32_t start_x = x;

    if (text == 0) {
        return;
    }
    while (*text != '\0') {
        unsigned char c = (unsigned char)*text++;
        const uint8_t *glyph;
        int32_t row, col;

        if (c == '\n') {
            x = start_x;
            y += 8;
            continue;
        }
        if (c == '\r') {
            continue;
        }
        if (c < 0x20u || c > 0x7Fu) {
            c = '?';
        }
        glyph = mv_font8x8[c - 0x20u];
        blit_fill(x, y, 8, 8, bg);
        for (row = 0; row < 8; row++) {
            uint8_t bits = glyph[row];
            for (col = 0; col < 8; col++) {
                if ((bits & (uint8_t)(1u << col)) != 0u) {
                    blit_fill(x + col, y + row, 1, 1, fg);
                }
            }
        }
        x += 8;
    }
}

/* ------------------------------------------------------------------ */
/* API shims                                                          */
/* ------------------------------------------------------------------ */
static void *api_mem_alloc(mv_api_t *api, uint32_t bytes)
{
    (void)api;
    if (!g_mv.active) {
        return 0;
    }
    return mv_heap_alloc(&g_mv.heap, bytes);
}

static void api_mem_free(mv_api_t *api, void *ptr)
{
    (void)api;
    if (!g_mv.active) {
        return;
    }
    mv_heap_free(&g_mv.heap, ptr);
}

static int32_t api_file_open(mv_api_t *api, const char *path, uint32_t flags)
{
    (void)api;
    if (!g_mv.active || g_mv.plat == 0 || g_mv.plat->file_open == 0 ||
        path == 0 || flags == 0u) {
        return -1;
    }
    return g_mv.plat->file_open(g_mv.plat->user, path, flags);
}

static int32_t api_file_read(mv_api_t *api, int32_t fd, void *buf, uint32_t len)
{
    (void)api;
    if (!g_mv.active || g_mv.plat == 0 || g_mv.plat->file_read == 0 ||
        fd < 0 || (buf == 0 && len != 0u)) {
        return -1;
    }
    return g_mv.plat->file_read(g_mv.plat->user, fd, buf, len);
}

static int32_t api_file_write(mv_api_t *api, int32_t fd, const void *buf, uint32_t len)
{
    (void)api;
    if (!g_mv.active || g_mv.plat == 0 || g_mv.plat->file_write == 0 ||
        fd < 0 || (buf == 0 && len != 0u)) {
        return -1;
    }
    return g_mv.plat->file_write(g_mv.plat->user, fd, buf, len);
}

static int32_t api_file_seek(mv_api_t *api, int32_t fd, int32_t offset, uint32_t whence)
{
    (void)api;
    if (!g_mv.active || g_mv.plat == 0 || g_mv.plat->file_seek == 0 ||
        fd < 0 || whence > MV_SEEK_END) {
        return -1;
    }
    return g_mv.plat->file_seek(g_mv.plat->user, fd, offset, whence);
}

static int32_t api_file_close(mv_api_t *api, int32_t fd)
{
    (void)api;
    if (!g_mv.active || g_mv.plat == 0 || g_mv.plat->file_close == 0 || fd < 0) {
        return -1;
    }
    return g_mv.plat->file_close(g_mv.plat->user, fd);
}

static int32_t api_lcd_width(mv_api_t *api)
{
    (void)api;
    if (g_mv.plat == 0 || g_mv.plat->lcd_width == 0) {
        return 0;
    }
    return g_mv.plat->lcd_width(g_mv.plat->user);
}

static int32_t api_lcd_height(mv_api_t *api)
{
    (void)api;
    if (g_mv.plat == 0 || g_mv.plat->lcd_height == 0) {
        return 0;
    }
    return g_mv.plat->lcd_height(g_mv.plat->user);
}

static void api_lcd_fill_rect(mv_api_t *api, int32_t x, int32_t y,
                              int32_t w, int32_t h, uint16_t color)
{
    (void)api;
    if (g_mv.active) {
        blit_fill(x, y, w, h, color);
    }
}

static void api_lcd_draw_text(mv_api_t *api, int32_t x, int32_t y,
                              const char *text, uint16_t fg, uint16_t bg)
{
    (void)api;
    if (g_mv.active) {
        blit_text(x, y, text, fg, bg);
    }
}

static void api_lcd_flush(mv_api_t *api)
{
    (void)api;
    if (g_mv.active && g_mv.plat != 0 && g_mv.plat->lcd_flush != 0) {
        g_mv.plat->lcd_flush(g_mv.plat->user);
    }
}

static uint16_t *api_lcd_framebuffer(mv_api_t *api)
{
    (void)api;
    if (!g_mv.active || g_mv.plat == 0 || g_mv.plat->lcd_framebuffer == 0) {
        return 0;
    }
    return g_mv.plat->lcd_framebuffer(g_mv.plat->user);
}

static void api_lcd_show_indexed(mv_api_t *api, const uint8_t *src,
                                 const uint16_t *pal565,
                                 int32_t src_w, int32_t src_h)
{
    (void)api;
    if (g_mv.active && g_mv.plat != 0 && g_mv.plat->lcd_show_indexed != 0 &&
        src != 0 && pal565 != 0) {
        g_mv.plat->lcd_show_indexed(g_mv.plat->user, src, pal565, src_w, src_h);
    }
}

static int32_t api_key_poll(mv_api_t *api)
{
    (void)api;
    if (!g_mv.active || g_mv.plat == 0 || g_mv.plat->key_poll == 0) {
        return MV_KEY_NONE;
    }
    return g_mv.plat->key_poll(g_mv.plat->user);
}

static uint32_t api_millis(mv_api_t *api)
{
    (void)api;
    if (g_mv.plat == 0 || g_mv.plat->millis == 0) {
        return 0u;
    }
    return g_mv.plat->millis(g_mv.plat->user);
}

static void api_delay_ms(mv_api_t *api, uint32_t ms)
{
    (void)api;
    if (g_mv.plat != 0 && g_mv.plat->delay_ms != 0) {
        g_mv.plat->delay_ms(g_mv.plat->user, ms);
    }
}

static int32_t api_key_wait(mv_api_t *api, int32_t timeout_ms)
{
    uint32_t start;
    int32_t key;

    if (!g_mv.active || g_mv.plat == 0 || g_mv.plat->key_poll == 0) {
        return MV_KEY_NONE;
    }
    if (timeout_ms == 0) {
        return api_key_poll(api);
    }
    start = api_millis(api);
    for (;;) {
        key = api_key_poll(api);
        if (key != MV_KEY_NONE) {
            return key;
        }
        if (timeout_ms > 0 && (uint32_t)(api_millis(api) - start) >= (uint32_t)timeout_ms) {
            return MV_KEY_NONE;
        }
        if (g_mv.plat->delay_ms != 0) {
            g_mv.plat->delay_ms(g_mv.plat->user, 1u);
        }
    }
}

static void api_debug_write(mv_api_t *api, const char *text, uint32_t len)
{
    (void)api;
    if (!g_mv.active || g_mv.plat == 0 || g_mv.plat->debug_write == 0 ||
        text == 0 || len == 0u) {
        return;
    }
    g_mv.plat->debug_write(g_mv.plat->user, text, len);
}

static void api_app_exit(mv_api_t *api, int32_t code)
{
    mv_arch_state_t *st = g_mv_arch_state;

    (void)api;
    if (st == 0) {
        /* Should never happen: no active application. */
        return;
    }
    g_mv_arch_state = 0;
    g_mv.active = 0;
    mv_arch_exit(st, code);
    /* mv_arch_exit does not return. */
    for (;;) {
    }
}

static void fill_api(mv_api_t *api)
{
    mv_memset(api, 0, sizeof(*api));
    api->magic          = MV_ABI_MAGIC;
    api->abi_version    = MV_ABI_VERSION;
    api->struct_size    = (uint32_t)sizeof(mv_api_t);
    api->mem_alloc      = api_mem_alloc;
    api->mem_free       = api_mem_free;
    api->file_open      = api_file_open;
    api->file_read      = api_file_read;
    api->file_write     = api_file_write;
    api->file_seek      = api_file_seek;
    api->file_close     = api_file_close;
    api->lcd_width      = api_lcd_width;
    api->lcd_height     = api_lcd_height;
    api->lcd_fill_rect  = api_lcd_fill_rect;
    api->lcd_draw_text  = api_lcd_draw_text;
    api->key_poll       = api_key_poll;
    api->key_wait       = api_key_wait;
    api->millis         = api_millis;
    api->delay_ms       = api_delay_ms;
    api->app_exit       = api_app_exit;
    api->debug_write    = api_debug_write;
    api->lcd_flush      = api_lcd_flush;
    api->lcd_framebuffer = api_lcd_framebuffer;
    api->lcd_show_indexed = api_lcd_show_indexed;
}

/* ------------------------------------------------------------------ */
/* Configuration checks                                               */
/* ------------------------------------------------------------------ */
static int windows_overlap(uint32_t a, uint32_t asz, uint32_t b, uint32_t bsz)
{
    uint32_t aend, bend;

    if (asz == 0u || bsz == 0u) {
        return 0;
    }
    aend = a + asz;
    bend = b + bsz;
    return (a < bend) && (b < aend);
}

static int32_t check_config(const mv_exec_config_t *cfg)
{
    const mv_platform_t *p;
    uint32_t top;

    if (cfg == 0 || cfg->platform == 0) {
        return err(MV_E_CONFIG);
    }
    p = cfg->platform;
    if (p->lcd_width == 0 || p->lcd_height == 0 || p->lcd_fill_rect == 0 ||
        p->key_poll == 0 || p->millis == 0 || p->delay_ms == 0) {
        return err(MV_E_CONFIG);
    }
    if (cfg->load_size == 0u ||
        cfg->load_base > 0xFFFFFFFFu - cfg->load_size) {
        return err(MV_E_CONFIG);
    }
    if (cfg->stack_size < 256u ||
        cfg->stack_base > 0xFFFFFFFFu - cfg->stack_size) {
        return err(MV_E_CONFIG);
    }
    if (cfg->heap_size == 0u ||
        cfg->heap_size < 64u ||
        cfg->heap_base > 0xFFFFFFFFu - cfg->heap_size) {
        return err(MV_E_CONFIG);
    }
    /* stack and heap must not overlap each other or the load window */
    if (windows_overlap(cfg->stack_base, cfg->stack_size,
                        cfg->heap_base, cfg->heap_size) ||
        windows_overlap(cfg->stack_base, cfg->stack_size,
                        cfg->load_base, cfg->load_size) ||
        windows_overlap(cfg->heap_base, cfg->heap_size,
                        cfg->load_base, cfg->load_size)) {
        return err(MV_E_CONFIG);
    }
    top = (cfg->stack_base + cfg->stack_size) & ~7u;
    if (top < cfg->stack_base + 8u) {
        return err(MV_E_CONFIG);
    }
    return MV_OK;
}

/* ------------------------------------------------------------------ */
/* Public: load and run                                               */
/* ------------------------------------------------------------------ */
int32_t mv_loader_exec(const void *image, uint32_t image_size,
                       const mv_exec_config_t *cfg,
                       mv_load_report_t *report)
{
    mv_load_report_t local;
    mv_load_report_t *r = (report != 0) ? report : &local;
    const uint8_t *img = (const uint8_t *)image;
    int32_t rc;
    uint32_t i, stack_top;

    if (image == 0) {
        return err(MV_E_NULL);
    }
    if (cfg == 0) {
        r->code = MV_E_CONFIG;
        return MV_E_CONFIG;
    }
    rc = check_config(cfg);
    if (rc != MV_OK) {
        r->code = rc;
        return rc;
    }
    rc = mv_loader_validate(image, image_size, cfg->load_base, cfg->load_size, r);
    if (rc != MV_OK) {
        return rc;
    }

    /* The image buffer must also stay clear of stack and heap, otherwise
     * zeroing BSS or initialising the heap could corrupt it mid-load. */
    {
        uintptr_t src = (uintptr_t)image;
        uintptr_t end = src + (uintptr_t)image_size;
        if (src < (uintptr_t)(cfg->stack_base + cfg->stack_size) &&
            (uintptr_t)cfg->stack_base < end) {
            r->code = MV_E_LOAD_RANGE;
            return MV_E_LOAD_RANGE;
        }
        if (src < (uintptr_t)(cfg->heap_base + cfg->heap_size) &&
            (uintptr_t)cfg->heap_base < end) {
            r->code = MV_E_LOAD_RANGE;
            return MV_E_LOAD_RANGE;
        }
    }

    g_mv.plat       = cfg->platform;
    g_mv.load_base  = cfg->load_base;
    g_mv.load_end   = cfg->load_base + cfg->load_size;
    g_mv.stack_base = cfg->stack_base;
    g_mv.stack_end  = cfg->stack_base + cfg->stack_size;
    g_mv.heap_base  = cfg->heap_base;
    g_mv.heap_end   = cfg->heap_base + cfg->heap_size;
    g_mv.active     = 0u;

    /* Copy initialised data and zero BSS. */
    for (i = 0; i < r->segment_count; i++) {
        const mv_seg_info_t *s = &r->seg[i];
        uint8_t *dst = (uint8_t *)(uintptr_t)s->vaddr;

        if (s->filesz != 0u) {
            (void)mv_memcpy(dst, img + s->offset, (size_t)s->filesz);
        }
        if (s->memsz > s->filesz) {
            (void)mv_memset(dst + s->filesz, 0, (size_t)(s->memsz - s->filesz));
        }
    }
    if (g_mv.plat->icache_invalidate != 0) {
        g_mv.plat->icache_invalidate(g_mv.plat->user);
    }

    mv_heap_init(&g_mv.heap, cfg->heap_base, cfg->heap_size);
    fill_api(&g_mv.api);
    g_mv.ctx.api         = &g_mv.api;
    g_mv.ctx.abi_version = MV_ABI_VERSION;
    g_mv.ctx.image_base  = r->min_vaddr;
    g_mv.ctx.image_size  = r->max_vaddr - r->min_vaddr;

    g_mv.active = 1u;
    g_mv.state.regs[0] = 0u;
    g_mv.state.sp = 0u;
    g_mv.state.lr = 0u;
    g_mv_arch_state = &g_mv.state;

    stack_top = g_mv.stack_end & ~7u;
    r->code = MV_OK;
    rc = mv_arch_enter(&g_mv.state, r->entry_raw, &g_mv.ctx, stack_top);

    g_mv_arch_state = 0;
    g_mv.active = 0u;
    g_mv.plat = 0;
    return rc;
}
