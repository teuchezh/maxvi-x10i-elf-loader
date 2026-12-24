/*
 * mv_heap.c - tiny first-fit heap allocator with coalescing (internal)
 *
 * Block layout (8-byte aligned):
 *   [ uint32_t size | uint32_t free ] [ payload ... ]
 * size counts the payload bytes only.  Payload addresses are 8-byte aligned
 * because the header is 8 bytes and the heap base is rounded up to 8.
 *
 * License: MIT.
 */
#include "mv_heap.h"

#define MV_HEAP_MAGIC   0x4D564850u /* "MVHP" */
#define MV_BLK_HDR      8u
#define MV_BLK_MIN      16u

typedef struct mv_blk {
    uint32_t size;
    uint32_t free;
} mv_blk_t;

static mv_blk_t *blk_at(uint32_t addr)
{
    return (mv_blk_t *)(uintptr_t)addr;
}

static uint32_t align_up(uint32_t v, uint32_t a)
{
    return (v + (a - 1u)) & ~(a - 1u);
}

void mv_heap_init(mv_heap_t *h, uint32_t base, uint32_t size)
{
    uint32_t start, end;
    mv_blk_t *b;

    if (h == 0) {
        return;
    }
    h->base = 0u;
    h->end = 0u;
    h->magic = 0u;
    if (size <= MV_BLK_HDR + MV_BLK_MIN || base > 0xFFFFFFFFu - size) {
        return;
    }
    start = align_up(base, 8u);
    end = (base + size) & ~7u;
    if (end <= start || end - start <= MV_BLK_HDR + MV_BLK_MIN) {
        return;
    }
    b = blk_at(start);
    b->size = end - start - MV_BLK_HDR;
    b->free = 1u;
    h->base = start;
    h->end = end;
    h->magic = MV_HEAP_MAGIC;
}

void *mv_heap_alloc(mv_heap_t *h, uint32_t bytes)
{
    uint32_t need, addr;
    mv_blk_t *b;

    if (h == 0 || h->magic != MV_HEAP_MAGIC || bytes == 0u) {
        return 0;
    }
    if (bytes > 0xFFFFFF00u) {
        return 0;
    }
    need = align_up(bytes, 8u);
    addr = h->base;
    while (addr + MV_BLK_HDR <= h->end) {
        b = blk_at(addr);
        if (b->free != 0u && b->size >= need) {
            /* Split if the remainder could hold a header plus the minimum
             * payload (keeps both parts 8-byte aligned). */
            if (b->size >= need + MV_BLK_HDR + MV_BLK_MIN) {
                mv_blk_t *rest = blk_at(addr + MV_BLK_HDR + need);
                rest->size = b->size - need - MV_BLK_HDR;
                rest->free = 1u;
                b->size = need;
            }
            b->free = 0u;
            return (void *)(uintptr_t)(addr + MV_BLK_HDR);
        }
        addr += MV_BLK_HDR + b->size;
    }
    return 0;
}

void mv_heap_free(mv_heap_t *h, void *ptr)
{
    uint32_t p, addr, prev_addr;
    mv_blk_t *b, *prev;

    if (h == 0 || h->magic != MV_HEAP_MAGIC || ptr == 0) {
        return;
    }
    p = (uint32_t)(uintptr_t)ptr;
    if (p < h->base + MV_BLK_HDR || p >= h->end) {
        return;
    }
    addr = h->base;
    prev_addr = 0u;
    prev = 0;
    while (addr + MV_BLK_HDR <= h->end) {
        b = blk_at(addr);
        if (addr + MV_BLK_HDR == p) {
            if (b->free != 0u) {
                return;                 /* double free: ignore */
            }
            b->free = 1u;
            /* Coalesce backward if the previous block is free. */
            if (prev != 0 && prev->free != 0u) {
                prev->size += MV_BLK_HDR + b->size;
                b = prev;
                addr = prev_addr;
            }
            /* Coalesce forward. */
            while (addr + MV_BLK_HDR + b->size + MV_BLK_HDR <= h->end) {
                mv_blk_t *next = blk_at(addr + MV_BLK_HDR + b->size);
                if (next->free == 0u) {
                    break;
                }
                b->size += MV_BLK_HDR + next->size;
            }
            return;
        }
        prev = b;
        prev_addr = addr;
        addr += MV_BLK_HDR + b->size;
    }
    /* Unknown pointer: ignore. */
}
