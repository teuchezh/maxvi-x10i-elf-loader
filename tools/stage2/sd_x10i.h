/*
 * sd_x10i.h - read-only SD card driver for the MAXVI X10i (MT6261D, MSDC0).
 *
 * Brings up the SD1/MSDC0 controller at 0xA0130000 exactly like the proven
 * tools/stubs_src/sdtest.c: pins 31..36 -> mode 1, MSDC clock gate, card
 * supply, CMD0/CMD8/ACMD41/CMD2/CMD3/CMD7 (+CMD16 on SDSC), then single-block
 * reads with CMD17.  SDSC (byte addressing) and SDHC/SDXC (block addressing)
 * are both supported; the addressing mode comes from the CCS bit of ACMD41's
 * OCR response.
 *
 * READ-ONLY: the driver never issues CMD24/CMD25 or any other write command.
 * It also does not touch PLLs/PSRAM: the caller must have called
 * hw_set_plls() (for the timing base) and hw_enable_psram() (for the scratch
 * buffers below) first.
 *
 * Scratch buffers live in PSRAM at SD_BUF_BASE (2 KiB, fixed addresses, no
 * malloc).  Override SD_BUF_BASE with -DSD_BUF_BASE=... to relocate them
 * (must point to 2 KiB of readable/writable memory with 4-byte alignment
 * that is accessible when sd_* / fat_* are called):
 *
 *   offset  size  owner
 *   0x000   512   sd_x10i.c   sector bounce buffer (FIFO words -> caller)
 *   0x200   512   fat_ro.c    FAT sector cache (1 sector)
 *   0x400   512   fat_ro.c    directory scan buffer
 *   0x600   512   fat_ro.c    lookup / file-read scratch
 *
 * License: MIT.
 */
#ifndef SD_X10I_H
#define SD_X10I_H

#include <stdint.h>

#ifndef SD_BUF_BASE
#define SD_BUF_BASE     0x00010000u
#endif

#define SD_BUF_BOUNCE   (SD_BUF_BASE + 0x000u)
#define SD_BUF_FAT      (SD_BUF_BASE + 0x200u)
#define SD_BUF_DIR      (SD_BUF_BASE + 0x400u)
#define SD_BUF_TMP      (SD_BUF_BASE + 0x600u)

/* Return codes of sd_init() and sd_read_sector(); negative = error. */
enum {
    SD_OK         = 0,
    SD_E_ARG      = -1,
    SD_E_NOTINIT  = -2,   /* sd_read_sector() before a successful sd_init() */
    SD_E_CMD0     = -3,   /* no answer to CMD0: wrong pins / clock gate / supply */
    SD_E_NOCARD   = -4,   /* ACMD41 never reported ready: no card / no power */
    SD_E_CMD2     = -5,
    SD_E_CMD3     = -6,
    SD_E_CMD7     = -7,
    SD_E_CMD16    = -8,   /* SDSC could not set 512-byte block length */
    SD_E_CMD17    = -9,   /* CMD17 command timeout / CRC */
    SD_E_FIFO_TO  = -10,  /* data FIFO never filled */
    SD_E_DAT_TO   = -11,  /* DATSTA.DATTO */
    SD_E_DAT_CRC  = -12,  /* DATSTA.DATCRC */
    SD_E_BLK_TO   = -13   /* BLKDONE never arrived */
};

/*
 * Initialise controller + card.  Idempotent: may be called again after a
 * failure.  Returns SD_OK or a negative SD_E_* code.  On failure the caller
 * should back off a few ms and retry (card power-up) or report the code.
 */
int sd_init(void);

/*
 * Read one 512-byte sector into buf (buf must be 512 bytes, any alignment).
 * Uses CMD17 only: the argument is lba (SDHC/SDXC) or lba*512 (SDSC).
 * Safe to call repeatedly.  Returns SD_OK or a negative SD_E_* code.
 */
int sd_read_sector(uint32_t lba, void *buf);

/* Non-zero if the card was identified as SDHC/SDXC (block addressing). */
int sd_is_sdhc(void);

/* Last error code stored by sd_init()/sd_read_sector() (0 after success). */
int sd_last_error(void);

#endif /* SD_X10I_H */
