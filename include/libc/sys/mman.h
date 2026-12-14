/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef LIBC_SYS_MMAN_H
#define LIBC_SYS_MMAN_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>
#include <sys/types.h>
#include <uapi/mman.h>
/*
 * The open flags of <fcntl.h> that shm_open() and posix_typed_mem_open()
 * take, which <sys/mman.h> must also define, spelled as in <fcntl.h>.
 */
#ifndef O_RDONLY
#define O_RDONLY    0x0000
#endif
#ifndef O_WRONLY
#define O_WRONLY    0x0001
#endif
#ifndef O_RDWR
#define O_RDWR      0x0002
#endif
#ifndef O_CREAT
#define O_CREAT     0x0100
#endif
#ifndef O_EXCL
#define O_EXCL      0x0200
#endif
#ifndef O_TRUNC
#define O_TRUNC     0x0400
#endif
#ifndef O_CLOEXEC
#define O_CLOEXEC   0x4000
#endif
#ifndef O_CLOFORK
#define O_CLOFORK   0x80000
#endif

void *mmap(void *, size_t, int, int, int, off_t);
int munmap(void *, size_t);
int mprotect(void *, size_t, int);

int madvise(void *, size_t, int);
int posix_madvise(void *, size_t, int);

/* posix_madvise names the same advice with a prefix of its own. */
#define POSIX_MADV_NORMAL     MADV_NORMAL
#define POSIX_MADV_RANDOM     MADV_RANDOM
#define POSIX_MADV_SEQUENTIAL MADV_SEQUENTIAL
#define POSIX_MADV_WILLNEED   MADV_WILLNEED
#define POSIX_MADV_DONTNEED   MADV_DONTNEED
int msync(void *, size_t, int);
int mlock(const void *, size_t);
int munlock(const void *, size_t);
int mincore(void *, size_t, unsigned char *);
int shm_open(const char *, int, mode_t);
int shm_unlink(const char *);

#ifdef __cplusplus
}
#endif

#endif
