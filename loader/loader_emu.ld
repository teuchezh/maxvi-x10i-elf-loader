/*
 * loader_emu.ld - link the loader + emulator test harness as a standalone
 * ARMv5TE image at 0x60000000 (the emulator maps loader memory there).
 *
 * In a phone port this script is a template: choose a RAM window that does
 * not conflict with the stock firmware, then provide the platform hooks.
 */
ENTRY(emu_default_entry)

PHDRS
{
    text PT_LOAD FLAGS(5);   /* R + X */
    data PT_LOAD FLAGS(6);   /* R + W */
}

SECTIONS
{
    . = 0x60000000;

    .text : {
        *(.text.start)
        *(.text*)
        *(.rodata*)
    } :text

    . = ALIGN(0x1000);

    .data : {
        *(.data*)
    } :data

    .bss (NOLOAD) : {
        __bss_start = .;
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
        __bss_end = .;
    } :data

    /DISCARD/ : {
        *(.ARM.exidx*)
        *(.ARM.extab*)
        *(.comment)
        *(.note*)
    }
}
