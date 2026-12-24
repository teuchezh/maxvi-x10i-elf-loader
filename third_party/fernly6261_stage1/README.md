# fernly6261 stage 1 (RAM loader stub)

Source: https://github.com/theverygaming/fernly6261 (fork of Fernly by Sean Cross,
https://github.com/xobs/fernly). License: BSD-2-Clause, see `LICENSE`.

Files taken from upstream: `stage1.c`, `serial.c`, `vectors.c`, `start.S`,
`stage1.ld` and the headers in `include/`.

**Local modifications for the X10i RAM test:**

- `start.S`: clear `.bss` (`_sbss.._ebss`) right after setting SP. The BootROM
  copies only the payload bytes and does not zero `.bss`; without this,
  `send_max` could be 0 and the very first `serial_putc()` would spin forever
  waiting for a USB IN interrupt inside `usb_flush_output()`.
- `vectors.c`: `reset_handler()` no longer calls `serial_puts("Reset
  exception\n")` before `serial_init()` (for the same reason).

What it does when loaded at `0x70009000` and started:

1. Takes over the USB serial endpoint used by the MT6261 BootROM (its own
   `serial.c`, USB interrupt-driven EP1).
2. Prints `Fernly stage 1 loader for 6261` / `Write four bytes of program
   size, then write program data...` and `>`.
3. Reads a 4-byte little-endian size and that many bytes, copies the payload
   to `0x70000000` and jumps to it.

Rebuild with `python tools/build_stubs.py` (needs `arm-none-eabi-gcc`; output
`tools/stubs/stage1_fernly.bin`, 4193 bytes, SHA-256
`c0ade3289478c431c620180fa34585663f6a72a51fe58ef0e533536e472e4dfb`).
The original Makefile's generated-header step is not needed for stage 1.

This code is not linked into the ELF loader; it is only a test payload for
the first RAM-only execution check on the phone.
