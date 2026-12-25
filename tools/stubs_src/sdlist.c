/*
 * sdlist.c - stage2 test: read-only SD + FAT16/FAT32 listing on MAXVI X10i.
 *
 * Brings up PLLs + PSRAM (hw_init.h), mounts the card with fat_mount()
 * (sd_x10i.c: MSDC0 at 0xA0130000, read-only commands only) and fat_ro.c,
 * prints the volume geometry and the root directory (8.3 names, size,
 * attributes, first cluster), then reads and dumps the first bytes of one
 * file (TEST.TXT if present, else the first *.TXT, else *.ELF, else the
 * first regular file).  If a subdirectory exists, its first entries are
 * listed too.
 *
 * Driver/FAT scratch buffers live in PSRAM at 0x00010000..0x000107FF; the
 * image itself stays in SRAM (0x70006800.., stack top 0x70009FF0).
 *
 * Output goes through the BootROM USB write/flush functions; the host must
 * read while the test runs (ram_boot.py does).  Ends with the usual
 * watchdog soft reset (0xA003001C = 0x1209).
 *
 * License: MIT.
 */
#include <stdint.h>
#include "hw_init.h"
#include "sd_x10i.h"
#include "fat_ro.h"

#define BROM_USB_WRITE  0xFFF00B7Fu
#define BROM_USB_FLUSH  0xFFF01CB1u
#define WDT_TIMER       0xA003001Cu

#define MAX_ROOT_LINES  40
#define MAX_SUB_LINES   12
#define DEMO_LEN        64

/* ---- output through BootROM USB ---------------------------------------- */
typedef int (*brom_write_t)(const char *data, int bytes, int timeout);
typedef void (*brom_flush_t)(void);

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
    int n = slen(s);

    if (n > 0) {
        ((brom_write_t)BROM_USB_WRITE)(s, n, 0);
        ((brom_flush_t)BROM_USB_FLUSH)();
    }
}

static void out_ch(char c)
{
    ((brom_write_t)BROM_USB_WRITE)(&c, 1, 0);
    ((brom_flush_t)BROM_USB_FLUSH)();
}

/* hex digits are computed arithmetically (no lookup table to truncate) */
static void out_hex8(uint32_t v)
{
    uint32_t nib = v & 0xFu;

    out_ch((char)((nib < 10u) ? ('0' + nib) : ('a' + (nib - 10u))));
}

static void out_hex32(uint32_t v)
{
    int i;

    out_str("0x");
    for (i = 0; i < 8; i++) {
        out_hex8(v >> (28 - 4 * i));
    }
}

static void out_dec(uint32_t v)
{
    char buf[11];
    int i = 10;

    buf[i] = '\0';
    do {
        /* repeated subtraction: keeps libgcc's __udivsi3 (~240 bytes) out */
        volatile uint32_t r = v;
        uint32_t q = 0;

        while (r >= 10u) {
            r -= 10u;
            q++;
        }
        buf[--i] = (char)('0' + (uint32_t)r);
        v = q;
    } while (v != 0u && i > 0);
    out_str(&buf[i]);
}

/* ---- small text helpers -------------------------------------------------- */
static char upcase(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
}

static int name_eq(const char *a, const char *b)
{
    for (;;) {
        char ca = upcase(*a++);
        char cb = upcase(*b++);

        if (ca != cb) {
            return 0;
        }
        if (ca == '\0') {
            return 1;
        }
    }
}

/* does s end with the given (upper-case) suffix? case-insensitive */
static int ends_with(const char *s, const char *suffix)
{
    int ns = slen(s);
    int nx = slen(suffix);

    if (ns < nx) {
        return 0;
    }
    return name_eq(s + (ns - nx), suffix);
}

static void out_name(const char *name)
{
    int i, n = slen(name);

    out_str(name);
    for (i = n; i < 12; i++) {
        out_ch(' ');
    }
}

static void out_hex_dump(const uint8_t *b, uint32_t n)
{
    uint32_t i;

    for (i = 0; i < n; i++) {
        if ((i & 15u) == 0u) {
            out_str("\r\n[sdlist]   ");
            if (i < 16u) {
                out_ch('0');
            }
            out_hex8(i >> 4);
            out_hex8(i);
            out_str(":");
        }
        out_ch(' ');
        out_hex8(b[i] >> 4);
        out_hex8(b[i]);
    }
    out_str("\r\n");
}

static void out_text(const uint8_t *b, uint32_t n)
{
    uint32_t i;

    out_str("[sdlist]   text: \"");
    for (i = 0; i < n; i++) {
        uint8_t c = b[i];

        if (c == '\r' || c == '\n' || c == '\t') {
            c = ' ';
        }
        out_ch((c >= 32u && c < 127u) ? (char)c : '.');
    }
    out_str("\"\r\n");
}

