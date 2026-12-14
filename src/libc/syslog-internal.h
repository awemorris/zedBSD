/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The helper that syslog uses to put the error text into a format.
 */

#ifndef ZEDBSD_LIBC_SYSLOG_INTERNAL_H
#define ZEDBSD_LIBC_SYSLOG_INTERNAL_H

#include <stddef.h>

char *syslog_expand_errno(const char *format, const char *text, char *buffer,
			  size_t size);

#endif
