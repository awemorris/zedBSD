/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef LIBC_ASSERT_H
#define LIBC_ASSERT_H

#ifdef __cplusplus
extern "C" {
#endif

void __libc_assert_fail(const char *expression, const char *file, int line);

#ifdef __cplusplus
}
#endif

/*
 * C11 and C17 name the static assertion static_assert in this header
 * (C23 makes it a keyword, C++ has its own).
 */
#if !defined(__cplusplus) && defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L && __STDC_VERSION__ < 202311L
#ifndef static_assert
#define static_assert _Static_assert
#endif
#endif

#endif

/*
 * assert is defined again at every inclusion, from the state of NDEBUG at
 * that point (ISO C 7.2).  This part is outside the include guard on purpose.
 */
#undef assert

/*
 * C23 makes assert a macro with an ellipsis, so that a comma inside the
 * braces of a compound literal does not split the expression (ISO C23
 * 7.2.1).  The macro still acts as a function of one scalar parameter
 * (7.2.1p3, 7.2.2.1): the unevaluated compound literal of one bool member
 * makes assert(1, 1) an initializer with an excess element and a
 * structure argument an incompatible initializer, both diagnosed, and the
 * expression itself is evaluated once.  The earlier revisions and C++ take
 * one parameter.
 */
#if !defined(__cplusplus) && defined(__STDC_VERSION__) && __STDC_VERSION__ >= 202311L
#ifndef __STDC_VERSION_ASSERT_H__
#define __STDC_VERSION_ASSERT_H__ 202311L
#endif
#ifdef NDEBUG
#define assert(...) ((void)0)
#else
#define assert(...) \
	((void)sizeof((struct { bool __libc_assert_scalar; }){ __VA_ARGS__ }), \
	 (__VA_ARGS__) ? (void)0 : __libc_assert_fail(#__VA_ARGS__, __FILE__, __LINE__))
#endif
#else
#ifdef NDEBUG
#define assert(expression) ((void)0)
#else
#define assert(expression) \
	((expression) ? (void)0 : __libc_assert_fail(#expression, __FILE__, __LINE__))
#endif
#endif
