/*
 * doom_port.h - internal interface of the MAXVI X10i Doom platform layer.
 *
 * License: MIT (doom/port).  The linked doom.elf as a whole is GPL-2.0
 * because it contains the Doom engine sources (doom/doom_src, GPL-2.0).
 */
#ifndef X10I_DOOM_PORT_H
#define X10I_DOOM_PORT_H

#include <stddef.h>
#include <stdint.h>

#include "maxvi_abi.h"

/* Global ABI table and screen buffer, installed by app_main(). */
extern mv_api_t *x10i_api;
extern uint16_t *framebuf;

/* Memory layout (see docs/doom.md):
 *   0x00010000..0x0004E7FF  Doom screens[0..3] (4 x 320x200 bytes)
 *   0x00050000..0x001FFFFF  Doom zone (default 0x001B0000 bytes)
 *   0x00200000..0x002FFFFF  application image window (ELF segments + bss)
 *   0x00380000..0x003BFFFF  application stack (top 0x003C0000)
 *   0x003C0000..0x003E57FF  LCD framebuffer (owned by the loader)
 */
#define X10I_SCREEN_BASE   0x00010000u
#define X10I_ZONE_BASE     0x00050000u
#define X10I_ZONE_MAX      0x001B0000u
#define X10I_ZONE_MIN      0x00040000u
#define X10I_STACK_TOP     0x003C0000u

/* Display (doom_video.c) */
void app_pal_update(uint8_t *pal, void *dest, const uint8_t *gamma);
void app_scr_update(uint8_t *src, void *dest);

/* Logging helper: writes a NUL-terminated string to the USB log. */
void x10i_log(const char *text);

#endif /* X10I_DOOM_PORT_H */
