/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * ISO C UTF-16/UTF-32 conversion interfaces.
 */

#ifndef LIBC_UCHAR_H
#define LIBC_UCHAR_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

#ifndef __cplusplus
typedef __CHAR16_TYPE__ char16_t;
typedef __CHAR32_TYPE__ char32_t;
#endif

/*
 * C23 adds char8_t, the same type as unsigned char (ISO C23 7.30p3).  A
 * program of an earlier revision may name a type char8_t itself, so the
 * type needs a C23 compilation.  mbrtoc8 and c8rtomb, and with them
 * __STDC_VERSION_UCHAR_H__, wait for the C library to provide the
 * functions: a declaration without them would fail only at link time.
 */
#if !defined(__cplusplus) && defined(__STDC_VERSION__) && __STDC_VERSION__ >= 202311L
typedef unsigned char char8_t;
#endif

size_t mbrtoc16(char16_t *, const char *, size_t, mbstate_t *);
size_t c16rtomb(char *, char16_t, mbstate_t *);
size_t mbrtoc32(char32_t *, const char *, size_t, mbstate_t *);
size_t c32rtomb(char *, char32_t, mbstate_t *);

#ifdef __cplusplus
}
#endif

#endif
