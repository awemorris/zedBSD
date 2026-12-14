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
#include <stdio.h>

/*
 * vsnprintf, except that %n stores the number of characters written so far
 * (as mbrtowc of the current locale counts them) instead of the number of
 * bytes, and that the width and the precision of %s, %ls and %c count
 * characters.  An unqualified %s is a multibyte string and an unqualified %c
 * a byte converted as btowc does; both fail with EILSEQ when they are not
 * characters.  The wide-character printf functions use it.
 */
int __libc_vsnprintf_wide(char *buffer, size_t size, const char *format,
			  va_list arguments);

/*
 * __libc_vsnprintf_wide, which also stores the number of characters of the
 * whole output (the bytes a too-small buffer cannot hold included) in
 * *characters when it is not NULL.
 */
int __libc_vsnprintf_wide_characters(char *buffer, size_t size,
				     const char *format, va_list arguments,
				     size_t *characters);

/*
 * vsscanf and vfscanf, except that the width of every conversion, %n and the
 * count of %c are in multibyte characters (as the current locale's encoding
 * counts them) instead of bytes.  The wide-character scanf functions use them
 * with the format and the input converted to multibyte strings.  The set of a
 * %[ conversion stays a set of bytes.
 */
int __libc_vsscanf_wide(const char *input, const char *format,
			va_list arguments);
int __libc_vfscanf_wide(FILE *stream, const char *format,
			va_list arguments);

#endif
