/*
 * memprobe.c - stage2 memory probe (loaded by usb_loader_fernly.bin at 0x70006000)
 *
 * 1. prints the current value of the boot remap register 0xA0510000
 * 2. reads the first words at 0x00000000 (with the remap state left by
 *    ram_boot.py: 2 -> flash "SF_BOOT" header is expected)
 * 3. writes/reads a pattern at 0x7000A000 (top of usable on-chip SRAM)
 * 4. writes 0xA0510000 = 0 and reads 0x00000000 again:
 *      - if it still looks like the flash header, nothing is changed and we
 *        stop (no writes to 0x0, so flash can never be touched)
 *      - otherwise PSRAM (or some RAM) is mapped at 0: write/read patterns at
 *        0x00100000, 0x00200000, 0x00300000, 0x003FF000 (away from low
 *        addresses that BootROM might still use)
 * 5. restores 0xA0510000 = 2, prints a conclusion and soft-resets.
 *
 * Output goes through the BootROM's usb_uart_write/flush at 0xfff00b7f /
 * 0xfff01cb1 (as in stage2_hello.S).
 *
 * License: MIT.
 */
#include <stdint.h>

#define BROM_USB_WRITE  0xFFF00B7Fu
#define BROM_USB_FLUSH  0xFFF01CB1u
#define REMAP_REG       ((volatile uint32_t *)0xA0510000u)
#define SRAM_TOP_TEST   ((volatile uint32_t *)0x7000A000u)

typedef int (*brom_write_t)(const char *data, int bytes, int timeout);
typedef void (*brom_flush_t)(void);

static void usb_write(const char *s, int n)
{
    ((brom_write_t)BROM_USB_WRITE)(s, n, 0);
    ((brom_flush_t)BROM_USB_FLUSH)();
}

static int slen(const char *s)
{
    int n = 0;

    while (s[n] != '\0') {
        n++;
    }
    return n;
}

static void out_str(const char *s)
{
    if (slen(s) > 0) {
        usb_write(s, slen(s));
    }
}

static void out_hex(uint32_t v)
{
    static const char digits[] = "0123456789ABCDEF";
    char buf[11];
    int i;

    buf[0] = '0';
    buf[1] = 'x';
    for (i = 0; i < 8; i++) {
        buf[2 + i] = digits[(v >> (28 - 4 * i)) & 0xFu];
    }
    buf[10] = '\0';
    out_str(buf);
}

static void out_dec(uint32_t v)
{
    char buf[11];
    int i = 10;

    buf[i] = '\0';
    do {
        buf[--i] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u && i > 0);
    out_str(&buf[i]);
}

static uint32_t rd32(uint32_t addr)
{
    volatile uint32_t *p;

    /* hide the constant 0 from the optimiser: GCC -Warray-bounds otherwise
     * rejects dereferencing address 0 at compile time */
    __asm__ volatile("" : "+r"(addr));
    p = (volatile uint32_t *)addr;
    return *p;
}

static void dump4(const char *label, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)
{
    out_str(label);
    out_hex(a0);
    out_str(" ");
    out_hex(a1);
    out_str(" ");
    out_hex(a2);
    out_str(" ");
    out_hex(a3);
    out_str("\r\n");
}

/* Returns 1 if the word at addr takes the pattern and reads it back. */
static int rw_test(uint32_t addr, uint32_t pattern)
{
    volatile uint32_t *p = (volatile uint32_t *)addr;
    uint32_t rb;

    out_str("  @");
    out_hex(addr);
    out_str(": write ");
    out_hex(pattern);
    *p = pattern;
    rb = *p;
    out_str(" -> read ");
    out_hex(rb);
    out_str((rb == pattern) ? "  PASS\r\n" : "  FAIL\r\n");
    return rb == pattern;
}

static int looks_like_flash(uint32_t w0, uint32_t w1)
{
    /* flash dump starts with "SF_BOOT\0" = 53 46 5f 42 4f 4f 54 00 */
    return w0 == 0x425F4653u && (w1 & 0xFFFFu) == 0x4F4Fu;
}

