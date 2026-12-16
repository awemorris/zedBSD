/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef LIBC_STDDEF_H
#define LIBC_STDDEF_H

#include <features.h>

typedef __SIZE_TYPE__ size_t;
typedef __PTRDIFF_TYPE__ ptrdiff_t;
#ifndef __cplusplus
typedef __WCHAR_TYPE__ wchar_t;
#endif

/*
 * max_align_t is C11, and its long long is C99, so a strict C90 program may
 * use the name itself.
 */
#if __LIBC_C11_VISIBLE
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wlong-long"
#ifdef __clang__
#pragma GCC diagnostic ignored "-Wc++11-long-long"
#endif
typedef union { long long integer; long double floating; void *pointer; } max_align_t;
#pragma GCC diagnostic pop
#endif

#ifndef NULL
#define NULL ((void *)0)
#endif

#define offsetof(type, member) __builtin_offsetof(type, member)

/*
 * C23 adds nullptr_t, the type of nullptr, and unreachable() (ISO C23
 * 7.21, 7.21.1, 7.21.2).  Both need the C23 language: nullptr is a C23
 * keyword, and a program of an earlier revision may use the name
 * unreachable itself.  This compiler's builtin is __zcc_unreachable;
 * clang's is __builtin_unreachable.
 */
#if !defined(__cplusplus) && defined(__STDC_VERSION__) && __STDC_VERSION__ >= 202311L
#define __STDC_VERSION_STDDEF_H__ 202311L

typedef typeof_unqual(nullptr) nullptr_t;

#if defined(__ZEDBSD_CC__)
#define unreachable() __zcc_unreachable()
#else
#define unreachable() __builtin_unreachable()
#endif
#endif

#endif
