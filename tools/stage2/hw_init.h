/*
 * hw_init.h - MT6261D PLL + 4 MiB PSRAM bring-up for MAXVI X10i stage2 images.
 *
 * Header-only (static inline) so several stage2 programs can share it without
 * a linker dependency.  Register sequences are the same ones proven on the
 * phone by tools/stubs_src/psram_test.c and tools/stage2/loader_shell.c:
 *   - Fernly's set-plls.S / enable-psram.S (BSD-2-Clause, Sean Cross /
 *     theverygaming/fernly6261),
 *   - cross-checked against ALTROM init_hw.c (linux-dev-arch/ALTROM) and
 *     linux-mt6261.
 *
 * After set_plls():
 *   - MPLL/PLLs are up (needed by the LCD controller clock, MPLL/4).
 * After enable_psram():
 *   - PSRAM is mapped at 0x00000000..0x003FFFFF (4 MiB),
 *   - SPI flash is mapped at 0x10000000,
 *   - EMI_CTRL_REMAP (0xA0510000) reads 3.
 *
 * Only stdint.h is required.  The functions are `static inline`, so an unused
 * one does not trigger -Wunused-function.
 *
 * License: MIT.
 */
#ifndef STAGE2_HW_INIT_H
#define STAGE2_HW_INIT_H

#include <stdint.h>

/* ---- MMIO helpers -------------------------------------------------------- */
static inline void hw_w32(uint32_t addr, uint32_t value) { *(volatile uint32_t *)addr = value; }
static inline void hw_w16(uint32_t addr, uint16_t value) { *(volatile uint16_t *)addr = value; }
static inline uint32_t hw_r32(uint32_t addr) { return *(volatile uint32_t *)addr; }
static inline uint16_t hw_r16(uint32_t addr) { return *(volatile uint16_t *)addr; }

static inline void hw_w16_masked(uint32_t addr, uint16_t value, uint16_t mask)
{
    uint16_t tmp = hw_r16(addr);

    tmp = (uint16_t)((tmp & (uint16_t)~mask) | (value & mask));
    hw_w16(addr, tmp);
}

static inline void hw_w32_masked(uint32_t addr, uint32_t value, uint32_t mask)
{
    uint32_t tmp = hw_r32(addr);

    tmp = (tmp & ~mask) | (value & mask);
    hw_w32(addr, tmp);
}

static inline void hw_sleep_cycles(unsigned int n)
{
    volatile unsigned int i;

    while (n-- != 0u) {
        for (i = 0; i < 100u; i++) {
            __asm__ volatile("nop");
        }
    }
}

/* ---- register addresses (Fernly defines / ALTROM defines.h) ------------- */
#define PLL_CTRL_ADDR        0xA0170000u
#define PLL_CTRL_CON0        (PLL_CTRL_ADDR + 0x40u)
#define PLL_CTRL_CON2        (PLL_CTRL_ADDR + 0x48u)
#define PLL_CTRL_CON3        (PLL_CTRL_ADDR + 0x4Cu)
#define PLL_CTRL_UPLL_CON0   (PLL_CTRL_ADDR + 0x140u)
#define PLL_CTRL_EPLL_CON0   (PLL_CTRL_ADDR + 0x180u)
#define PLL_CTRL_EPLL_CON1   (PLL_CTRL_ADDR + 0x184u)
#define PLL_CTRL_MDDS_CON0   (PLL_CTRL_ADDR + 0x640u)
#define PLL_CTRL_EDDS_CON0   (PLL_CTRL_ADDR + 0x680u)
#define PLL_CTRL_MPLL_CON0   (PLL_CTRL_ADDR + 0x100u)
#define PLL_CLK_ADDR         0x80000100u
#define PLL_CTRL_CLK_CONDB   (PLL_CLK_ADDR + 0x04u)
#define PLL_CTRL_CLK_CONDC   (PLL_CLK_ADDR + 0x08u)
#define PLL_CTRL_CLK_CONDH   (PLL_CLK_ADDR + 0x1Cu)

#define EMI_CTRL_ADDR        0xA0050000u
#define EMI_CTRL_CONB        (EMI_CTRL_ADDR + 0x08u)
#define EMI_CTRL_CONF        (EMI_CTRL_ADDR + 0x28u)
#define EMI_CTRL_GENA        (EMI_CTRL_ADDR + 0x70u)
#define EMI_CTRL_RDCT        (EMI_CTRL_ADDR + 0x88u)
#define EMI_CTRL_DLLV        (EMI_CTRL_ADDR + 0x90u)
#define EMI_CTRL_IDLA        (EMI_CTRL_ADDR + 0xC0u)
#define EMI_CTRL_IDLB        (EMI_CTRL_ADDR + 0xC8u)
#define EMI_CTRL_IDLC        (EMI_CTRL_ADDR + 0xD0u)
#define EMI_CTRL_IDLD        (EMI_CTRL_ADDR + 0xD8u)
#define EMI_CTRL_IDLE        (EMI_CTRL_ADDR + 0xE0u)
#define EMI_CTRL_ODLA        (EMI_CTRL_ADDR + 0xE8u)
#define EMI_CTRL_ODLB        (EMI_CTRL_ADDR + 0xF0u)
#define EMI_CTRL_ODLC        (EMI_CTRL_ADDR + 0xF8u)
#define EMI_CTRL_ODLD        (EMI_CTRL_ADDR + 0x100u)
#define EMI_CTRL_ODLE        (EMI_CTRL_ADDR + 0x108u)
#define EMI_CTRL_IOA         (EMI_CTRL_ADDR + 0x130u)
#define EMI_CTRL_IOB         (EMI_CTRL_ADDR + 0x138u)
#define EMI_CTRL_DSRAM       (EMI_CTRL_ADDR + 0x150u)
#define EMI_CTRL_ARBA        (EMI_CTRL_ADDR + 0x170u)
#define EMI_CTRL_ARBB        (EMI_CTRL_ADDR + 0x178u)
#define EMI_CTRL_ARBC        (EMI_CTRL_ADDR + 0x180u)
#define EMI_CTRL_REMAP       0xA0510000u

