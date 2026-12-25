/*
 * fat_ro.h - read-only FAT16/FAT32 filesystem for the MAXVI X10i loader.
 *
 * Sits on top of sd_x10i (sd_init/sd_read_sector) and uses the fixed PSRAM
 * scratch buffers declared in sd_x10i.h (SD_BUF_FAT, SD_BUF_DIR, SD_BUF_TMP).
 * No dynamic allocation, no writes to the card, no FAT12 (reported as
 * FAT_E_FAT12).  VFAT long names (LFN) are decoded into fat_entry_t.long_name
 * (ASCII only, non-ASCII replaced by '?', up to 63 chars) and can be used to
 * list and to open files/directories; the 8.3 name is always available too.
 *
 * Supported layouts:
 *   - MBR partition table with a FAT16 (0x04/0x06/0x0E) or FAT32 (0x0B/0x0C)
 *     partition at any LBA;
 *   - superfloppy: BPB in sector 0 (no MBR);
 *   - volumes on any 512-byte-aligned LBA; chain-based subdirectories of any
 *     depth (path components separated by '/' or '\').
 *
 * License: MIT.
 */
#ifndef FAT_RO_H
#define FAT_RO_H

#include <stdint.h>
#include "sd_x10i.h"

/* Directory entry attributes (fat_entry_t.attr). */
#define FAT_ATTR_RO      0x01u
#define FAT_ATTR_HIDDEN  0x02u
#define FAT_ATTR_SYS     0x04u
#define FAT_ATTR_VOLID   0x08u
#define FAT_ATTR_DIR     0x10u
#define FAT_ATTR_ARCH    0x20u

#define FAT_TYPE_FAT16   16u
#define FAT_TYPE_FAT32   32u

/* Return codes; negative = error. */
enum {
    FAT_OK          = 0,
    FAT_E_ARG       = -1,   /* NULL pointer / bad argument */
    FAT_E_NOMNT     = -2,   /* fat_mount() not done or failed */
    FAT_E_SD        = -3,   /* SD init/read failed; see fat_last_detail() */
    FAT_E_NOFS      = -4,   /* sector 0 has no 0x55AA / no FAT BPB */
    FAT_E_NOPART    = -5,   /* MBR has no readable FAT16/FAT32 partition */
    FAT_E_BADBPB    = -6,   /* BPB geometry invalid or unsupported */
    FAT_E_FAT12     = -7,   /* FAT12 volume (not supported) */
    FAT_E_NOTFOUND  = -8,   /* name or component not found */
    FAT_E_NOTDIR    = -9,   /* path component is not a directory */
    FAT_E_ISDIR     = -10,  /* fat_open() on a directory */
    FAT_E_IO        = -11   /* corrupt chain / cluster out of range */
};

/* One directory entry: the 8.3 name plus the decoded VFAT long name (if any).
 * LFN records, volume labels, deleted entries, "." and ".." are filtered out
 * by the iterator. */
typedef struct {
    char     name[13];      /* "NAME.EXT", NUL-terminated (max 12 chars) */
    char     long_name[64]; /* LFN as written, NUL-terminated; "" if none */
    uint8_t  attr;          /* FAT_ATTR_* */
    uint32_t cluster;       /* first cluster (0 for empty files) */
    uint32_t size;          /* file size in bytes (0 for directories) */
} fat_entry_t;

/* Mounted volume geometry (filled by fat_mount, see fat_volume()). */
typedef struct {
    uint8_t  type;          /* FAT_TYPE_FAT16 or FAT_TYPE_FAT32 */
    uint8_t  sec_per_clus;  /* sectors per cluster (power of 2, 1..128) */
    uint8_t  spc_shift;     /* log2(sec_per_clus) */
    uint8_t  fats;          /* number of FAT copies (1 or 2) */
    uint16_t reserved;      /* reserved sectors before the first FAT */
    uint16_t root_entries;  /* FAT16 fixed root: number of 32-byte entries */
    uint32_t part_lba;      /* LBA of the volume boot sector (0 = superfloppy) */
    uint32_t fat_lba;       /* LBA of FAT #1 */
    uint32_t fat_size;      /* sectors per FAT */
    uint32_t root_lba;      /* FAT16 fixed root directory LBA (unused on FAT32) */
    uint32_t root_sectors;  /* FAT16 fixed root directory size in sectors */
    uint32_t root_clus;     /* FAT32 root directory cluster (0 on FAT16) */
    uint32_t data_lba;      /* LBA of cluster 2 */
    uint32_t total_sectors; /* volume size in sectors (from the BPB) */
    uint32_t clusters;      /* data clusters (cluster numbers 2..clusters+1) */
    uint32_t clus_bytes;    /* sec_per_clus * 512 */
} fat_vol_t;

/* Open file handle for fat_read()/fat_seek().  Treat as opaque. */
typedef struct {
    uint32_t first_clus;
    uint32_t size;
    uint32_t pos;           /* current byte offset */
    uint32_t cur_clus;      /* cluster that contains pos (cached) */
    uint32_t clus_base;     /* file byte offset of cur_clus */
    uint8_t  valid;
} fat_file_t;

/*
 * Directory callback for fat_list_dir(): return 0 to continue, non-zero to
 * stop the listing early (fat_list_dir then returns FAT_OK).
 */
typedef int (*fat_dir_cb)(const fat_entry_t *e, void *user);

/*
 * Initialise the card (sd_init) and mount the first FAT16/FAT32 volume:
 * sector 0 as a superfloppy BPB, otherwise the first FAT partition of its
 * MBR.  May be called again to remount.  Returns FAT_OK or a negative code;
 * on FAT_E_SD / FAT_E_IO fat_last_detail() holds the raw SD error code.
 */
int fat_mount(void);

/* Geometry of the mounted volume (NULL before a successful mount). */
const fat_vol_t *fat_volume(void);

/* Raw SD error code behind the last FAT_E_SD / FAT_E_IO (0 if none). */
int fat_last_detail(void);

/*
 * List a directory.  path selects the directory: "" / "/" for the root,
 * "DIR", "/DIR/SUB", "DIR\\SUB" for subdirectories (case-insensitive 8.3 or
 * long name, up to 63 chars per component).
 * Calls cb for every visible entry; entries are visited in on-disk order.
 * The callback may call fat_open()/fat_read()/fat_seek()/fat_volume() and
 * read files, but must not call fat_list_dir() (the listing buffer
 * SD_BUF_DIR is shared with nested listings).  Returns FAT_OK,
 * FAT_E_NOTFOUND (path), FAT_E_NOTDIR, FAT_E_SD, FAT_E_IO, FAT_E_NOMNT.
 */
int fat_list_dir(const char *path, fat_dir_cb cb, void *user);

/*
 * Open a file by path: "FILE.TXT", "/DIR/FILE.TXT", "DIR\\SUB\\FILE.BIN".
 * Components may be 8.3 names or VFAT long names (case-insensitive ASCII,
 * up to 63 chars each).  Directories give FAT_E_ISDIR.  Returns FAT_OK or a
 * negative code.
 */
int fat_open(const char *path, fat_file_t *f);

/*
 * Sequential read: copy up to len bytes from the current position into buf.
 * Reads are clipped to the file size.  Returns the number of bytes copied
 * (0 at end of file) or a negative code (FAT_E_SD / FAT_E_IO if nothing
 * could be read).  An error after some bytes were copied returns the count.
 */
int fat_read(fat_file_t *f, void *buf, uint32_t len);

/* Set the file position (0..size; larger values behave like EOF). */
int fat_seek(fat_file_t *f, uint32_t pos);

#endif /* FAT_RO_H */
