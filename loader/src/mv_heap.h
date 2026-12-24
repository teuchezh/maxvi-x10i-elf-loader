/*
 * mv_heap.h - tiny first-fit heap allocator for the loader (internal)
 * License: MIT.
 */
#ifndef MV_HEAP_H
#define MV_HEAP_H

#include <stdint.h>

typedef struct mv_heap {
    uint32_t base;      /* first block header address                  */
    uint32_t end;       /* one past the last usable byte               */
    uint32_t magic;
} mv_heap_t;

void     mv_heap_init(mv_heap_t *h, uint32_t base, uint32_t size);
void    *mv_heap_alloc(mv_heap_t *h, uint32_t bytes);
void     mv_heap_free(mv_heap_t *h, void *ptr);

#endif /* MV_HEAP_H */
