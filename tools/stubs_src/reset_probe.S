/*
 * reset_probe.S - minimal "did my code run?" probe for MT6261 BootROM uploads
 *
 * Loaded at 0x70009000 via send_da (0xD7) and started via jump (0xD5).
 * It touches no USB hardware.  It writes the same soft-reset value that
 * mtreader uses at the end of a dump to 0xA003001C.  If the stub executes,
 * the phone resets and boots into the stock firmware (USB Mass Storage
 * VID_0E8D&PID_0002 appears again).  If it does not, the phone stays in the
 * hung state and nothing changes until the battery is pulled.
 *
 * Size: 20 bytes.
 */
    .syntax unified
    .text
    .arm

    .global _start
_start:
    ldr     r0, =0xA003001C     /* WDT / reset control */
    ldr     r1, =0x1209         /* soft reset value    */
    strh    r1, [r0]
1:  b       1b
    .ltorg
