/*
 * mv_elf.c - ELF32 ARM validation for the MAXVI X10i ELF Loader
 *
 * License: MIT (see LICENSE).
 * Freestanding: no libc, no dynamic allocation, no relocations.
 */
#include "mv_loader.h"

/* ------------------------------------------------------------------ */
/* Minimal ELF32 definitions (little-endian host assumed on ARM EABI)  */
/* ------------------------------------------------------------------ */
#define ELF_EI_CLASS     4
#define ELF_EI_DATA      5
#define ELF_EI_VERSION   6
#define ELFCLASS32       1
#define ELFDATA2LSB      1
#define EV_CURRENT       1
#define ET_EXEC          2
#define EM_ARM           40
#define PT_LOAD          1
#define PT_DYNAMIC       2
#define PF_X             1
#define PF_W             2
#define PF_R             4

typedef struct {
    uint8_t  e_ident[16];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint32_t e_entry;
    uint32_t e_phoff;
    uint32_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} elf32_ehdr_t;

typedef struct {
    uint32_t p_type;
    uint32_t p_offset;
    uint32_t p_vaddr;
    uint32_t p_paddr;
    uint32_t p_filesz;
    uint32_t p_memsz;
    uint32_t p_flags;
    uint32_t p_align;
} elf32_phdr_t;

#define ELF32_EHDR_SIZE 52u
#define ELF32_PHDR_SIZE 32u

/* Read little-endian fields from a possibly unaligned byte buffer. */
static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int32_t fail(mv_load_report_t *r, int32_t code)
{
    if (r != 0) {
        r->code = code;
    }
    return code;
}

const char *mv_loader_strerror(int32_t code)
{
    switch (code) {
    case MV_OK:              return "ok";
    case MV_E_NULL:          return "null argument";
    case MV_E_TOO_SMALL:     return "image too small for ELF header/segments";
    case MV_E_MAGIC:         return "not an ELF file (bad magic)";
    case MV_E_CLASS:         return "not ELFCLASS32";
    case MV_E_DATA:          return "not little-endian ELF";
    case MV_E_VERSION:       return "unsupported ELF version";
    case MV_E_MACHINE:       return "not EM_ARM";
    case MV_E_TYPE:          return "not ET_EXEC (ET_DYN/PIE not supported)";
    case MV_E_PHDR:          return "bad program header table";
    case MV_E_NO_LOAD:       return "no PT_LOAD segments";
    case MV_E_TOO_MANY_SEGS: return "too many PT_LOAD segments";
    case MV_E_SEG_HDR:       return "invalid PT_LOAD file/memory sizes";
    case MV_E_ALIGN:         return "misaligned segment or unsupported p_align";
    case MV_E_BOUNDS:        return "segment outside allowed RAM window";
    case MV_E_OVERLAP:       return "overlapping PT_LOAD segments";
    case MV_E_WX:            return "segment is both writable and executable";
    case MV_E_FLAGS:         return "PT_LOAD without access flags";
    case MV_E_DYNAMIC:       return "PT_DYNAMIC present (no dynamic linking yet)";
    case MV_E_ENTRY:         return "entry point not in an executable segment";
    case MV_E_CONFIG:        return "invalid execution configuration";
    case MV_E_TOO_BIG:       return "image does not fit the window";
    case MV_E_LOAD_RANGE:    return "image buffer overlaps the target window";
    default:                 return "unknown error";
    }
}

/* Range helpers: all avoid 32-bit overflow. */
static int range_within(uint32_t addr, uint32_t len, uint32_t base, uint32_t size)
{
    uint32_t end = base + size;         /* caller checked base+size fits  */
    uint32_t limit;

    if (len == 0u) {
        return 1;
    }
    if (addr < base || addr > end) {
        return 0;
    }
    limit = end - addr;
    return len <= limit;
}

static int ranges_overlap(uint32_t a, uint32_t alen, uint32_t b, uint32_t blen)
{
    uint32_t aend, bend;

    if (alen == 0u || blen == 0u) {
        return 0;
    }
    aend = a + alen;    /* caller guarantees no overflow for validated data */
    bend = b + blen;
    return (a < bend) && (b < aend);
}

static int is_pow2(uint32_t v)
{
    return v != 0u && (v & (v - 1u)) == 0u;
}

