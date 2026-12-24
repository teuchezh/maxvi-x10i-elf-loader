/*
 * crt0.S - minimal startup for statically linked MAXVI X10i applications
 *
 * The loader enters here with r0 = mv_app_ctx_t * and sp = top of the
 * application stack (8-byte aligned).  Both ARM and Thumb builds use this
 * file (GNU as unified syntax, no .arm/.thumb directive: the assembler mode
 * comes from the compiler flags).
 *
 * _start(ctx):
 *     int rc = app_main(ctx);
 *     ctx->api->app_exit(ctx->api, rc);
 *     for (;;);
 *
 * If the application does not use crt0, the loader still handles a plain
 * return from the entry point as the exit code.
 */
    .syntax unified
    .text

#if defined(__thumb__)
    .thumb_func
#endif
    .global _start
    .type   _start, %function
_start:
    push    {r4, lr}            @ r4 = ctx; keeps the stack 8-byte aligned
    movs    r4, r0              @ Thumb-1 has no plain low-register MOV
    bl      app_main
    movs    r1, r0              @ exit code (Thumb-1: MOVS low, low)
    ldr     r0, [r4]            @ r0 = ctx->api
    ldr     r2, [r0, #72]       @ r2 = api->app_exit (offset checked by abi_check.c)
    blx     r2
1:  b       1b                  @ app_exit does not return
    .size   _start, . - _start
