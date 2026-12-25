/*
 * doom_main.c - ELF entry point for Doom on MAXVI X10i.
 *
 * sdk/crt0/crt0.S calls app_main(ctx) with ctx->api = mv_api_t (ABI v1.2).
 * We validate the table, take the direct RGB565 framebuffer, fake the
 * argv the engine expects ("doom", no extra arguments; fpdoom's i_main.c
 * is not compiled) and jump into D_DoomMain().  Doom never returns:
 *   I_Quit()  -> M_SaveDefaults(), exit(0)  -> _exit(0)  -> api->app_exit
 *   I_Error() -> ...              exit(-1)  -> _exit(-1) -> api->app_exit
 *
 * License: MIT (doom/port).  The resulting doom.elf is GPL-2.0 (Doom).
 */
#include <stdio.h>

#include "maxvi_abi.h"
#include "doom_port.h"
#include "syscode.h"
#include "m_argv.h"
#include "doomdef.h"
#include "d_main.h"

extern int screenheight;

static char doom_name[] = "doom";
static char *doom_argv[2] = { doom_name, 0 };

int32_t app_main(mv_app_ctx_t *ctx)
{
    mv_api_t *api = (ctx != 0) ? ctx->api : 0;

    if (api == 0 || api->magic != MV_ABI_MAGIC ||
        api->abi_version < 0x00010002u || api->struct_size < MV_API_SIZE) {
        if (api != 0 && api->app_exit != 0) {
            api->app_exit(api, -1);
        }
        return -1;
    }
    x10i_api = api;
    framebuf = (api->lcd_framebuffer != 0) ? api->lcd_framebuffer(api) : 0;
    if (framebuf == 0 || api->lcd_flush == 0) {
        /* No direct framebuffer: nothing can be drawn. */
        if (api->debug_write != 0) {
            static const char msg[] = "doom: ABI has no lcd framebuffer/flush\n";
            api->debug_write(api, msg, (uint32_t)(sizeof(msg) - 1u));
        }
        api->app_exit(api, -1);
        return -1;
    }

    myargc = 1;
    myargv = doom_argv;
    screenheight = 240;                 /* native 320x240 frame; panel rotated */

    x10i_log("doom: MAXVI X10i port, D_DoomMain...\n");
    D_DoomMain();   /* never returns */

    x10i_log("doom: D_DoomMain returned unexpectedly\n");
    api->app_exit(api, -1);
    return -1;
}
