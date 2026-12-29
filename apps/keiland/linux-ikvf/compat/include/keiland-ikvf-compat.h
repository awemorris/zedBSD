/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Compatibility declarations included at the start of every translation unit
 * of the Linux IKVF build.
 *
 * glibc already provides closefrom, close_range, arc4random_buf and
 * posix_spawn_file_actions_addclosefrom_np, so nothing is declared when
 * building against glibc.  Other Linux C libraries receive hidden
 * declarations backed by compat.c.
 */

#ifndef KEILAND_IKVF_COMPAT_H
#define KEILAND_IKVF_COMPAT_H

#include <features.h>

#ifndef __GLIBC__

#include <spawn.h>
#include <stddef.h>

#ifndef CLOSE_RANGE_UNSHARE
#define CLOSE_RANGE_UNSHARE (1U << 1)
#endif

#ifndef CLOSE_RANGE_CLOEXEC
#define CLOSE_RANGE_CLOEXEC (1U << 2)
#endif

void closefrom(int lowfd) __attribute__((visibility("hidden")));
int close_range(unsigned int first, unsigned int last, int flags) __attribute__((visibility("hidden")));
void arc4random_buf(void *buffer, size_t size) __attribute__((visibility("hidden")));
int posix_spawn_file_actions_addclosefrom_np(posix_spawn_file_actions_t *actions, int from) __attribute__((visibility("hidden")));

#endif

#endif
