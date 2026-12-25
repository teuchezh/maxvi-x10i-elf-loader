/*
 * fat_ro.c - read-only FAT16/FAT32 implementation for the MAXVI X10i loader.
 *
 * Written from the Microsoft FAT32 specification (fatgen103) and the FAT16
 * rules; the only hardware dependency is sd_init()/sd_read_sector() from
 * sd_x10i.c.  Nothing here ever writes to the card.
 *
 * Buffers (see sd_x10i.h, all in PSRAM at SD_BUF_BASE):
 *   SD_BUF_FAT  512 B  cache of the last FAT sector read (1 sector)
 *   SD_BUF_DIR  512 B  directory sector being listed by fat_list_dir()
 *   SD_BUF_TMP  512 B  scratch for lookups and for file-data sector reads
 * (SD_BUF_BOUNCE belongs to the SD driver and is not touched here.)
 *
 * No malloc, no recursion, no division: all geometry maths uses shifts
 * (sector size is fixed at 512 bytes, sectors/cluster must be a power of 2)
 * so no libgcc __aeabi_uidiv is pulled into the image.
 *
 * License: MIT.
 */
#include "fat_ro.h"

static fat_vol_t g_vol;
static uint8_t  g_mounted;
static uint8_t  *const g_fat = (uint8_t *)SD_BUF_FAT;
static uint8_t  *const g_dir = (uint8_t *)SD_BUF_DIR;
static uint8_t  *const g_tmp = (uint8_t *)SD_BUF_TMP;
static uint32_t g_fat_lba;       /* LBA currently cached in g_fat */
static int      g_detail;        /* raw SD error behind FAT_E_SD / FAT_E_IO */

#define FAT_CACHE_NONE 0xFFFFFFFFu

