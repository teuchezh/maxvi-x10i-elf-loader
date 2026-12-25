/*
 * maxvi_abi.h - application ABI for the MAXVI X10i ELF Loader (v0.1)
 *
 * This is the contract between the loader (resident in RAM) and a statically
 * linked application ELF built with the SDK in sdk/.
 *
 * Calling convention: AAPCS (ARM EABI), little-endian, 32-bit.
 * Loader -> application:  r0 = mv_app_ctx_t *ctx, sp = top of the application
 *                         stack (8-byte aligned).  Entry is either ARM or
 *                         Thumb (Thumb bit set in e_entry).
 * Application -> loader:  the entry may simply return an int32_t, or at any
 *                         time call api->app_exit(api, code), which never
 *                         returns and resumes the loader.
 *
 * License: MIT (see LICENSE).
 */
#ifndef MAXVI_ABI_H
#define MAXVI_ABI_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MV_ABI_MAGIC    0x3141564Du /* "MV41", little-endian */
#define MV_ABI_VERSION  0x00010003u /* major 1, minor 3 (added lcd_show_indexed) */

#define MV_LCD_WIDTH    240
#define MV_LCD_HEIGHT   320

/* file_open() flags */
#define MV_OPEN_READ    0x01u
#define MV_OPEN_WRITE   0x02u
#define MV_OPEN_CREATE  0x04u
#define MV_OPEN_APPEND  0x08u
#define MV_OPEN_TRUNC   0x10u

/* file_seek() whence */
#define MV_SEEK_SET     0u
#define MV_SEEK_CUR     1u
#define MV_SEEK_END     2u

/* key_poll()/key_wait() return value: no key */
#define MV_KEY_NONE     0

/* key codes (driver-specific values are passed through unchanged) */
#define MV_KEY_UP       0x101
#define MV_KEY_DOWN     0x102
#define MV_KEY_LEFT     0x103
#define MV_KEY_RIGHT    0x104
#define MV_KEY_OK       0x105
#define MV_KEY_SOFT1    0x106
#define MV_KEY_SOFT2    0x107
#define MV_KEY_CALL     0x108
#define MV_KEY_END      0x109
#define MV_KEY_0        0x130
#define MV_KEY_1        0x131
#define MV_KEY_2        0x132
#define MV_KEY_3        0x133
#define MV_KEY_4        0x134
#define MV_KEY_5        0x135
#define MV_KEY_6        0x136
#define MV_KEY_7        0x137
#define MV_KEY_8        0x138
#define MV_KEY_9        0x139
#define MV_KEY_STAR     0x13A
#define MV_KEY_HASH     0x13B

typedef struct mv_api mv_api_t;
typedef struct mv_app_ctx mv_app_ctx_t;

/*
 * Service table.  The loader fills a static, read-only instance and stores a
 * pointer to it in ctx->api.  Applications must not modify the table.
 * All function pointers are non-NULL for a valid context unless explicitly
 * documented otherwise.
 */
struct mv_api {
    uint32_t magic;             /* offset  0: MV_ABI_MAGIC                */
    uint32_t abi_version;       /* offset  4: MV_ABI_VERSION              */
    uint32_t struct_size;       /* offset  8: sizeof(mv_api_t)            */

    /* memory (heap carved out of the configured heap region)            */
    void    *(*mem_alloc)(mv_api_t *api, uint32_t bytes);          /* 12  */
    void     (*mem_free)(mv_api_t *api, void *ptr);                /* 16  */

    /* files on microSD / filesystem exposed by the platform           */
    int32_t (*file_open)(mv_api_t *api, const char *path, uint32_t flags); /* 20 */
    int32_t (*file_read)(mv_api_t *api, int32_t fd, void *buf, uint32_t len); /* 24 */
    int32_t (*file_write)(mv_api_t *api, int32_t fd, const void *buf, uint32_t len); /* 28 */
    int32_t (*file_seek)(mv_api_t *api, int32_t fd, int32_t offset, uint32_t whence); /* 32 */
    int32_t (*file_close)(mv_api_t *api, int32_t fd);              /* 36  */

    /* display: RGB565 pixels, origin top-left                              */
    int32_t (*lcd_width)(mv_api_t *api);                           /* 40  */
    int32_t (*lcd_height)(mv_api_t *api);                          /* 44  */
    void    (*lcd_fill_rect)(mv_api_t *api, int32_t x, int32_t y,
                             int32_t w, int32_t h, uint16_t color);/* 48  */
    void    (*lcd_draw_text)(mv_api_t *api, int32_t x, int32_t y,
                             const char *text, uint16_t fg,
                             uint16_t bg);                         /* 52  */

    /* input (non-blocking poll / wait with timeout in ms, -1 = forever) */
    int32_t (*key_poll)(mv_api_t *api);                            /* 56  */
    int32_t (*key_wait)(mv_api_t *api, int32_t timeout_ms);        /* 60  */

    /* time                                                               */
    uint32_t (*millis)(mv_api_t *api);                             /* 64  */
    void     (*delay_ms)(mv_api_t *api, uint32_t ms);              /* 68  */

    /* control: app_exit() does not return                                 */
    void     (*app_exit)(mv_api_t *api, int32_t code);             /* 72  */
    void     (*debug_write)(mv_api_t *api, const char *text, uint32_t len); /* 76 */

    /* Push the drawn framebuffer to the physical display (v1.1). */
    void     (*lcd_flush)(mv_api_t *api);                          /* 80  */

    /* Direct RGB565 framebuffer (MV_LCD_WIDTH * MV_LCD_HEIGHT pixels,
     * top-left origin, 480 bytes per row); NULL if unavailable (v1.2).
     * Draw into it and call lcd_flush() to show the result. */
    uint16_t *(*lcd_framebuffer)(mv_api_t *api);                   /* 84  */

    /* Present an 8-bit palette-indexed frame (src_w x src_h, row major)
     * with a 256-entry RGB565 palette: the loader converts/scales/rotates
     * it into the display and flushes (v1.3, optional).  For 320x200 this
     * is the fast SRAM path used by Doom. */
    void     (*lcd_show_indexed)(mv_api_t *api, const uint8_t *src,
                                 const uint16_t *pal565,
                                 int32_t src_w, int32_t src_h);   /* 88  */
};

/* sizeof(mv_api_t) == 92 on the 32-bit target. */
#define MV_API_APP_EXIT_OFFSET 72u
#define MV_API_LCD_FLUSH_OFFSET 80u
#define MV_API_FRAMEBUFFER_OFFSET 84u
#define MV_API_SHOW_INDEXED_OFFSET 88u
#define MV_API_SIZE            92u

/* Context passed in r0 to the ELF entry point. */
struct mv_app_ctx {
    mv_api_t *api;          /* offset 0  */
    uint32_t  abi_version;  /* offset 4  */
    uint32_t  image_base;   /* offset 8: lowest PT_LOAD vaddr            */
    uint32_t  image_size;   /* offset 12: span of loaded segments        */
};

/* Signature of the function the SDK's crt0 calls (the application's main). */
typedef int32_t (*mv_app_main_t)(mv_app_ctx_t *ctx);

#ifdef __cplusplus
}
#endif

#endif /* MAXVI_ABI_H */
