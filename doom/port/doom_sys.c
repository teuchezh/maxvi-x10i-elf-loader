/*
 * doom_sys.c - newlib-nano system call layer on top of the MAXVI ABI v1.2.
 *
 * Provides the handful of syscalls newlib stdio needs so Doom's
 * fopen/fread/fseek/fprintf work:
 *
 *   _open   read-only fopen() -> api->file_open(MV_OPEN_READ); fd 1.
 *           Write/create modes fail (the SD/FAT layer is read-only), which
 *           is exactly what M_SaveDefaults() expects ("can't write").
 *   _read   API file_read; EOF returns 0, error -1.
 *   _lseek  SEEK_SET/CUR/END -> api->file_seek (returns the new position).
 *   _close  api->file_close.
 *   _write  fd 1/2 (stdout/stderr) -> api->debug_write (USB log); any other
 *           fd fails (Doom never writes files successfully).
 *   _fstat  regular file, S_IRUSR|S_IRGRP|S_IROTH; st_size = 0.
 *   _isatty 0, _kill -1, _getpid 1.
 *   _exit   api->app_exit(api, code) (noreturn): exit(0) from I_Quit,
 *           exit(-1) from I_Error.
 *   _sbrk   bump allocator over a static 160 KiB pool in .bss.  Used by
 *           newlib malloc only (lumpinfo/lumpcache/strings, ~55 KiB for the
 *           shareware WAD); the Doom zone is separate PSRAM.
 *
 * Note: the loader allows one open SD file (fd 1).  Doom keeps the IWAD
 * open for its whole run and only then tries default.cfg, which simply
 * fails and is ignored by the engine.
 *
 * License: MIT (doom/port).
 */
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "doom_port.h"

#ifndef X10I_SBRK_POOL_SIZE
#define X10I_SBRK_POOL_SIZE (160u * 1024u)
#endif

static unsigned char sbrk_pool[X10I_SBRK_POOL_SIZE] __attribute__((aligned(8)));
static size_t sbrk_used;

static int can_readonly(int flags)
{
    if ((flags & O_ACCMODE) != O_RDONLY) {
        return 0;
    }
    if ((flags & (O_CREAT | O_TRUNC | O_APPEND | O_EXCL)) != 0) {
        return 0;
    }
    return 1;
}

int _open(const char *path, int flags, ...)
{
    int32_t r;

    if (x10i_api == 0 || x10i_api->file_open == 0 || path == 0) {
        errno = EINVAL;
        return -1;
    }
    if (!can_readonly(flags)) {
        errno = EROFS;
        return -1;
    }
    r = x10i_api->file_open(x10i_api, path, MV_OPEN_READ);
    if (r < 0) {
        errno = ENOENT;
        return -1;
    }
    return r;
}

int _read(int fd, void *buf, size_t len)
{
    int32_t r;

    if (x10i_api == 0 || x10i_api->file_read == 0 || fd <= 0 || buf == 0) {
        errno = EBADF;
        return -1;
    }
    if (len == 0u) {
        return 0;
    }
    r = x10i_api->file_read(x10i_api, fd, buf, (uint32_t)len);
    if (r < 0) {
        errno = EIO;
        return -1;
    }
    return (int)r;
}

int _write(int fd, const void *buf, size_t len)
{
    if (fd == 1 || fd == 2) {
        if (x10i_api != 0 && x10i_api->debug_write != 0 && buf != 0 && len > 0u) {
            x10i_api->debug_write(x10i_api, (const char *)buf, (uint32_t)len);
        }
        return (int)len;
    }
    errno = EBADF;
    return -1;
}

int _lseek(int fd, int ptr, int dir)
{
    uint32_t whence;
    int32_t r;

    if (x10i_api == 0 || x10i_api->file_seek == 0 || fd <= 0) {
        errno = EBADF;
        return -1;
    }
    switch (dir) {
    case SEEK_SET: whence = MV_SEEK_SET; break;
    case SEEK_CUR: whence = MV_SEEK_CUR; break;
    case SEEK_END: whence = MV_SEEK_END; break;
    default:       errno = EINVAL; return -1;
    }
    r = x10i_api->file_seek(x10i_api, fd, ptr, whence);
    if (r < 0) {
        errno = EINVAL;
        return -1;
    }
    return r;
}

int _close(int fd)
{
    int32_t r;

    if (x10i_api == 0 || x10i_api->file_close == 0 || fd <= 0) {
        errno = EBADF;
        return -1;
    }
    r = x10i_api->file_close(x10i_api, fd);
    if (r < 0) {
        errno = EIO;
        return -1;
    }
    return 0;
}

int _fstat(int fd, struct stat *st)
{
    if (st == 0 || fd < 0) {
        errno = EBADF;
        return -1;
    }
    memset(st, 0, sizeof(*st));
    st->st_mode = S_IFREG | S_IRUSR | S_IRGRP | S_IROTH;
    st->st_size = 0;
    st->st_blksize = 512;
    return 0;
}

int _isatty(int fd)
{
    (void)fd;
    return 0;
}

int _kill(int pid, int sig)
{
    (void)pid;
    (void)sig;
    errno = EINVAL;
    return -1;
}

int _getpid(void)
{
    return 1;
}

void _exit(int code)
{
    x10i_lcd_shutdown();                /* back to native 240x320 for loader */
    if (x10i_api != 0 && x10i_api->app_exit != 0) {
        x10i_api->app_exit(x10i_api, (int32_t)code);
    }
    for (;;) {
    }
}

void *_sbrk(ptrdiff_t incr)
{
    size_t want;
    void *p;

    if (incr < 0) {
        size_t back = (size_t)(-incr);
        if (back > sbrk_used) {
            errno = ENOMEM;
            return (void *)-1;
        }
        sbrk_used -= back;
        return (void *)(sbrk_pool + sbrk_used);
    }
    want = ((size_t)incr + 7u) & ~(size_t)7u;
    if (want > X10I_SBRK_POOL_SIZE - sbrk_used) {
        errno = ENOMEM;
        return (void *)-1;
    }
    p = (void *)(sbrk_pool + sbrk_used);
    sbrk_used += want;
    return p;
}
