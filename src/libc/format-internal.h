/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The printf core's entry for the wide-character printf functions.
 */

#ifndef ZEDBSD_LIBC_FORMAT_INTERNAL_H
#define ZEDBSD_LIBC_FORMAT_INTERNAL_H

#include <stdarg.h>
#include <stddef.h>

/*
 * vsnprintf, except that %n stores the number of characters written so far
 * (as mbrtowc of the current locale counts them) instead of the number of
 * bytes.  The wide-character printf functions use it.
 */
int __libc_vsnprintf_wide(char *buffer, size_t size, const char *format,
			  va_list arguments);

#endif
