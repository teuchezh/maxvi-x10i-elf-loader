/*
 * app_compact.ld - linker script for the phone RAM demo application.
 *
 * Both PT_LOAD segments (RX code/rodata and RW data/bss) are packed into ONE
 * 4 KiB page starting at IMAGE_BASE, so the loader window is just that page
 * and the remaining SRAM can be used for the heap and stack.
 *
 *     IMAGE_BASE default 0x7000A000, override with --defsym=IMAGE_BASE=...
 */
ENTRY(_start)

PROVIDE(IMAGE_BASE = 0x7000A000);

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

    . = ALIGN(4);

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
