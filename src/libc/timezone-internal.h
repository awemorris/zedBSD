/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the C library files share about the time zone state kept in posix.c.
 */

#ifndef ZEDBSD_LIBC_TIMEZONE_INTERNAL_H
#define ZEDBSD_LIBC_TIMEZONE_INTERNAL_H

#include <stddef.h>

/*
 * Brings the time zone up to date with TZ and copies the names of the
 * standard and the daylight zone into two buffers of the given size, under
 * the lock that tzset takes.  Reading tzname directly would race with a
 * tzset of another thread.
 */
void __libc_timezone_names(char *standard, char *daylight, size_t size);

/*
 * Tells the POSIX TZ text of a zone given by name (Asia/Tokyo), from the
 * table of timezone-table.c: the text, or NULL when the name is not in the
 * table.
 */
const char *__libc_timezone_lookup(const char *name);

#endif
