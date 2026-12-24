/*
 * mv_string.c - freestanding memory/string routines for the loader
 * License: MIT.
 *
 * The loader is linked with -nostdlib; GCC may still emit calls to memcpy,
 * memset, memmove or the ARM EABI __aeabi_* variants for block moves and
 * zeroing, so the loader provides them itself.
 */
#include <stddef.h>
#include <stdint.h>

void *mv_memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;

    while (n-- != 0u) {
        *d++ = *s++;
    }
    return dst;
}

void *mv_memset(void *dst, int c, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    uint8_t v = (uint8_t)c;

    while (n-- != 0u) {
        *d++ = v;
    }
    return dst;
}

void *mv_memmove(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;

    if (d == s || n == 0u) {
        return dst;
    }
    if (d < s) {
        while (n-- != 0u) {
            *d++ = *s++;
        }
    } else {
        d += n;
        s += n;
        while (n-- != 0u) {
            *--d = *--s;
        }
    }
    return dst;
}

int mv_memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;

    while (n-- != 0u) {
        if (*pa != *pb) {
            return (int)*pa - (int)*pb;
        }
        pa++;
        pb++;
    }
    return 0;
}

size_t mv_strlen(const char *s)
{
    size_t n = 0;

    while (s[n] != '\0') {
        n++;
    }
    return n;
}

/* Standard names used implicitly by the compiler. */
void *memcpy(void *dst, const void *src, size_t n)  { return mv_memcpy(dst, src, n); }
void *memset(void *dst, int c, size_t n)            { return mv_memset(dst, c, n); }
void *memmove(void *dst, const void *src, size_t n) { return mv_memmove(dst, src, n); }
int   memcmp(const void *a, const void *b, size_t n){ return mv_memcmp(a, b, n); }

/* ARM EABI runtime helpers (aeabi_rt). */
void __aeabi_memcpy(void *d, const void *s, size_t n)  { (void)mv_memcpy(d, s, n); }
void __aeabi_memcpy4(void *d, const void *s, size_t n) { (void)mv_memcpy(d, s, n); }
void __aeabi_memcpy8(void *d, const void *s, size_t n) { (void)mv_memcpy(d, s, n); }
void __aeabi_memmove(void *d, const void *s, size_t n) { (void)mv_memmove(d, s, n); }
void __aeabi_memset(void *d, size_t n, int c)          { (void)mv_memset(d, c, n); }
void __aeabi_memclr(void *d, size_t n)                 { (void)mv_memset(d, 0, n); }
void __aeabi_memclr4(void *d, size_t n)                { (void)mv_memset(d, 0, n); }
void __aeabi_memclr8(void *d, size_t n)                { (void)mv_memset(d, 0, n); }
