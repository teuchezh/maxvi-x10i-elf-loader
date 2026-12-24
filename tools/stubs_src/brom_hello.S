/*
 * brom_hello.S - test BootROM's own USB output from our RAM stub.
 *
 * 1. prints a short string "RAM-OK-1\n" with timeout=0 and flush
 * 2. prints "RAM-OK-2 timeout=-1\n" with timeout=-1 and flush
 * 3. loops forever
 *
 * If chunk 1 appears but chunk 2 does not, the timeout argument matters.
 * If nothing appears, even short writes with r2=0 fail (the difference from
 * dump-rom-usb.S would then be something else).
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
    ldr     r0, =0x70009FFC
    mov     sp, r0

    adr     r0, msg1
    mov     r1, #(msg1_end - msg1)
    mov     r2, #0
    ldr     r3, =0xFFF00B7F         /* usb_uart_write(data, len, timeout) */
    blx     r3
    ldr     r3, =0xFFF01CB1         /* usb_uart_flush() */
    blx     r3

    adr     r0, msg2
    mov     r1, #(msg2_end - msg2)
    mvn     r2, #0
    ldr     r3, =0xFFF00B7F
    blx     r3
    ldr     r3, =0xFFF01CB1
    blx     r3

1:  b       1b

msg1:     .ascii "RAM-OK-1\n"
msg1_end:
msg2:     .ascii "RAM-OK-2 timeout-minus-one\n"
msg2_end:
    .ltorg