void stage2_main(void)
{
    uint32_t cfg_before = *REMAP_REG;
    uint32_t f0, f1, f2, f3;
    uint32_t a0, a1, a2, a3;
    volatile uint32_t spin;
    int pass = 0, fail = 0;

    out_str("\r\n[memprobe] MAXVI X10i memory probe\r\n");

    out_str("[memprobe] 0xA0510000 before = ");
    out_hex(cfg_before);
    out_str("\r\n");

    f0 = rd32(0x00u); f1 = rd32(0x04u); f2 = rd32(0x08u); f3 = rd32(0x0Cu);
    dump4("[memprobe] @0x00000000 (remap as left by ram_boot): ", f0, f1, f2, f3);

    out_str("[memprobe] SRAM write/read test:\r\n");
    if (rw_test(0x7000A000u, 0xA5A5F00Du)) pass++; else fail++;
    if (rw_test(0x7000A000u, 0x5A5A0FF2u)) pass++; else fail++;
    out_str("[memprobe] SRAM: pass=");
    out_dec((uint32_t)pass);
    out_str(" fail=");
    out_dec((uint32_t)fail);
    out_str("\r\n");

    out_str("[memprobe] writing 0xA0510000 = 0 ...\r\n");
    *REMAP_REG = 0u;
    __asm__ volatile("" ::: "memory");
    out_str("[memprobe] 0xA0510000 now  = ");
    out_hex(*REMAP_REG);
    out_str("\r\n");

    a0 = rd32(0x00u); a1 = rd32(0x04u); a2 = rd32(0x08u); a3 = rd32(0x0Cu);
    dump4("[memprobe] @0x00000000 (after writing 0): ", a0, a1, a2, a3);

    if (looks_like_flash(a0, a1)) {
        out_str("[memprobe] still the flash header: remap=0 did not expose RAM at 0.\r\n");
        out_str("[memprobe] no write to 0x00000000 performed.\r\n");
    } else if (a0 == f0 && a1 == f1 && a2 == f2 && a3 == f3) {
        out_str("[memprobe] mapping unchanged (same words as before): cannot tell what is at 0.\r\n");
        out_str("[memprobe] no write to 0x00000000 performed.\r\n");
    } else {
        out_str("[memprobe] mapping CHANGED: RAM (PSRAM?) may be at 0; probing high addresses.\r\n");
        out_str("[memprobe] PSRAM write/read tests:\r\n");
        pass = 0; fail = 0;
        if (rw_test(0x00100000u, 0x11112222u)) pass++; else fail++;
        if (rw_test(0x00200000u, 0x33334444u)) pass++; else fail++;
        if (rw_test(0x00300000u, 0x55556666u)) pass++; else fail++;
        if (rw_test(0x003FF000u, 0x77778888u)) pass++; else fail++;
        /* independence check: first pattern must still be there */
        if (rd32(0x00100000u) == 0x11112222u) {
            out_str("  @0x00100000 still 0x11112222  PASS\r\n");
            pass++;
        } else {
            out_str("  @0x00100000 changed (aliasing?)  FAIL\r\n");
            fail++;
        }
        out_str("[memprobe] PSRAM: pass=");
        out_dec((uint32_t)pass);
        out_str(" fail=");
        out_dec((uint32_t)fail);
        out_str("\r\n");
    }

    out_str("[memprobe] restoring 0xA0510000 = 2 ...\r\n");
    *REMAP_REG = 2u;
    __asm__ volatile("" ::: "memory");
    out_str("[memprobe] 0xA0510000 after = ");
    out_hex(*REMAP_REG);
    out_str("\r\n");
    out_str("[memprobe] done, resetting in ~2 s...\r\n");

    for (spin = 0; spin < 0x08000000u; spin++) {
    }
    *(volatile uint32_t *)0xA003001Cu = 0x1209u;
    for (;;) {
    }
}
