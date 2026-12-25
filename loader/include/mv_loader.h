/*
 * mv_loader.h - MAXVI X10i ELF Loader v0.1 public interface
 *
 * License: MIT (see LICENSE).
 *
 * The loader is a freestanding C99 component.  It validates an ELF32
 * little-endian EM_ARM ET_EXEC image, copies PT_LOAD segments into an
 * allowed RAM window, zeroes BSS, fills the application ABI table, calls the
 * entry point on a separate application stack and regains control either
 * when the entry returns or when the application calls api->app_exit().
 *
 * No dynamic linking, no relocations: PT_DYNAMIC images are rejected.
 */
#ifndef MV_LOADER_H
#define MV_LOADER_H

#include <stdint.h>
#include <stddef.h>

#include "maxvi_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MV_LOAD_MAX_SEGMENTS 8

/* Return codes.  Loader errors are negative; application exit codes may be
 * any int32_t the application passes to app_exit() / returns from entry. */
enum mv_err {
    MV_OK              =  0,
    MV_E_NULL          = -1,  /* NULL image/report/config                 */
    MV_E_TOO_SMALL     = -2,  /* image smaller than ELF header + phdrs    */
    MV_E_MAGIC         = -3,  /* not "\x7fELF"                            */
    MV_E_CLASS         = -4,  /* not ELFCLASS32                           */
    MV_E_DATA          = -5,  /* not ELFDATA2LSB                          */
    MV_E_VERSION       = -6,  /* e_ident[EI_VERSION] / e_version wrong    */
    MV_E_MACHINE       = -7,  /* e_machine != EM_ARM (40)                 */
    MV_E_TYPE          = -8,  /* e_type != ET_EXEC (no ET_DYN support)    */
    MV_E_PHDR          = -9,  /* bad e_phentsize/e_phnum or table range   */
    MV_E_NO_LOAD       = -10, /* no PT_LOAD segments                      */
    MV_E_TOO_MANY_SEGS = -11, /* more than MV_LOAD_MAX_SEGMENTS PT_LOAD   */
    MV_E_SEG_HDR       = -12, /* p_offset/p_filesz/p_memsz invalid        */
    MV_E_ALIGN         = -13, /* p_vaddr/p_offset misaligned or vaddr %4  */
    MV_E_BOUNDS        = -14, /* segment outside the allowed RAM window   */
    MV_E_OVERLAP       = -15, /* two PT_LOAD memory ranges overlap        */
    MV_E_WX            = -16, /* segment is both writable and executable  */
    MV_E_FLAGS         = -17, /* PT_LOAD with no access flags             */
    MV_E_DYNAMIC       = -18, /* PT_DYNAMIC present (not supported yet)   */
    MV_E_ENTRY         = -19, /* entry outside an executable PT_LOAD      */
    MV_E_CONFIG        = -20, /* bad exec config (stack/heap/region)      */
    MV_E_TOO_BIG       = -21, /* total memory span exceeds region         */
    MV_E_LOAD_RANGE    = -22  /* load buffer range check failed           */
};

#define MV_ISA_ARM   0u
#define MV_ISA_THUMB 1u

/* One validated PT_LOAD segment. */
typedef struct mv_seg_info {
    uint32_t vaddr;
    uint32_t memsz;
    uint32_t filesz;
    uint32_t offset;
    uint32_t flags;      /* PF_X=1, PF_W=2, PF_R=4 */
} mv_seg_info_t;

/* Filled by mv_loader_validate() and by mv_loader_exec(). */
typedef struct mv_load_report {
    int32_t  code;                       /* MV_OK or negative error       */
    uint32_t entry_raw;                  /* e_entry as in the ELF         */
    uint32_t entry;                      /* entry & ~1                    */
    uint32_t entry_isa;                  /* MV_ISA_ARM / MV_ISA_THUMB     */
    uint32_t segment_count;
    uint32_t total_memsz;                /* sum of p_memsz                */
    uint32_t min_vaddr;
    uint32_t max_vaddr;                  /* exclusive                     */
    mv_seg_info_t seg[MV_LOAD_MAX_SEGMENTS];
} mv_load_report_t;

/*
 * Platform hooks implemented by the phone port (or by the emulator test
 * harness).  lcd_width, lcd_height, lcd_fill_rect, key_poll, millis and
 * delay_ms are required.  File hooks are required if the application uses
 * the file API; NULL hooks make the corresponding API return an error.
 */
typedef struct mv_platform {
    void *user;

    int32_t  (*lcd_width)(void *user);
    int32_t  (*lcd_height)(void *user);
    void     (*lcd_fill_rect)(void *user, int32_t x, int32_t y,
                              int32_t w, int32_t h, uint16_t color);
    int32_t  (*key_poll)(void *user);
    uint32_t (*millis)(void *user);
    void     (*delay_ms)(void *user, uint32_t ms);

    int32_t  (*file_open)(void *user, const char *path, uint32_t flags);
    int32_t  (*file_read)(void *user, int32_t fd, void *buf, uint32_t len);
    int32_t  (*file_write)(void *user, int32_t fd, const void *buf, uint32_t len);
    int32_t  (*file_seek)(void *user, int32_t fd, int32_t offset, uint32_t whence);
    int32_t  (*file_close)(void *user, int32_t fd);

    void     (*debug_write)(void *user, const char *text, uint32_t len);
    void     (*icache_invalidate)(void *user);   /* optional               */
    void     (*lcd_flush)(void *user);           /* optional (v1.1)        */
    uint16_t *(*lcd_framebuffer)(void *user);    /* optional (v1.2)        */
    void     (*lcd_show_indexed)(void *user, const uint8_t *src,
                                 const uint16_t *pal565,
                                 int32_t src_w, int32_t src_h); /* optional (v1.3) */
} mv_platform_t;

/*
 * Execution configuration.
 *   load_base/load_size : the only RAM window PT_LOAD segments may occupy.
 *   stack_base/stack_size: application stack (not part of the load window).
 *   heap_base/heap_size : application heap managed by the loader allocator
 *                         (may be zero to disable mem_alloc).
 */
typedef struct mv_exec_config {
    uint32_t load_base;
    uint32_t load_size;
    uint32_t stack_base;
    uint32_t stack_size;
    uint32_t heap_base;
    uint32_t heap_size;
    const mv_platform_t *platform;
} mv_exec_config_t;

/*
 * Validate only: performs every header, range, overlap, W^X and entry check
 * without touching application memory.  report may be NULL.  Returns MV_OK
 * or a negative mv_err.  On failure report->code holds the error and
 * report->seg[] entries up to segment_count are those already validated.
 */
int32_t mv_loader_validate(const void *image, uint32_t image_size,
                           uint32_t region_base, uint32_t region_size,
                           mv_load_report_t *report);

/*
 * Validate, load (copy p_filesz bytes, zero [p_filesz, p_memsz)), sync
 * caches, initialise heap and ABI, call the entry point, and return the
 * application's exit code (as passed to app_exit() or returned by entry).
 * Negative values mean the loader itself failed before calling the entry.
 * The image buffer may live in the same region as the target only if it does
 * not overlap any segment (otherwise validate returns MV_E_LOAD_RANGE).
 */
int32_t mv_loader_exec(const void *image, uint32_t image_size,
                       const mv_exec_config_t *cfg,
                       mv_load_report_t *report);

const char *mv_loader_strerror(int32_t code);

#ifdef __cplusplus
}
#endif

#endif /* MV_LOADER_H */
