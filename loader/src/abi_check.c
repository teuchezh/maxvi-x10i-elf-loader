/*
 * abi_check.c - compile-time checks that the SDK/loader ABI layout matches the
 * offsets hardcoded in crt0.S (app_exit slot) and the documented struct size.
 */
#include "maxvi_abi.h"
#include <stddef.h>

_Static_assert(sizeof(mv_api_t) == 92, "mv_api_t size must stay 92 bytes");
_Static_assert(offsetof(mv_api_t, app_exit) == 72, "app_exit slot must stay at offset 72");
_Static_assert(offsetof(mv_api_t, debug_write) == 76, "debug_write slot must stay at offset 76");
_Static_assert(offsetof(mv_api_t, lcd_flush) == 80, "lcd_flush slot must stay at offset 80");
_Static_assert(offsetof(mv_api_t, lcd_framebuffer) == 84, "lcd_framebuffer slot must stay at offset 84");
_Static_assert(offsetof(mv_api_t, lcd_show_indexed) == 88, "lcd_show_indexed slot must stay at offset 88");
_Static_assert(offsetof(mv_api_t, magic) == 0, "magic offset");
_Static_assert(offsetof(mv_api_t, mem_alloc) == 12, "mem_alloc offset");
_Static_assert(sizeof(mv_app_ctx_t) == 16, "mv_app_ctx_t size must stay 16 bytes");
_Static_assert(offsetof(mv_app_ctx_t, api) == 0, "ctx->api offset");

/* Keep ISO C happy about an empty translation unit. */
typedef int mv_abi_check_dummy;
