/*
 * crt0_stage2.S - startup for the flat phone stage2 image at 0x70006000.
 *
 * Sets the stack to 0x70009FF0 (top of the 0x70009000..0x7000A000 area that
 * held the now-dead usb-loader stub), zeroes .bss and calls stage2_main().
 */
    .syntax unified
    .text
    .arm
    .global _start
_start:
    ldr     sp, =0x70009FF0
    ldr     r1, =_sbss
    ldr     r2, =_ebss
    mov     r3, #0
1:  cmp     r1, r2
    strlo   r3, [r1], #4
    blo     1b
    bl      stage2_main
2:  b       2b
    .ltorg
