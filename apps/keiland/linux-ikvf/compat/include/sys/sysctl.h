/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Compatibility declaration of sysctlbyname for the Linux IKVF build.
 *
 * Linux C libraries do not provide <sys/sysctl.h> or sysctlbyname.  The
 * companion stub in compat.c fails with ENOENT and keeps hidden visibility
 * so shared libraries never export it.
 */

#ifndef KEILAND_IKVF_COMPAT_SYS_SYSCTL_H
#define KEILAND_IKVF_COMPAT_SYS_SYSCTL_H

#include <stddef.h>

int sysctlbyname(const char *name, void *oldp, size_t *oldlenp, const void *newp, size_t newlen) __attribute__((visibility("hidden")));

#endif
