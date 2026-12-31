/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The constants the C library shares between the files that report the
 * system's configuration.
 */

#ifndef ZEDBSD_LIBC_SYSCONF_INTERNAL_H
#define ZEDBSD_LIBC_SYSCONF_INTERNAL_H

#ifndef KERN_USER_PAGE_SIZE
#define KERN_USER_PAGE_SIZE 4096
#endif

/*
 * The kernel's per-process open-file ceiling.
 *
 * Must equal KERN_OPEN_MAX in include/kern/filedesc.h so closefrom() and
 * posix_spawn() close descriptors opened above a lowered soft RLIMIT_NOFILE.
 */
#ifndef LIBC_KERN_OPEN_MAX
#define LIBC_KERN_OPEN_MAX 1024
#endif

#endif