/* ---- reset --------------------------------------------------------------- */
static void do_reset(void)
{
    volatile uint32_t spin;

    out_str("[sdlist] resetting via 0xA003001C=0x1209 ...\r\n");
    for (spin = 0; spin < 0x04000000u; spin++) {
    }
    *(volatile uint32_t *)WDT_TIMER = 0x1209u;
    for (;;) {
    }
}

static void fail(int rc)
{
    out_str("[sdlist] FAIL rc=-");
    out_dec((uint32_t)(-rc));
    out_str(" (");
    switch (rc) {
    case FAT_E_ARG:      out_str("bad argument"); break;
    case FAT_E_NOMNT:    out_str("not mounted"); break;
    case FAT_E_SD:       out_str("SD error, sd_err="); out_dec((uint32_t)(-fat_last_detail())); break;
    case FAT_E_NOFS:     out_str("no FAT boot signature in sector 0"); break;
    case FAT_E_NOPART:   out_str("no FAT16/FAT32 partition in MBR"); break;
    case FAT_E_BADBPB:   out_str("invalid/unsupported BPB"); break;
    case FAT_E_FAT12:    out_str("FAT12 volume (not supported)"); break;
    case FAT_E_NOTFOUND: out_str("not found"); break;
    case FAT_E_NOTDIR:   out_str("not a directory"); break;
    case FAT_E_ISDIR:    out_str("is a directory"); break;
    case FAT_E_IO:       out_str("I/O error (bad cluster chain)"); break;
    default:             out_str("unknown"); break;
    }
    out_str(")\r\n[sdlist] hint: is the microSD card inserted? see docs/sd-fat.md\r\n");
    do_reset();
}

/* ---- directory callbacks ------------------------------------------------- */
static int g_root_shown, g_root_trunc;
static int g_dir_shown;
static int g_pick_prio;          /* -1 = no file yet; 3 = TEST.TXT, 2 = *.TXT, 1 = *.ELF, 0 = other */
static char g_pick[13];
static char g_first_dir[13];

static void out_entry(const fat_entry_t *e)
{
    out_str("[sdlist]  ");
    out_name(e->name);
    out_str(" attr=0x");
    out_hex8(e->attr >> 4);
    out_hex8(e->attr);
    out_str(" clus=");
    out_dec(e->cluster);
    if ((e->attr & FAT_ATTR_DIR) != 0u) {
        out_str(" <DIR>\r\n");
    } else {
        out_str(" size=");
        out_dec(e->size);
        out_str("\r\n");
    }
}

static int root_cb(const fat_entry_t *e, void *user)
{
    int prio = 0;

    (void)user;
    if (g_root_shown >= MAX_ROOT_LINES) {
        g_root_trunc = 1;
        return 1;
    }
    g_root_shown++;
    out_entry(e);

    if ((e->attr & FAT_ATTR_DIR) != 0u) {
        if (g_first_dir[0] == '\0' && e->cluster >= 2u) {
            for (prio = 0; prio < 13 && e->name[prio] != '\0'; prio++) {
                g_first_dir[prio] = e->name[prio];
            }
            g_first_dir[prio] = '\0';
        }
        return 0;
    }
    if (name_eq(e->name, "TEST.TXT")) {
        prio = 3;
    } else if (ends_with(e->name, ".TXT")) {
        prio = 2;
    } else if (ends_with(e->name, ".ELF")) {
        prio = 1;
    }
    if (prio > g_pick_prio) {
        int i;

        for (i = 0; i < 13 && e->name[i] != '\0'; i++) {
            g_pick[i] = e->name[i];
        }
        g_pick[i] = '\0';
        g_pick_prio = prio;
    }
    return 0;
}

static int sub_cb(const fat_entry_t *e, void *user)
{
    (void)user;
    if (g_dir_shown >= MAX_SUB_LINES) {
        return 1;
    }
    g_dir_shown++;
    out_entry(e);
    return 0;
}

/* ---- main ---------------------------------------------------------------- */
static void print_geometry(const fat_vol_t *v)
{
    out_str("[sdlist] vol: type=FAT");
    out_dec(v->type);
    out_str(" part_lba=");
    out_dec(v->part_lba);
    out_str(" bytes/sec=512 sec/clus=");
    out_dec(v->sec_per_clus);
    out_str(" reserved=");
    out_dec(v->reserved);
    out_str(" fats=");
    out_dec(v->fats);
    out_str("\r\n[sdlist]      total=");
    out_dec(v->total_sectors);
    out_str(" fat_lba=");
    out_dec(v->fat_lba);
    out_str(" fat_size=");
    out_dec(v->fat_size);
    out_str(" root_lba=");
    out_dec(v->root_lba);
    out_str(" root_clus=");
    out_dec(v->root_clus);
    out_str("\r\n[sdlist]      data_lba=");
    out_dec(v->data_lba);
    out_str(" clusters=");
    out_dec(v->clusters);
    out_str(" clus_bytes=");
    out_dec(v->clus_bytes);
    out_str("\r\n");
}

