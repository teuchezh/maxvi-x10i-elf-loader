/*
 * crt0_stage2.S - startup for the flat phone stage2 image (linked at 0x70006800).
 *
 * Sets the stack to 0x70009FF0 (top of the 0x70009000..0x7000A000 area that
 * held the now-dead usb-loader stub), zeroes .bss and calls stage2_main().
 *
 * IRQ and FIQ are masked first: the BootROM's polled USB functions
 * (usb_uart_read/write) must be used with interrupts off, otherwise an
 * incoming USB packet raises an IRQ and the CPU jumps to vector 0x18, which
 * is unmapped flash under remap=2 (usb-loader.S does the same).
 */
    .syntax unified
    .text
    .arm
    .global _start
_start:
    mrs     r0, cpsr
    orr     r0, r0, #0xC0           /* IRQ + FIQ disable */
    msr     cpsr_cxsf, r0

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
