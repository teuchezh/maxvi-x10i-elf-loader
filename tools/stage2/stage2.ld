/*
 * stage2.ld - flat single-segment image for the phone RAM demo.
 *
 * The image is uploaded by usb_loader_fernly.bin to 0x70006000 and executed
 * in ARM state.  Everything is placed contiguously at 0x70006000; .bss
 * follows the loaded bytes and is zeroed by crt0_stage2.S.
 *
 * Memory plan for the on-chip SRAM (only 0x70000000..0x7000AFFF is relied on;
 * 0x7000B000+ is not assumed to exist on MT6261D):
 *   0x70000000..0x70006000  BootROM variables / USB state - NOT touched
 *   0x70006000..0x70009000  this stage2 image (code, rodata, data, bss)
 *   0x70009000..0x7000A000  stage2 stack (top 0x70009FF0; old usb-loader area)
 *   0x7000A000..0x7000A800  application load window (app code + data + bss)
 *   0x7000A800..0x7000AC00  application heap
 *   0x7000AC00..0x7000AFF0  application stack (top 0x7000AFF0)
 */
ENTRY(_start)

SECTIONS
{
    . = 0x70006000;

    .text : {
        *(.text.start)
        *(.text*)
        *(.rodata*)
        *(.data*)
    }

    _sbss = .;
    .bss (NOLOAD) : {
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
    }
    _ebss = .;

    _image_end = .;

    /DISCARD/ : {
        *(.ARM.exidx*)
        *(.ARM.extab*)
        *(.comment)
        *(.note*)
        *(.eh_frame*)
    }
}