static void demo_file(void)
{
    fat_file_t f;
    uint8_t buf[DEMO_LEN];
    int r, n;

    if (g_pick[0] == '\0') {
        out_str("[sdlist] no regular file in the root directory to demo-read\r\n");
        return;
    }
    r = fat_open(g_pick, &f);
    if (r != FAT_OK) {
        out_str("[sdlist] FAIL fat_open(");
        out_str(g_pick);
        out_str(") rc=-");
        out_dec((uint32_t)(-r));
        out_str("\r\n");
        fail(r);
    }
    n = fat_read(&f, buf, (uint32_t)sizeof(buf));
    out_str("[sdlist] read ");
    out_str(g_pick);
    out_str(" size=");
    out_dec(f.size);
    out_str(" first=");
    if (n < 0) {
        out_str("ERR rc=-");
        out_dec((uint32_t)(-n));
        out_str("\r\n");
        fail(n);
    }
    out_dec((uint32_t)n);
    out_str(":");
    out_hex_dump(buf, (uint32_t)n);
    out_text(buf, (uint32_t)n);
}

void stage2_main(void)
{
    const fat_vol_t *v;
    volatile uint32_t spin;
    int r, attempt;

    out_str("\r\n[sdlist] MAXVI X10i SD + FAT read-only lister\r\n");
    out_str("[sdlist] hw_set_plls + hw_enable_psram (buffers @");
    out_hex32(SD_BUF_BASE);
    out_str(") ...\r\n");
    hw_set_plls();
    hw_enable_psram();
    out_str("[sdlist] fat_mount() (sd_init: pins 31..36, CMD0/8/41/2/3/7/16) ...\r\n");
    for (attempt = 1; attempt <= 3; attempt++) {
        r = fat_mount();
        if (r != FAT_E_SD) {
            break;
        }
        /* controller/card not ready yet: brief pause, then re-init the card */
        out_str("[sdlist] SD attempt ");
        out_dec((uint32_t)attempt);
        out_str(" failed, sd_err=-");
        out_dec((uint32_t)(-fat_last_detail()));
        out_str("\r\n");
        if (attempt < 3) {
            for (spin = 0; spin < 0x00800000u; spin++) {
            }
        }
    }
    if (r != FAT_OK) {
        fail(r);
    }
    v = fat_volume();
    out_str("[sdlist] sd ok, CCS=");
    out_dec((uint32_t)sd_is_sdhc());
    out_str(sd_is_sdhc() ? " (SDHC/SDXC block addressing)\r\n" : " (SDSC byte addressing)\r\n");
    print_geometry(v);

    g_pick_prio = -1;
    out_str("[sdlist] root directory");
    if (v->type == FAT_TYPE_FAT32) {
        out_str(" (start clus ");
        out_dec(v->root_clus);
        out_str(")");
    }
    out_str(":\r\n");
    r = fat_list_dir("/", root_cb, 0);
    if (r != FAT_OK) {
        out_str("[sdlist] FAIL fat_list_dir(\"/\") rc=-");
        out_dec((uint32_t)(-r));
        out_str("\r\n");
        fail(r);
    }
    if (g_root_trunc) {
        out_str("[sdlist]  ... more entries not shown (limit ");
        out_dec(MAX_ROOT_LINES);
        out_str(")\r\n");
    } else if (g_root_shown == 0) {
        out_str("[sdlist]  (empty root directory)\r\n");
    }

    demo_file();

    if (g_first_dir[0] != '\0') {
        out_str("[sdlist] subdir ");
        out_str(g_first_dir);
        out_str(":\r\n");
        r = fat_list_dir(g_first_dir, sub_cb, 0);
        if (r != FAT_OK) {
            out_str("[sdlist] FAIL fat_list_dir(");
            out_str(g_first_dir);
            out_str(") rc=-");
            out_dec((uint32_t)(-r));
            out_str("\r\n");
            fail(r);
        }
        if (g_dir_shown == 0) {
            out_str("[sdlist]  (empty directory)\r\n");
        }
        if (g_dir_shown >= MAX_SUB_LINES) {
            out_str("[sdlist]  ... more entries not shown (limit ");
            out_dec(MAX_SUB_LINES);
            out_str(")\r\n");
        }
    }

    out_str("[sdlist] SD+FAT OK\r\n");
    do_reset();
}
