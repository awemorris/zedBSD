/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef LIBC_SYS_RANDOM_H
#define LIBC_SYS_RANDOM_H

#include <stddef.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Flags for getrandom.
 *
 * zedBSD draws from the kernel's generator, which makes a draw wait until
 * it has received its first seed.  A draw made after that never blocks.
 * GRND_NONBLOCK is accepted and changes nothing (a draw made before the
 * seed still waits), and GRND_RANDOM and GRND_INSECURE choose between
 * sources this system does not keep apart.  The values are the ones every
 * system carrying this call uses, because software passes them as
 * constants it compiled elsewhere.
 */
#define GRND_NONBLOCK 0x0001
#define GRND_RANDOM   0x0002
#define GRND_INSECURE 0x0004

ssize_t getrandom(void *, size_t, unsigned int);
int getentropy(void *, size_t);

#ifdef __cplusplus
}
#endif

#endif
