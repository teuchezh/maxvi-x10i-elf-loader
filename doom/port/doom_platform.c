/*
 * doom_platform.c - platform services for Doom on MAXVI X10i.
 *
 * Implements the sys_* hooks used by the fpdoom-patched engine:
 * time (api->millis/delay_ms), the framebuffer screen allocation
 * (framebuffer_init) and the Doom zone placement in PSRAM (x10i_zone_base).
 *
 * License: MIT (doom/port).
 */
#include <stdlib.h>
#include <string.h>

#include "doom_port.h"
#include "syscode.h"
#include "m_argv.h"

mv_api_t *x10i_api;

void x10i_log(const char *text)
{
    if (x10i_api != 0 && x10i_api->debug_write != 0 && text != 0) {
        uint32_t n = (uint32_t)strlen(text);
        if (n > 0u) {
            x10i_api->debug_write(x10i_api, text, n);
        }
    }
}

/*
 * V_Init() asks for SCREENWIDTH*SCREENHEIGHT*4 = 256000 bytes.  The engine
 * expects four consecutive 320x200 pages; we hand it the loader's ELF
 * staging buffer (0x00010000..0x0003E7FF), which is dead once the
 * application runs.  It ends well before the zone at 0x00050000.
 */
void *framebuffer_init(unsigned size)
{
    (void)size;
    return (void *)(uintptr_t)X10I_SCREEN_BASE;
}

/*
 * Doom zone: fixed PSRAM range 0x00050000..0x001FFFFF (1.6875 MiB by
 * default).  Optional "-mb N" (megabytes, fpdoom-compatible) shrinks it,
 * clamped to [256 KiB, 1.6875 MiB] so it never leaves the range and never
 * overlaps the application window at 0x00200000.
 */
void *x10i_zone_base(int *size)
{
    uint32_t bytes = X10I_ZONE_MAX;
    int p = M_CheckParm("-mb");

    if (p != 0 && p + 1 < myargc) {
        const char *arg = myargv[p + 1];
        char *end = 0;
        long kb = strtol(arg, &end, 10);

        if (end != arg && kb > 0) {
            uint32_t want = (uint32_t)kb * 1024u;
            if (want < X10I_ZONE_MIN) {
                want = X10I_ZONE_MIN;
            }
            if (want > X10I_ZONE_MAX) {
                want = X10I_ZONE_MAX;
            }
            bytes = want & ~15u;
        }
    }
    *size = (int)bytes;
    return (void *)(uintptr_t)X10I_ZONE_BASE;
}

/* fpdoom used this to compute a dynamic cache; not needed on the X10i. */
int recalc_cache(unsigned cache_kb)
{
    (void)cache_kb;
    return 0;
}

unsigned sys_timer_ms(void)
{
    if (x10i_api == 0 || x10i_api->millis == 0) {
        return 0;
    }
    return x10i_api->millis(x10i_api);
}

void sys_wait_ms(unsigned ms)
{
    if (x10i_api != 0 && x10i_api->delay_ms != 0 && ms != 0u) {
        x10i_api->delay_ms(x10i_api, ms);
    }
}