int32_t mv_loader_validate(const void *image, uint32_t image_size,
                           uint32_t region_base, uint32_t region_size,
                           mv_load_report_t *report)
{
    const uint8_t *img = (const uint8_t *)image;
    mv_load_report_t local;
    mv_load_report_t *r = (report != 0) ? report : &local;
    uint32_t i;
    uint32_t phoff, phnum, entry, entry_off;
    uint32_t region_end;
    uint32_t min_vaddr = 0xFFFFFFFFu, max_vaddr = 0u, total = 0u;
    uint8_t isa;
    int found_entry = 0;

    if (r != 0) {
        r->code = MV_OK;
        r->entry_raw = 0u;
        r->entry = 0u;
        r->entry_isa = MV_ISA_ARM;
        r->segment_count = 0u;
        r->total_memsz = 0u;
        r->min_vaddr = 0u;
        r->max_vaddr = 0u;
    }

    if (image == 0 || r == 0) {
        return fail(r, MV_E_NULL);
    }

    /* Window base + size must not wrap around 4 GiB. */
    if (region_size == 0u || region_base > 0xFFFFFFFFu - region_size) {
        return fail(r, MV_E_CONFIG);
    }
    region_end = region_base + region_size;

    /* The source buffer must not overlap the target window, otherwise
     * copying one segment could corrupt the not-yet-copied image. */
    {
        uintptr_t src = (uintptr_t)image;
        if (image_size != 0u && src < (uintptr_t)region_end &&
            (uintptr_t)region_base < src + (uintptr_t)image_size) {
            return fail(r, MV_E_LOAD_RANGE);
        }
    }

    if (image_size < ELF32_EHDR_SIZE) {
        return fail(r, MV_E_TOO_SMALL);
    }

    /* --- ELF header ------------------------------------------------ */
    if (!(img[0] == 0x7Fu && img[1] == 'E' && img[2] == 'L' && img[3] == 'F')) {
        return fail(r, MV_E_MAGIC);
    }
    if (img[ELF_EI_CLASS] != ELFCLASS32) {
        return fail(r, MV_E_CLASS);
    }
    if (img[ELF_EI_DATA] != ELFDATA2LSB) {
        return fail(r, MV_E_DATA);
    }
    if (img[ELF_EI_VERSION] != EV_CURRENT ||
        rd32(img + 20) != EV_CURRENT) {
        return fail(r, MV_E_VERSION);
    }
    if (rd16(img + 16) != ET_EXEC) {
        return fail(r, MV_E_TYPE);
    }
    if (rd16(img + 18) != EM_ARM) {
        return fail(r, MV_E_MACHINE);
    }

    /* e_ident[EI_OSABI], e_flags (EABI version) are accepted as-is: the
     * ARM EABI version is encoded in e_flags, and both EABI1..5 images use
     * the same AAPCS calling convention. */

    entry = rd32(img + 24);
    phoff = rd32(img + 28);

    /* --- Program header table -------------------------------------- */
    if (rd16(img + 40) != ELF32_EHDR_SIZE) {     /* e_ehsize  */
        return fail(r, MV_E_PHDR);
    }
    if (rd16(img + 42) != ELF32_PHDR_SIZE) {     /* e_phentsize */
        return fail(r, MV_E_PHDR);
    }
    phnum = rd16(img + 44);                      /* e_phnum   */
    if (phnum == 0u || phnum == 0xFFFFu) {
        return fail(r, MV_E_PHDR);
    }
    if (phoff < ELF32_EHDR_SIZE || phoff > image_size) {
        return fail(r, MV_E_PHDR);
    }
    /* phnum * 32 > image_size - phoff  (multiplication avoids __udivsi3) */
    if ((uint64_t)phnum * (uint64_t)ELF32_PHDR_SIZE > (uint64_t)(image_size - phoff)) {
        return fail(r, MV_E_TOO_SMALL);
    }

    /* --- First pass: count/collect PT_LOAD, reject PT_DYNAMIC ------- */
    for (i = 0; i < phnum; i++) {
        const uint8_t *ph = img + phoff + i * ELF32_PHDR_SIZE;
        uint32_t p_type = rd32(ph + 0);
        uint32_t p_offset, p_vaddr, p_filesz, p_memsz, p_flags, p_align;
        uint32_t j;

        if (p_type == PT_DYNAMIC) {
            return fail(r, MV_E_DYNAMIC);
        }
        if (p_type != PT_LOAD) {
            continue;
        }

        p_offset = rd32(ph + 4);
        p_vaddr  = rd32(ph + 8);
        p_filesz = rd32(ph + 16);
        p_memsz  = rd32(ph + 20);
        p_flags  = rd32(ph + 24);
        p_align  = rd32(ph + 28);

        if (r->segment_count >= MV_LOAD_MAX_SEGMENTS) {
            return fail(r, MV_E_TOO_MANY_SEGS);
        }

        /* Sizes and file range. */
        if (p_memsz == 0u || p_filesz > p_memsz) {
            return fail(r, MV_E_SEG_HDR);
        }
        if (p_offset > image_size || p_filesz > image_size - p_offset) {
            return fail(r, MV_E_SEG_HDR);
        }

        /* Flags: at least one of R/W/X, and never W+X. */
        if ((p_flags & (PF_R | PF_W | PF_X)) == 0u) {
            return fail(r, MV_E_FLAGS);
        }
        if ((p_flags & PF_W) != 0u && (p_flags & PF_X) != 0u) {
            return fail(r, MV_E_WX);
        }

        /* Alignment: ARM instructions are 4-byte aligned; p_vaddr must be
         * word aligned.  If p_align > 1 it must be a power of two and
         * p_vaddr == p_offset (mod p_align). */
        if ((p_vaddr & 3u) != 0u) {
            return fail(r, MV_E_ALIGN);
        }
        if (p_align > 1u) {
            if (!is_pow2(p_align)) {
                return fail(r, MV_E_ALIGN);
            }
            /* p_align is a power of two here, so % becomes a mask (no libgcc) */
            if ((p_vaddr & (p_align - 1u)) != (p_offset & (p_align - 1u))) {
                return fail(r, MV_E_ALIGN);
            }
        }

        /* Entire memory range must lie inside the configured RAM window. */
        if (!range_within(p_vaddr, p_memsz, region_base, region_size)) {
            return fail(r, MV_E_BOUNDS);
        }

        /* No two PT_LOAD memory ranges may overlap. */
        for (j = 0; j < r->segment_count; j++) {
            if (ranges_overlap(p_vaddr, p_memsz,
                               r->seg[j].vaddr, r->seg[j].memsz)) {
                return fail(r, MV_E_OVERLAP);
            }
        }

        if (total > 0xFFFFFFFFu - p_memsz) {
            return fail(r, MV_E_TOO_BIG);
        }
        total += p_memsz;

        r->seg[r->segment_count].vaddr  = p_vaddr;
        r->seg[r->segment_count].memsz  = p_memsz;
        r->seg[r->segment_count].filesz = p_filesz;
        r->seg[r->segment_count].offset = p_offset;
        r->seg[r->segment_count].flags  = p_flags & (PF_R | PF_W | PF_X);
        r->segment_count++;

        if (p_vaddr < min_vaddr) {
            min_vaddr = p_vaddr;
        }
        if (p_vaddr + p_memsz > max_vaddr) {
            max_vaddr = p_vaddr + p_memsz;
        }
        if (p_vaddr < region_base) {
            return fail(r, MV_E_BOUNDS);
        }
    }

    if (r->segment_count == 0u) {
        return fail(r, MV_E_NO_LOAD);
    }

    /* --- Entry point ------------------------------------------------ */
    isa = (uint8_t)(entry & 1u);
    entry_off = entry & ~1u;
    if (isa == MV_ISA_ARM && (entry_off & 3u) != 0u) {
        return fail(r, MV_E_ENTRY);
    }
    for (i = 0; i < r->segment_count; i++) {
        const mv_seg_info_t *s = &r->seg[i];
        /* Entry must be inside the initialised part of an executable
         * segment: never in BSS and never outside p_filesz. */
        if ((s->flags & PF_X) != 0u &&
            entry_off >= s->vaddr &&
            entry_off - s->vaddr < s->filesz) {
            found_entry = 1;
            break;
        }
    }
    if (!found_entry) {
        return fail(r, MV_E_ENTRY);
    }

    r->entry_raw = entry;
    r->entry = entry_off;
    r->entry_isa = isa;
    r->total_memsz = total;
    r->min_vaddr = min_vaddr;
    r->max_vaddr = max_vaddr;
    return MV_OK;
}
