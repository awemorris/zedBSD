/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The entry point of strptime that getdate shares.
 */

#ifndef LIBC_STRPTIME_INTERNAL_H
#define LIBC_STRPTIME_INTERNAL_H

#include <time.h>

/* Which members a parse set, for getdate. */
#define STRPTIME_SET_YEAR     0x001U
#define STRPTIME_SET_MONTH    0x002U
#define STRPTIME_SET_MDAY     0x004U
#define STRPTIME_SET_WDAY     0x008U
#define STRPTIME_SET_HOUR     0x010U
#define STRPTIME_SET_MINUTE   0x020U
#define STRPTIME_SET_SECOND   0x040U
#define STRPTIME_SET_ZONE     0x080U
#define STRPTIME_SET_YDAY     0x100U
#define STRPTIME_UNKNOWN_ZONE 0x200U

/* Ordinary characters match without regard to case; white space is skipped. */
#define STRPTIME_GETDATE 0x1U

/*
 * strptime, and also the members it set in *fields.  With STRPTIME_GETDATE,
 * ordinary characters of the format match in either case and white space in
 * the input is skipped before every directive and at the end.
 */
char *__libc_strptime_fields(const char *input, const char *format,
			     struct tm *value, unsigned *fields, unsigned flags);

#endif
