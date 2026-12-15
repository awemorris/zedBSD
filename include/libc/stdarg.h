/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef LIBC_STDARG_H
#define LIBC_STDARG_H

/*
 * C23 lets va_start take the list alone and leaves any argument after it
 * unexpanded and unevaluated (ISO C23 7.16.1.4), so the C23 macro drops
 * them.  This compiler's builtin takes the list alone; clang has a builtin
 * of its own for the C23 form, and its older builtin wants a second
 * operand, for which 0 stands.  The earlier revisions name the last
 * parameter.
 */
#if !defined(__cplusplus) && defined(__STDC_VERSION__) && __STDC_VERSION__ >= 202311L
#define __STDC_VERSION_STDARG_H__ 202311L
#if defined(__ZEDBSD_CC__)
#define va_start(ap, ...) __builtin_va_start(ap)
#elif defined(__has_builtin)
#if __has_builtin(__builtin_c23_va_start)
#define va_start(ap, ...) __builtin_c23_va_start(ap)
#else
#define va_start(ap, ...) __builtin_va_start(ap, 0)
#endif
#else
#define va_start(ap, ...) __builtin_va_start(ap, 0)
#endif
#else
#define va_start(ap, last) __builtin_va_start(ap, last)
#endif
#define va_end(ap) __builtin_va_end(ap)
#define va_arg(ap, type) __builtin_va_arg(ap, type)
#define va_copy(dst, src) __builtin_va_copy(dst, src)

typedef __builtin_va_list va_list;

#endif
