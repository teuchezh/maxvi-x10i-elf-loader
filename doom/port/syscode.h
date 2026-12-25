/*
 * syscode.h - platform hooks expected by the fpdoom-patched Doom sources.
 *
 * MAXVI X10i port (doom/port).  The engine calls the sys_* functions and
 * framebuffer_init() when built with -DEMBEDDED; this header is found
 * through -Idoom/port and shadows the fpdoom syscode.h.
 */
#ifndef X10I_DOOM_SYSCODE_H
#define X10I_DOOM_SYSCODE_H

#include <stddef.h>
#include <stdint.h>

/* sys_event() result codes (same values as fpdoom) */
#define EVENT_KEYDOWN 1
#define EVENT_KEYUP   2
#define EVENT_END     3
#define EVENT_QUIT    4

unsigned sys_timer_ms(void);
void sys_wait_ms(unsigned ms);
int  sys_event(int *key);
void sys_wait_refresh(void);
void sys_start_refresh(void);
void sys_start(void);

void *framebuffer_init(unsigned size);
void *x10i_zone_base(int *size);
int   recalc_cache(unsigned cache_kb);

#endif /* X10I_DOOM_SYSCODE_H */