/* ---- PLL bring-up (Fernly set-plls.S): EIM 166 MHz, SPI 104 MHz -------- */
static inline void hw_set_plls(void)
{
    hw_w16(PLL_CTRL_CON2, 0);
    hw_w16(PLL_CTRL_CON3, 0);
    hw_w16(PLL_CTRL_CON0, 0);
    hw_sleep_cycles(3);

    hw_w16_masked(PLL_CTRL_UPLL_CON0, 1, 1);

    hw_w16(PLL_CTRL_EPLL_CON0, 0x1840);
    hw_w16_masked(PLL_CTRL_EPLL_CON1, 0x100, 0x100);

    hw_w16(PLL_CTRL_MDDS_CON0, 1);
    hw_w16_masked(PLL_CTRL_MPLL_CON0, 1, 1);
    hw_sleep_cycles(1);

    hw_w16(PLL_CTRL_EDDS_CON0, 1);
    hw_w16_masked(PLL_CTRL_EPLL_CON0, 1, 1);
    hw_sleep_cycles(70);

    hw_w16_masked(PLL_CTRL_CLK_CONDB, 0x4000, 0x4000);
    hw_sleep_cycles(1);
    hw_w32(PLL_CTRL_CLK_CONDC, 0x8048);
    hw_w32(PLL_CTRL_CLK_CONDH, 0xD002);
    hw_w32(PLL_CTRL_CLK_CONDC, 0xB6A0);
}

/* ---- PSRAM bring-up (Fernly enable-psram.S + ALTROM init_hw.c) ---------- */
static inline void hw_enable_psram(void)
{
    hw_w32(EMI_CTRL_CONB, 0x39320D61u);
    hw_w32_masked(EMI_CTRL_CONF, 0x400u, 0x400u);
    hw_w32(EMI_CTRL_GENA, 0x401u);

    /* EMI -> 0x10000000, SPI -> 0x00000000 */
    hw_w32(EMI_CTRL_REMAP, 2u);

    (void)hw_r16(0x1FFFFFFEu);
    hw_sleep_cycles(50);
    (void)hw_r16(0x1FFFFFFEu);
    hw_sleep_cycles(50);
    hw_w16(0x1FFFFFFEu, 1);
    hw_sleep_cycles(50);
    hw_w16(0x1FFFFFFEu, 0x2B13);
    hw_sleep_cycles(50);
    (void)hw_r16(0x1FFFFFFEu);
    hw_sleep_cycles(50);
    (void)hw_r16(0x1FFFFFFEu);
    hw_sleep_cycles(50);
    hw_w16(0x1FFFFFFEu, 0);
    hw_sleep_cycles(50);
    hw_w16(0x1FFFFFFEu, 0x10);
    hw_sleep_cycles(50);

    hw_w32(EMI_CTRL_CONB, 0xA0000000u);
    hw_w32(EMI_CTRL_CONF, 0xB2024419u);
    hw_sleep_cycles(50);
    hw_w32_masked(EMI_CTRL_GENA, 0x400u, 0x400u);

    /* PSRAM -> 0x00000000, SPI -> 0x10000000 */
    hw_w32(EMI_CTRL_REMAP, 3u);
    hw_sleep_cycles(50);

    hw_w32(EMI_CTRL_RDCT, 0x20004001u);
    hw_w32(EMI_CTRL_DSRAM, 0x5111u);
    hw_w32(EMI_CTRL_IDLA, 0);
    hw_w32(EMI_CTRL_IDLB, 0);
    hw_w32(EMI_CTRL_IDLC, 0);
    hw_w32(EMI_CTRL_IDLD, 0);
    hw_w32(EMI_CTRL_IDLE, 0);
    hw_w32(EMI_CTRL_ODLA, 0);
    hw_w32(EMI_CTRL_ODLB, 0);
    hw_w32(EMI_CTRL_ODLC, 0);
    hw_w32(EMI_CTRL_ODLD, 0);
    hw_w32(EMI_CTRL_ODLE, 0);
    hw_w32(EMI_CTRL_IOA, 0x00010001u);
    hw_w32(EMI_CTRL_IOB, 0x00010001u);
    hw_sleep_cycles(50);

    /* DQ delay calibration */
    hw_w32(EMI_CTRL_DLLV, 0x300F0000u);
    while ((hw_r32(EMI_CTRL_DLLV) & 0x80u) != 0x80u) {
    }
    hw_w32(EMI_CTRL_DLLV, 0x700F0000u);
    while ((hw_r32(EMI_CTRL_DLLV) & 0x80u) != 0u) {
    }
    hw_w32(EMI_CTRL_DLLV, 0x100F0000u);

    hw_w32(EMI_CTRL_ARBA, 0x5426u);
    hw_w32(EMI_CTRL_ARBB, 0x5009u);
    hw_w32(EMI_CTRL_ARBC, 0x5051u);
}

#endif /* STAGE2_HW_INIT_H */
