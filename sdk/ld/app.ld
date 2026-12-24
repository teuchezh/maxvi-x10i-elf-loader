/*
 * app.ld - linker script for MAXVI X10i ELF applications (loader v0.1)
 *
 * Two PT_LOAD segments: RX (.text/.rodata) and RW (.data/.bss), page aligned,
 * no relocations, entry = _start.
 *
 * IMAGE_BASE defaults to 0x08040000 but can be overridden at link time:
 *     -Wl,--defsym=IMAGE_BASE=0x08040000
 * Must stay 4 KiB aligned (p_align = 0x1000 requires p_vaddr == p_offset mod 4K).
 */
ENTRY(_start)

PROVIDE(IMAGE_BASE = 0x08040000);

PHDRS
{
    text PT_LOAD FLAGS(5);   /* R + X */
    data PT_LOAD FLAGS(6);   /* R + W */
}

SECTIONS
{
    . = IMAGE_BASE;

    .text : {
        *(.text.start)
        *(.text._start)
        *(.text*)
        *(.rodata*)
    } :text

    . = ALIGN(0x1000);

    .data : {
        *(.data*)
    } :data

    .bss (NOLOAD) : {
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
    } :data

    /DISCARD/ : {
        *(.ARM.exidx*)
        *(.ARM.extab*)
        *(.comment)
        *(.note*)
        *(.eh_frame*)
    }
}