/* ---- little-endian helpers ---------------------------------------------- */
static uint32_t le16(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* ---- BPB / MBR ----------------------------------------------------------- */
static int sig_ok(const uint8_t *b)
{
    return b[510] == 0x55u && b[511] == 0xAAu;
}

/* Plausible FAT12/16/32 boot sector?  (FAT12 is later rejected as FAT_E_FAT12.) */
static int bpb_ok(const uint8_t *b)
{
    uint32_t bps = le16(b + 11);
    uint32_t spc = b[13];
    uint32_t rsv = le16(b + 14);
    uint32_t nf = b[16];
    uint32_t fatsz = le16(b + 22) ? le16(b + 22) : le32(b + 36);
    uint32_t tot = le16(b + 19) ? le16(b + 19) : le32(b + 32);

    if (!sig_ok(b)) {
        return 0;
    }
    if (bps != 512u || spc == 0u || spc > 128u || (spc & (spc - 1u)) != 0u) {
        return 0;
    }
    if (rsv == 0u || nf < 1u || nf > 2u) {
        return 0;
    }
    if (fatsz == 0u || tot == 0u) {
        return 0;
    }
    return 1;
}

/* Is this partition type one of the FAT16/FAT32 types we understand? */
static int is_fat_part_type(uint8_t t)
{
    return t == 0x04u || t == 0x06u || t == 0x0Eu || t == 0x0Bu || t == 0x0Cu;
}

int fat_mount(void)
{
    const uint8_t *b = g_tmp;
    uint32_t part_lba = 0;
    uint32_t i;
    int r;

    g_mounted = 0;
    g_fat_lba = FAT_CACHE_NONE;
    g_detail = 0;

    r = sd_init();
    if (r != SD_OK) {
        g_detail = r;
        return FAT_E_SD;
    }
    r = sd_read_sector(0, g_tmp);
    if (r != SD_OK) {
        g_detail = r;
        return FAT_E_SD;
    }
    if (!sig_ok(b)) {
        return FAT_E_NOFS;
    }

    if (!bpb_ok(b)) {
        /* Not a bare BPB: treat sector 0 as an MBR and try each FAT entry. */
        int found = 0;

        for (i = 0; i < 4u && !found; i++) {
            const uint8_t *e = b + 446u + i * 16u;
            uint32_t lba = le32(e + 8);
            uint32_t n = le32(e + 12);

            if (!is_fat_part_type(e[4]) || lba == 0u || n == 0u) {
                continue;
            }
            r = sd_read_sector(lba, g_dir);
            if (r != SD_OK) {
                g_detail = r;
                return FAT_E_SD;
            }
            if (bpb_ok(g_dir)) {
                part_lba = lba;
                found = 1;
            }
        }
        if (!found) {
            return FAT_E_NOPART;
        }
        r = sd_read_sector(part_lba, g_tmp);
        if (r != SD_OK) {
            g_detail = r;
            return FAT_E_SD;
        }
    }

    /* Parse the volume boot sector now held in g_tmp. */
    {
        uint32_t spc = b[13];
        uint32_t rsv = le16(b + 14);
        uint32_t nf = b[16];
        uint32_t root_ent = le16(b + 17);
        uint32_t tot = le16(b + 19) ? le16(b + 19) : le32(b + 32);
        uint32_t fatsz = le16(b + 22) ? le16(b + 22) : le32(b + 36);
        uint32_t root_sec = (root_ent + 15u) >> 4;
        uint32_t first_data = rsv + nf * fatsz + root_sec;
        uint32_t clusters, shift = 0;
        uint8_t type;

        if (tot <= first_data || part_lba > 0xFFFFFFFFu - tot) {
            return FAT_E_BADBPB;
        }
        while ((1u << shift) < spc) {
            shift++;
        }
        clusters = (tot - first_data) >> shift;
        if (clusters < 4085u) {
            return FAT_E_FAT12;
        }
        if (clusters < 65525u) {
            if (root_ent == 0u) {
                return FAT_E_BADBPB;
            }
            type = FAT_TYPE_FAT16;
        } else {
            /* FAT32: root_entries must be 0, FAT size lives in the 32-bit field */
            if (root_ent != 0u || le16(b + 22) != 0u) {
                return FAT_E_BADBPB;
            }
            type = FAT_TYPE_FAT32;
        }

        g_vol.type = type;
        g_vol.sec_per_clus = (uint8_t)spc;
        g_vol.spc_shift = (uint8_t)shift;
        g_vol.fats = (uint8_t)nf;
        g_vol.reserved = (uint16_t)rsv;
        g_vol.root_entries = (uint16_t)root_ent;
        g_vol.part_lba = part_lba;
        g_vol.fat_lba = part_lba + rsv;
        g_vol.fat_size = fatsz;
        g_vol.root_lba = part_lba + rsv + nf * fatsz;
        g_vol.root_sectors = root_sec;
        g_vol.root_clus = (type == FAT_TYPE_FAT32) ? (le32(b + 44) & 0x0FFFFFFFu) : 0u;
        g_vol.data_lba = part_lba + first_data;
        g_vol.total_sectors = tot;
        g_vol.clusters = clusters;
        g_vol.clus_bytes = 512u << shift;

        if (type == FAT_TYPE_FAT32 && (g_vol.root_clus < 2u || g_vol.root_clus >= clusters + 2u)) {
            return FAT_E_BADBPB;
        }
    }

    g_mounted = 1;
    return FAT_OK;
}

const fat_vol_t *fat_volume(void)
{
    return &g_vol;
}

int fat_last_detail(void)
{
    return g_detail;
}

/* ---- FAT access ---------------------------------------------------------- */
static uint32_t clus_lba(uint32_t c)
{
    return g_vol.data_lba + (c - 2u) * g_vol.sec_per_clus;
}

/*
 * Follow the FAT chain from cluster: returns 1 and *next = next cluster,
 * 0 at the end-of-chain marker, or a negative FAT_E_* code.
 */
static int fat_get(uint32_t cluster, uint32_t *next)
{
    int is32 = (g_vol.type == FAT_TYPE_FAT32);
    uint32_t off, lba, val, end, bad;

    if (cluster < 2u || cluster >= g_vol.clusters + 2u) {
        return FAT_E_IO;
    }
    off = cluster << (is32 ? 2 : 1);
    lba = g_vol.fat_lba + (off >> 9);
    if (lba >= g_vol.fat_lba + g_vol.fat_size) {
        return FAT_E_IO;
    }
    if (lba != g_fat_lba) {
        int r = sd_read_sector(lba, g_fat);

        if (r != SD_OK) {
            g_detail = r;
            return FAT_E_SD;
        }
        g_fat_lba = lba;
    }
    if (is32) {
        val = le32(g_fat + (off & 511u)) & 0x0FFFFFFFu;
        end = 0x0FFFFFF8u;
        bad = 0x0FFFFFF7u;
    } else {
        val = le16(g_fat + (off & 511u));
        end = 0xFFF8u;
        bad = 0xFFF7u;
    }
    if (val >= end) {
        return 0;
    }
    if (val == bad || val < 2u || val >= g_vol.clusters + 2u) {
        return FAT_E_IO;
    }
    *next = val;
    return 1;
}

/* ---- directory iterator -------------------------------------------------- */
/*
 * start_clus == 0 selects the FAT16 fixed root directory; any other value is
 * the first cluster of a cluster-chain directory (always the root on FAT32).
 */
typedef struct {
    uint32_t clus;
    uint32_t sec_in_clus;
    uint32_t fixed_idx;
    uint32_t budget;        /* max sectors to visit: stops cyclic chains */
    uint8_t  fixed;
    uint8_t  eof;
} dir_iter_t;

static void dir_init(dir_iter_t *it, uint32_t start_clus)
{
    it->clus = start_clus;
    it->sec_in_clus = 0;
    it->fixed_idx = 0;
    it->fixed = (start_clus == 0u) ? 1u : 0u;
    it->eof = 0;
    it->budget = (g_vol.clusters << g_vol.spc_shift) + g_vol.root_sectors + 1u;
}

/* returns 1 and *lba = next directory sector, 0 = end of directory, <0 error */
static int dir_next(dir_iter_t *it, uint32_t *lba)
{
    if (it->eof) {
        return 0;
    }
    if (it->budget == 0u) {
        return FAT_E_IO;
    }
    it->budget--;
    if (it->fixed) {
        if (it->fixed_idx >= g_vol.root_sectors) {
            it->eof = 1;
            return 0;
        }
        *lba = g_vol.root_lba + it->fixed_idx++;
        return 1;
    }
    if (it->sec_in_clus >= g_vol.sec_per_clus) {
        uint32_t next;
        int r = fat_get(it->clus, &next);

        if (r <= 0) {
            if (r < 0) {
                return r;
            }
            it->eof = 1;
            return 0;
        }
        it->clus = next;
        it->sec_in_clus = 0;
    }
    *lba = clus_lba(it->clus) + it->sec_in_clus;
    it->sec_in_clus++;
    return 1;
}

/* ---- directory entries --------------------------------------------------- */
static char upcase(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
}

/* raw 8.3 name (11 bytes) + NT case flags (byte 12) -> "NAME.EXT" */
static void fmt_83(const uint8_t *r, char *out)
{
    int i, j, n = 0;
    int lower_base = (r[12] & 0x08u) != 0u;
    int lower_ext = (r[12] & 0x10u) != 0u;

    for (i = 7; i >= 0 && r[i] == ' '; i--) {
    }
    for (j = 0; j <= i; j++) {
        uint8_t c = r[j];

        if (j == 0 && c == 0x05u) {
            c = 0xE5u;                 /* escaped 0xE5 (Kanji lead byte) */
        }
        if (lower_base && c >= 'A' && c <= 'Z') {
            c = (uint8_t)(c + 32u);
        }
        if (c < 0x20u || c >= 0x7Fu) {
            c = '?';
        }
        out[n++] = (char)c;
    }
    for (i = 10; i >= 8 && r[i] == ' '; i--) {
    }
    if (i >= 8) {
        out[n++] = '.';
        for (j = 8; j <= i; j++) {
            uint8_t c = r[j];

            if (lower_ext && c >= 'A' && c <= 'Z') {
                c = (uint8_t)(c + 32u);
            }
            if (c < 0x20u || c >= 0x7Fu) {
                c = '?';
            }
            out[n++] = (char)c;
        }
    }
    out[n] = '\0';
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

/* ---- VFAT long file names (LFN) ------------------------------------------ */
/*
 * Small assembly buffer for one LFN chain (up to 63 chars + NUL).  It lives
 * on the stack of fat_list_dir() / lookup_in_dir() so that a callback calling
 * fat_open() cannot disturb the listing state.
 */
typedef struct {
    char    ch[64];         /* raw LFN chars, 0 where NUL/padding was */
    uint8_t active;         /* inside an LFN chain */
    uint8_t valid;          /* chain so far is consistent */
    uint8_t total;          /* ordinal of the 0x40 (last) slot */
    uint8_t expect;         /* next expected ordinal (counts down to 0) */
    uint8_t count;          /* slots accepted */
    uint8_t cksum;          /* checksum byte from the LFN slots */
} lfn_state_t;

static void lfn_reset(lfn_state_t *l)
{
    l->active = 0;
    l->valid = 0;
    l->total = 0;
    l->expect = 0;
    l->count = 0;
}

static void lfn_init(lfn_state_t *l)
{
    int i;

    for (i = 0; i < 64; i++) {
        l->ch[i] = 0;
    }
    lfn_reset(l);
    l->cksum = 0;
}

/* byte offset of the k-th UTF-16 unit (0..12) inside a 32-byte LFN slot */
static uint8_t lfn_off(int k)
{
    if (k < 5) {
        return (uint8_t)(1 + (k << 1));
    }
    if (k < 11) {
        return (uint8_t)(14 + ((k - 5) << 1));
    }
    return (uint8_t)(28 + ((k - 11) << 1));
}

/* 8-bit checksum of the raw 11-byte 8.3 name (no division/table) */
static uint8_t short_cksum(const uint8_t *r)
{
    uint8_t s = 0;
    int i;

    for (i = 0; i < 11; i++) {
        s = (uint8_t)(((s & 1u) ? 0x80u : 0u) + (s >> 1) + r[i]);
    }
    return s;
}

/* Feed one LFN slot into the chain (slots arrive last-first on disk). */
static void lfn_add(lfn_state_t *l, const uint8_t *e)
{
    uint8_t b = e[0];
    uint8_t seq = b & 0x1Fu;
    int base, k;

    if ((b & 0x40u) != 0u) {
        lfn_init(l);
        l->active = 1;
        if (seq == 0u || seq > 20u) {
            l->valid = 0;
            return;
        }
        l->total = seq;
        l->expect = seq;
        l->cksum = e[13];
        l->valid = 1;
    } else if (!l->active) {
        l->active = 1;
        l->valid = 0;
        return;
    }
    if (!l->valid || seq == 0u || seq != l->expect || e[13] != l->cksum) {
        l->valid = 0;
        return;
    }
    base = (int)(seq - 1u) * 13;
    for (k = 0; k < 13; k++) {
        uint32_t cp = le16(e + lfn_off(k));
        int pos = base + k;

        if (pos >= 63) {
            continue;
        }
        if (cp == 0u || cp == 0xFFFFu) {
            l->ch[pos] = '\0';
        } else if (cp < 0x20u || cp > 0x7Eu) {
            l->ch[pos] = '?';
        } else {
            l->ch[pos] = (char)cp;
        }
    }
    l->count++;
    l->expect = (uint8_t)(seq - 1u);
}

/* Validate a completed chain against the 8.3 slot and copy out->long_name. */
static void lfn_take(lfn_state_t *l, const uint8_t *e, fat_entry_t *out)
{
    int n = 0;

    out->long_name[0] = '\0';
    if (l->active && l->valid && l->expect == 0u && l->total != 0u &&
        l->count == l->total && l->cksum == short_cksum(e)) {
        while (n < 63 && l->ch[n] != '\0') {
            out->long_name[n] = l->ch[n];
            n++;
        }
        while (n > 0 && (out->long_name[n - 1] == ' ' || out->long_name[n - 1] == '.')) {
            n--;
        }
        out->long_name[n] = '\0';
    }
    lfn_reset(l);
}

/*
 * Decode one 32-byte directory slot: 1 = visible entry in *out, 0 = skip
 * (deleted, LFN, volume label, "." / ".."), -1 = end-of-directory marker.
 * LFN slots update *l; deleted/volume/"." slots break any pending chain.
 */
static int parse_entry(const uint8_t *e, fat_entry_t *out, lfn_state_t *l)
{
    uint8_t attr = e[11];
    uint32_t cl;

    if (e[0] == 0x00u) {
        return -1;
    }
    if (e[0] == 0xE5u) {
        lfn_reset(l);
        return 0;
    }
    if (attr == 0x0Fu) {
        lfn_add(l, e);
        return 0;
    }
    if ((attr & FAT_ATTR_VOLID) != 0u) {
        lfn_reset(l);
        return 0;
    }
    if (e[0] == '.' && (e[1] == ' ' || e[1] == '.')) {
        lfn_reset(l);
        return 0;
    }
    fmt_83(e, out->name);
    lfn_take(l, e, out);
    out->attr = attr;
    out->size = le32(e + 28);
    cl = le16(e + 26);
    if (g_vol.type == FAT_TYPE_FAT32) {
        cl |= le16(e + 20) << 16;
        cl &= 0x0FFFFFFFu;
    }
    out->cluster = cl;
    return 1;
}

static uint32_t root_start(void)
{
    return (g_vol.type == FAT_TYPE_FAT32) ? g_vol.root_clus : 0u;
}

/* ---- directory lookup ---------------------------------------------------- */
/* Uses g_tmp so it is safe inside a fat_list_dir() callback. */
static int lookup_in_dir(uint32_t dir_clus, const char *name, fat_entry_t *out)
{
    dir_iter_t it;
    lfn_state_t lfn;
    uint32_t lba;
    int r;

    dir_init(&it, dir_clus);
    lfn_init(&lfn);
    for (;;) {
        int pr;
        uint32_t i;

        r = dir_next(&it, &lba);
        if (r < 0) {
            return r;
        }
        if (r == 0) {
            break;
        }
        r = sd_read_sector(lba, g_tmp);
        if (r != SD_OK) {
            g_detail = r;
            return FAT_E_SD;
        }
        for (i = 0; i < 16u; i++) {
            pr = parse_entry(g_tmp + (i << 5), out, &lfn);
            if (pr < 0) {
                return FAT_E_NOTFOUND;
            }
            if (pr > 0 && (name_eq(out->name, name) ||
                           (out->long_name[0] != '\0' && name_eq(out->long_name, name)))) {
                return FAT_OK;
            }
        }
    }
    return FAT_E_NOTFOUND;
}

/* ---- path handling ------------------------------------------------------- */
/*
 * Extract the next path component into comp (64 bytes), upper-cased, with
 * '/' and '\' both accepted as separators.  Returns 1 = component, 0 = end
 * of path, FAT_E_NOTFOUND = component longer than 63 chars (LFN limit).
 */
static int path_next(const char **pp, char *comp)
{
    const char *p = *pp;
    int n = 0;

    while (*p == '/' || *p == '\\') {
        p++;
    }
    if (*p == '\0') {
        *pp = p;
        return 0;
    }
    while (*p != '\0' && *p != '/' && *p != '\\') {
        if (n >= 63) {
            return FAT_E_NOTFOUND;
        }
        comp[n++] = upcase(*p++);
    }
    comp[n] = '\0';
    *pp = p;
    return 1;
}

/* Resolve a directory path to its start cluster (0 = FAT16 fixed root). */
static int resolve_dir(const char *path, uint32_t *out)
{
    const char *p = path;
    uint32_t cur = root_start();

    if (path == 0) {
        return FAT_E_ARG;
    }
    for (;;) {
        char comp[64];
        fat_entry_t e;
        int r = path_next(&p, comp);

        if (r < 0) {
            return r;
        }
        if (r == 0) {
            break;
        }
        if (comp[0] == '.' && comp[1] == '\0') {
            continue;
        }
        if (comp[0] == '.' && comp[1] == '.' && comp[2] == '\0') {
            return FAT_E_NOTFOUND;     /* ".." not supported */
        }
        r = lookup_in_dir(cur, comp, &e);
        if (r < 0) {
            return r;
        }
        if ((e.attr & FAT_ATTR_DIR) == 0u) {
            return FAT_E_NOTDIR;
        }
        if (e.cluster < 2u || e.cluster >= g_vol.clusters + 2u) {
            return FAT_E_IO;
        }
        cur = e.cluster;
    }
    *out = cur;
    return FAT_OK;
}

/* ---- public: list directory --------------------------------------------- */
int fat_list_dir(const char *path, fat_dir_cb cb, void *user)
{
    uint32_t start, lba;
    dir_iter_t it;
    lfn_state_t lfn;
    int r;

    if (!g_mounted) {
        return FAT_E_NOMNT;
    }
    r = resolve_dir(path, &start);
    if (r < 0) {
        return r;
    }
    dir_init(&it, start);
    lfn_init(&lfn);
    for (;;) {
        uint32_t i;

        r = dir_next(&it, &lba);
        if (r < 0) {
            return r;
        }
        if (r == 0) {
            break;
        }
        r = sd_read_sector(lba, g_dir);
        if (r != SD_OK) {
            g_detail = r;
            return FAT_E_SD;
        }
        for (i = 0; i < 16u; i++) {
            fat_entry_t e;
            int pr = parse_entry(g_dir + (i << 5), &e, &lfn);

            if (pr < 0) {
                return FAT_OK;
            }
            if (pr > 0 && cb != 0 && cb(&e, user) != 0) {
                return FAT_OK;
            }
        }
    }
    return FAT_OK;
}

/* ---- public: open / read / seek ----------------------------------------- */
int fat_open(const char *path, fat_file_t *f)
{
    const char *p = path;
    uint32_t cur;

    if (!g_mounted) {
        return FAT_E_NOMNT;
    }
    if (path == 0 || f == 0) {
        return FAT_E_ARG;
    }
    f->valid = 0;
    cur = root_start();

    for (;;) {
        char comp[64];
        fat_entry_t e;
        const char *q;
        char peek[64];
        int r = path_next(&p, comp);

        if (r < 0) {
            return r;
        }
        if (r == 0) {
            return FAT_E_NOTFOUND;     /* empty path or trailing separators */
        }
        if (comp[0] == '.' && comp[1] == '\0') {
            continue;
        }
        if (comp[0] == '.' && comp[1] == '.' && comp[2] == '\0') {
            return FAT_E_NOTFOUND;
        }
        r = lookup_in_dir(cur, comp, &e);
        if (r < 0) {
            return r;
        }
        /* Peek: is another component following? */
        q = p;
        r = path_next(&q, peek);
        if (r < 0) {
            return r;
        }
        if (r == 0) {
            /* Final component: must be a regular file. */
            if ((e.attr & FAT_ATTR_DIR) != 0u) {
                return FAT_E_ISDIR;
            }
            if (e.size > 0u && (e.cluster < 2u || e.cluster >= g_vol.clusters + 2u)) {
                return FAT_E_IO;
            }
            f->first_clus = e.cluster;
            f->size = e.size;
            f->pos = 0;
            f->cur_clus = e.cluster;
            f->clus_base = 0;
            f->valid = 1;
            return FAT_OK;
        }
        /* Intermediate component: must be a directory. */
        if ((e.attr & FAT_ATTR_DIR) == 0u) {
            return FAT_E_NOTDIR;
        }
        if (e.cluster < 2u || e.cluster >= g_vol.clusters + 2u) {
            return FAT_E_IO;
        }
        cur = e.cluster;
    }
}

int fat_seek(fat_file_t *f, uint32_t pos)
{
    uint32_t clus_bytes = g_vol.clus_bytes;
    uint32_t steps = 0;

    if (!g_mounted) {
        return FAT_E_NOMNT;
    }
    if (f == 0 || !f->valid) {
        return FAT_E_ARG;
    }
    f->pos = pos;
    if (pos >= f->size) {
        return FAT_OK;
    }
    /*
     * Fast path: seek forward from the current cluster.  WAD loaders walk a
     * 4 MB file in ascending lump order; restarting the chain walk from the
     * first cluster for every lump made FAT32 (4 KiB clusters, ~1000 links)
     * take thousands of SD reads per seek.  Walking forward from the cached
     * cluster keeps the total chain traversal linear over the whole file.
     */
    if (pos >= f->clus_base && f->cur_clus >= 2u) {
        while ((pos - f->clus_base) >= clus_bytes) {
            uint32_t next;
            int r = fat_get(f->cur_clus, &next);

            if (r <= 0) {
                return FAT_E_IO;
            }
            f->cur_clus = next;
            f->clus_base += clus_bytes;
            if (++steps > g_vol.clusters) {
                return FAT_E_IO;
            }
        }
        return FAT_OK;
    }
    f->cur_clus = f->first_clus;
    f->clus_base = 0;
    if (f->cur_clus < 2u) {
        return FAT_E_IO;
    }
    while ((pos - f->clus_base) >= clus_bytes) {
        uint32_t next;
        int r = fat_get(f->cur_clus, &next);

        if (r <= 0) {
            return FAT_E_IO;
        }
        f->cur_clus = next;
        f->clus_base += clus_bytes;
        if (++steps > g_vol.clusters) {
            return FAT_E_IO;
        }
    }
    return FAT_OK;
}

int fat_read(fat_file_t *f, void *buf, uint32_t len)
{
    uint8_t *dst = (uint8_t *)buf;
    uint32_t total = 0;
    uint32_t clus_bytes;

    if (!g_mounted) {
        return FAT_E_NOMNT;
    }
    if (f == 0 || !f->valid || (buf == 0 && len != 0u)) {
        return FAT_E_ARG;
    }
    if (f->pos >= f->size || len == 0u) {
        return 0;
    }
    if (len > 0x7FFFFFFFu) {
        len = 0x7FFFFFFFu;
    }
    if (len > f->size - f->pos) {
        len = f->size - f->pos;
    }
    clus_bytes = g_vol.clus_bytes;

    while (len > 0u) {
        uint32_t off = f->pos - f->clus_base;
        uint32_t sec, in_sec, n, i;
        int r;

        if (off >= clus_bytes) {
            uint32_t next;

            r = fat_get(f->cur_clus, &next);
            if (r <= 0) {
                return (total > 0u) ? (int)total : FAT_E_IO;
            }
            f->cur_clus = next;
            f->clus_base += clus_bytes;
            continue;
        }
        sec = off >> 9;
        in_sec = off & 511u;
        n = 512u - in_sec;
        if (n > len) {
            n = len;
        }
        r = sd_read_sector(clus_lba(f->cur_clus) + sec, g_tmp);
        if (r != SD_OK) {
            g_detail = r;
            return (total > 0u) ? (int)total : FAT_E_SD;
        }
        for (i = 0; i < n; i++) {
            dst[total + i] = g_tmp[in_sec + i];
        }
        total += n;
        f->pos += n;
        len -= n;
    }
    return (int)total;
}
