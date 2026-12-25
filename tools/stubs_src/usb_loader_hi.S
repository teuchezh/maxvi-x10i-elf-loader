/*
 * usb_loader_hi.S - BootROM stage-1 stub for the MAXVI X10i RAM loader.
 *
 * Based on Fernly's usb-loader.S (BSD-2-Clause, Sean Cross / fernly6261),
 * with one important difference: the stage-2 image is read to 0x70006800
 * instead of 0x70006000.
 *
 * Why: the BootROM keeps its USB receive state in 0x70006000..0x70006598
 * (Fernly's host tool even warns "address is probably invalid" below
 * 0x70006598).  A 9 KB stage-2 image linked at 0x70006000 overwrote that
 * area, after which BootROM usb_uart_write still worked but usb_uart_read
 * never received anything again.  The stub itself lives at 0x70009000 and
 * The stub relocates itself to high SRAM (0x7000AE80) and moves its stack to
 * 0x7000AE7C before reading stage 2, so the incoming image may overwrite
 * 0x70009000..0x7000AE7F (stage 2 up to 0x4500 bytes at 0x70006800).
 *
 * Protocol (same as usb-loader.S): prints a banner ending in '>', reads a
 * 4-byte little-endian size, reads that many bytes to 0x70006800, prints
 * "Launching program..." and jumps to 0x70006800 in ARM state.
 */
    .syntax unified
    .text
    .arm

    .global _start
_start:
    mrs     r0, cpsr
    mov     r1, #0xC0
    orr     r0, r0, r1
    msr     cpsr_cxsf, r0

    /* Copy the position-independent body (_relocated..end) to 0x7000AE80
     * and run it from there, so the payload read to 0x70006800.. does not
     * overwrite the running stub (the old 0x70009000 area is now free). */
    adr     r0, _relocated
    ldr     r1, =0x7000AE80
    mov     r2, #0x160              /* 352 bytes copied; body is <= 0x170 */
1:  ldrb    r3, [r0], #1
    strb    r3, [r1], #1
    subs    r2, r2, #1
    bne     1b
    ldr     r0, =0x7000AE7C
    mov     sp, r0
    ldr     r0, =0x7000AE80
    mov     pc, r0
    .ltorg

_relocated:
    adr     r0, welcome_banner
    bl      uart_puts

    adr     r0, size_buffer
    mov     r1, #4
    mvn     r2, #0
    ldr     r3, =0xFFF00B65         /* usb_uart_read(buf, bytes, timeout) */
    blx     r3

    ldr     r1, size_buffer
    ldr     r0, =0x70006800         /* stage-2 destination (NOT 0x70006000) */
    mvn     r2, #0
    ldr     r3, =0xFFF00B65
    blx     r3

    adr     r0, launch_message
    bl      uart_puts

    ldr     r0, =0x70006800
    mov     pc, r0
    .ltorg

welcome_banner:
    .ascii  "X10i RAM loader\r\nSend 4-byte program size, then the image for 0x70006800...\r\n>"
    .asciz  ""                       /* keep the trailing NUL explicit */
launch_message:
    .asciz  "Launching program...\r\n"
    .align  4
size_buffer:
    .long   0

uart_puts:
    push    {lr}
    mov     r3, r0
    mov     r1, #0
1:  ldrb    r2, [r3], #1
    cmp     r2, #0
    beq     2f
    add     r1, r1, #1
    b       1b
2:  mvn     r2, #0
    ldr     r3, =0xFFF00B7F         /* usb_uart_write(data, bytes, timeout) */
    blx     r3
    ldr     r3, =0xFFF01CB1         /* usb_uart_flush() */
    blx     r3
    pop     {pc}
    .ltorg
