/*
 * stage2.ld - flat single-segment image for the phone RAM loader stage 2.
 *
 * The image is uploaded by usb_loader_hi.bin (running at 0x70009000) to
 * 0x70006800 and executed in ARM state.  Everything is placed contiguously;
 * .bss follows the loaded bytes and is zeroed by crt0_stage2.S.
 *
 * Why 0x70006800 and not 0x70006000: the BootROM keeps its USB receive state
 * in 0x70006000..0x70006598 (Fernly's warn threshold).  A stage2 linked at
 * 0x70006000 overwrote it and BootROM usb_uart_read stopped receiving data.
 *
 * Memory plan for the on-chip SRAM (only 0x70000000..0x7000AFFF is used;
 * 0x7000B000+ is not assumed to exist on MT6261D):
 *   0x70000000..0x70006598  BootROM variables / USB state - NOT touched
 *   0x70006800..0x70009000  this stage2 image (code, rodata, data, bss), 10 KiB
 *   0x70009000..0x7000A000  stage2 stack (top 0x70009FF0; old usb-loader area)
 *   0x7000A000..0x7000AFF0  pre-init ELF receive buffer (3840 bytes)
 * After PSRAM init the application lives at 0x00200000+ (heap 0x00300000,
 * stack 0x00380000).
 */
ENTRY(_start)

SECTIONS
{
    . = 0x70006800;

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
