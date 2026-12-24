/*
 * mv_arch_arm.S - ARMv5TE trampoline for entering and leaving applications
 *
 * License: MIT (see LICENSE).
 *
 *   struct mv_arch_state {
 *       uint32_t regs[8];   // offset  0: r4..r11
 *       uint32_t sp;        // offset 32
 *       uint32_t lr;        // offset 36
 *   };
 *
 * int32_t mv_arch_enter(mv_arch_state_t *state, uint32_t entry,
 *                       void *arg0, uint32_t stack_top);
 *   Saves the loader's callee-saved context into *state, switches to the
 *   application stack, calls entry(arg0) in ARM or Thumb state and returns
 *   the application's return value.  mv_arch_exit() may instead be called
 *   from inside the application (via api->app_exit); it restores the saved
 *   context and returns to mv_arch_enter's caller with r0 = exit code.
 *
 * void mv_arch_exit(mv_arch_state_t *state, int32_t code) __attribute__((noreturn));
 */
    .syntax unified
    .text
    .arm

    .global mv_arch_enter
    .type   mv_arch_enter, %function
mv_arch_enter:
    @ r0 = state, r1 = entry (Thumb bit may be set), r2 = arg0, r3 = stack top
    stmia   r0, {r4-r11}            @ save callee-saved registers (8 words)
    add     r12, r0, #32
    str     sp, [r12, #0]           @ save loader stack pointer
    str     lr, [r12, #4]           @ save loader return address
    ldr     r12, =g_mv_arch_state
    str     r0, [r12]               @ remember active state for api->app_exit
    mov     sp, r3                  @ switch to application stack
    mov     r0, r2                  @ r0 = mv_app_ctx_t *
    blx     r1                      @ call application entry (ARM or Thumb)

    @ Normal return from the application: r0 holds its exit code.
    ldr     r12, =g_mv_arch_state
    ldr     r12, [r12]
    add     r3, r12, #32
    ldr     sp, [r3, #0]            @ restore loader stack
    ldr     lr, [r3, #4]            @ restore loader return address
    ldmia   r12, {r4-r11}           @ restore callee-saved registers
    bx      lr                      @ return to mv_loader_exec with r0 intact
    .size   mv_arch_enter, . - mv_arch_enter

    .global mv_arch_exit
    .type   mv_arch_exit, %function
mv_arch_exit:
    @ r0 = state, r1 = exit code.  Does not return to the caller.
    add     r12, r0, #32
    ldr     r2, [r12, #0]           @ saved loader stack pointer
    ldr     r3, [r12, #4]           @ saved loader return address
    ldmia   r0, {r4-r11}            @ restore loader callee-saved registers
    mov     sp, r2
    mov     r0, r1                  @ return code in r0
    bx      r3                      @ "return" from mv_arch_enter
    .size   mv_arch_exit, . - mv_arch_exit
