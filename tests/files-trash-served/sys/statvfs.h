/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The part of the C library's <sys/statvfs.h> the trash reads, for the host
 * check of the volumes' trashes, which answers statvfs itself.
 */

#ifndef LIBC_SYS_STATVFS_H
#define LIBC_SYS_STATVFS_H

/* The names are the check's own, so that the host's C library keeps its. */
#define statvfs		served_statvfs

struct statvfs {
	char f_basetype[16];
};

int statvfs(const char *path, struct statvfs *status);

#endif
