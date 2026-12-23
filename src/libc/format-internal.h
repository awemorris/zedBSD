/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The printf core's entries for the rest of libc.
 */

#ifndef ZEDBSD_LIBC_FORMAT_INTERNAL_H
#define ZEDBSD_LIBC_FORMAT_INTERNAL_H

#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>

/*
 * vsnprintf without its refusal of a size above INT_MAX, for vsprintf, which
 * has no size to give, and for the second pass of the functions that measure a
 * text and then write it into a buffer one byte longer.  Like every printf it
 * fails with EOVERFLOW when the text is longer than INT_MAX.
 */
int __libc_vsnprintf_unchecked(char *buffer, size_t size, const char *format,
			       va_list arguments);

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
