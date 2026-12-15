/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What top takes from <sys/sysctl.h>, for the host check that includes
 * userland/base/top/main.c (the host's C library has no such header).
 */

#ifndef TOP_HOST_STUB_SYS_SYSCTL_H
#define TOP_HOST_STUB_SYS_SYSCTL_H

#include <stddef.h>

int sysctlbyname(const char *name, void *old, size_t *old_length, const void *new_value, size_t new_length);

#endif
