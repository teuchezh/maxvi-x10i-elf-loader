/*
 * stage2_hello.S - second stage loaded by usb_loader_fernly.bin at 0x70006000.
 *
 * Prints a message through the BootROM's USB output (same addresses that
 * worked in usb_loader_fernly.S and dump-rom-usb.S: 0xfff00b7f write,
 * 0xfff01cb1 flush) and then triggers the soft reset, so the phone boots back
 * into the stock firmware by itself.
 *
 * Linked at 0x70006000 by tools/build_stubs.py -> tools/stubs/stage2_hello.bin.
 */
    .syntax unified
    .text
    .arm
    .global _start
_start:
    ldr     sp, =0x70009F00         /* own stack, clear of usb-loader's */
    adr     r0, msg
    mov     r1, #(msg_end - msg)
    mov     r2, #0
    ldr     r3, =0xFFF00B7F         /* usb_uart_write(data, len, timeout) */
    blx     r3
    ldr     r3, =0xFFF01CB1         /* usb_uart_flush() */
    blx     r3

    /* give the host time to drain the last packet before resetting; this
     * loop is ~2-3 s at 200-260 MHz (the first 0x60000 version was only a
     * few milliseconds and the port vanished before the host read anything) */
    ldr     r2, =0x10000000
1:  subs    r2, r2, #1
    bne     1b

    ldr     r0, =0xA003001C
    ldr     r1, =0x1209
    str     r1, [r0]
2:  b       2b
    .ltorg

msg:
    .ascii  "STAGE2-OK: hello from 0x70006000, printed via BootROM USB!\r\n"
msg_end:
