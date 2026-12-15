/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef LIBC_STDINT_H
#define LIBC_STDINT_H

#include <features.h>

typedef __INT8_TYPE__ int8_t;
typedef __UINT8_TYPE__ uint8_t;
typedef __INT16_TYPE__ int16_t;
typedef __UINT16_TYPE__ uint16_t;
typedef __INT32_TYPE__ int32_t;
typedef __UINT32_TYPE__ uint32_t;
typedef __INT64_TYPE__ int64_t;
typedef __UINT64_TYPE__ uint64_t;
typedef __INTPTR_TYPE__ intptr_t;
typedef __UINTPTR_TYPE__ uintptr_t;
typedef __INTMAX_TYPE__ intmax_t;
typedef __UINTMAX_TYPE__ uintmax_t;
typedef __INT_LEAST8_TYPE__ int_least8_t;
typedef __UINT_LEAST8_TYPE__ uint_least8_t;
typedef __INT_LEAST16_TYPE__ int_least16_t;
typedef __UINT_LEAST16_TYPE__ uint_least16_t;
typedef __INT_LEAST32_TYPE__ int_least32_t;
typedef __UINT_LEAST32_TYPE__ uint_least32_t;
typedef __INT_LEAST64_TYPE__ int_least64_t;
typedef __UINT_LEAST64_TYPE__ uint_least64_t;
typedef __INT_FAST8_TYPE__ int_fast8_t;
typedef __UINT_FAST8_TYPE__ uint_fast8_t;
typedef __INT_FAST16_TYPE__ int_fast16_t;
typedef __UINT_FAST16_TYPE__ uint_fast16_t;
typedef __INT_FAST32_TYPE__ int_fast32_t;
typedef __UINT_FAST32_TYPE__ uint_fast32_t;
typedef __INT_FAST64_TYPE__ int_fast64_t;
typedef __UINT_FAST64_TYPE__ uint_fast64_t;

#define INT8_MIN (-__INT8_MAX__ - 1)
#define INT8_MAX __INT8_MAX__
#define UINT8_MAX __UINT8_MAX__
#define INT16_MIN (-__INT16_MAX__ - 1)
#define INT16_MAX __INT16_MAX__
#define UINT16_MAX __UINT16_MAX__
#define INT32_MIN (-__INT32_MAX__ - 1)
#define INT32_MAX __INT32_MAX__
#define UINT32_MAX __UINT32_MAX__
#define INT64_MIN (-__INT64_MAX__ - 1)
#define INT64_MAX __INT64_MAX__
#define UINT64_MAX __UINT64_MAX__

#define INT_LEAST8_MIN (-__INT_LEAST8_MAX__ - 1)
#define INT_LEAST8_MAX __INT_LEAST8_MAX__
#define UINT_LEAST8_MAX __UINT_LEAST8_MAX__
#define INT_LEAST16_MIN (-__INT_LEAST16_MAX__ - 1)
#define INT_LEAST16_MAX __INT_LEAST16_MAX__
#define UINT_LEAST16_MAX __UINT_LEAST16_MAX__
#define INT_LEAST32_MIN (-__INT_LEAST32_MAX__ - 1)
#define INT_LEAST32_MAX __INT_LEAST32_MAX__
#define UINT_LEAST32_MAX __UINT_LEAST32_MAX__
#define INT_LEAST64_MIN (-__INT_LEAST64_MAX__ - 1)
#define INT_LEAST64_MAX __INT_LEAST64_MAX__
#define UINT_LEAST64_MAX __UINT_LEAST64_MAX__

#define INT_FAST8_MIN (-__INT_FAST8_MAX__ - 1)
#define INT_FAST8_MAX __INT_FAST8_MAX__
#define UINT_FAST8_MAX __UINT_FAST8_MAX__
#define INT_FAST16_MIN (-__INT_FAST16_MAX__ - 1)
#define INT_FAST16_MAX __INT_FAST16_MAX__
#define UINT_FAST16_MAX __UINT_FAST16_MAX__
#define INT_FAST32_MIN (-__INT_FAST32_MAX__ - 1)
#define INT_FAST32_MAX __INT_FAST32_MAX__
#define UINT_FAST32_MAX __UINT_FAST32_MAX__
#define INT_FAST64_MIN (-__INT_FAST64_MAX__ - 1)
#define INT_FAST64_MAX __INT_FAST64_MAX__
#define UINT_FAST64_MAX __UINT_FAST64_MAX__

#define INTPTR_MIN (-__INTPTR_MAX__ - 1)
#define INTPTR_MAX __INTPTR_MAX__
#define UINTPTR_MAX __UINTPTR_MAX__
#define INTMAX_MIN (-__INTMAX_MAX__ - 1)
#define INTMAX_MAX __INTMAX_MAX__
#define UINTMAX_MAX __UINTMAX_MAX__
#define PTRDIFF_MIN (-__PTRDIFF_MAX__ - 1)
#define PTRDIFF_MAX __PTRDIFF_MAX__
#define SIZE_MAX __SIZE_MAX__
#define SIG_ATOMIC_MIN __SIG_ATOMIC_MIN__
#define SIG_ATOMIC_MAX __SIG_ATOMIC_MAX__
#define WCHAR_MIN __WCHAR_MIN__
#define WCHAR_MAX __WCHAR_MAX__
/* The limits of wint_t as <wchar.h> defines it: an unsigned 32-bit integer. */
#define WINT_MIN 0U
#define WINT_MAX UINT32_MAX

/*
 * The widths of the integer types of this header (ISO C23 7.22.2,
 * 7.22.3).  The exact-width and minimum-width types are as wide as their
 * names say; the fastest types, sig_atomic_t and wchar_t are told by the
 * limits the compiler gives them, and the pointer-sized ones by their
 * size.  wint_t is the unsigned 32-bit integer of <wchar.h>.
 */
#if __LIBC_C23_VISIBLE
#define INT8_WIDTH 8
#define UINT8_WIDTH 8
#define INT16_WIDTH 16
#define UINT16_WIDTH 16
#define INT32_WIDTH 32
#define UINT32_WIDTH 32
#define INT64_WIDTH 64
#define UINT64_WIDTH 64

#define INT_LEAST8_WIDTH 8
#define UINT_LEAST8_WIDTH 8
#define INT_LEAST16_WIDTH 16
#define UINT_LEAST16_WIDTH 16
#define INT_LEAST32_WIDTH 32
#define UINT_LEAST32_WIDTH 32
#define INT_LEAST64_WIDTH 64
#define UINT_LEAST64_WIDTH 64

#if __UINT_FAST8_MAX__ == 255
#define INT_FAST8_WIDTH 8
#define UINT_FAST8_WIDTH 8
#elif __UINT_FAST8_MAX__ == 65535
#define INT_FAST8_WIDTH 16
#define UINT_FAST8_WIDTH 16
#elif __UINT_FAST8_MAX__ == 4294967295U
#define INT_FAST8_WIDTH 32
#define UINT_FAST8_WIDTH 32
#else
#define INT_FAST8_WIDTH 64
#define UINT_FAST8_WIDTH 64
#endif
#if __UINT_FAST16_MAX__ == 65535
#define INT_FAST16_WIDTH 16
#define UINT_FAST16_WIDTH 16
#elif __UINT_FAST16_MAX__ == 4294967295U
#define INT_FAST16_WIDTH 32
#define UINT_FAST16_WIDTH 32
#else
#define INT_FAST16_WIDTH 64
#define UINT_FAST16_WIDTH 64
#endif
#if __UINT_FAST32_MAX__ == 4294967295U
#define INT_FAST32_WIDTH 32
#define UINT_FAST32_WIDTH 32
#else
#define INT_FAST32_WIDTH 64
#define UINT_FAST32_WIDTH 64
#endif
#define INT_FAST64_WIDTH 64
#define UINT_FAST64_WIDTH 64

#if __SIZEOF_POINTER__ == 8
#define INTPTR_WIDTH 64
#define UINTPTR_WIDTH 64
#else
#define INTPTR_WIDTH 32
#define UINTPTR_WIDTH 32
#endif
#define INTMAX_WIDTH 64
#define UINTMAX_WIDTH 64

#if __SIZEOF_PTRDIFF_T__ == 8
#define PTRDIFF_WIDTH 64
#else
#define PTRDIFF_WIDTH 32
#endif
#if __SIZEOF_SIZE_T__ == 8
#define SIZE_WIDTH 64
#else
#define SIZE_WIDTH 32
#endif
#if __SIG_ATOMIC_MAX__ == 127
#define SIG_ATOMIC_WIDTH 8
#elif __SIG_ATOMIC_MAX__ == 32767
#define SIG_ATOMIC_WIDTH 16
#elif __SIG_ATOMIC_MAX__ == 2147483647
#define SIG_ATOMIC_WIDTH 32
#else
#define SIG_ATOMIC_WIDTH 64
#endif
#if __WCHAR_MAX__ == 65535 || __WCHAR_MAX__ == 32767
#define WCHAR_WIDTH 16
#else
#define WCHAR_WIDTH 32
#endif
#define WINT_WIDTH 32
#endif

#if !defined(__cplusplus) && defined(__STDC_VERSION__) && __STDC_VERSION__ >= 202311L
#define __STDC_VERSION_STDINT_H__ 202311L
#endif

/*
 * Integer constant macros.
 *
 * These are built from the per-type suffix the compiler names rather
 * than from its function-like __INT32_C() forms: those are a GCC
 * extension that clang provides on some targets and not on others. The
 * suffix is empty for the narrow types, so the paste goes through one
 * extra expansion to let that empty argument disappear first.
 */
#define __ZED_INT_C_PASTE(value, suffix) value ## suffix
#define __ZED_INT_C(value, suffix) __ZED_INT_C_PASTE(value, suffix)

/*
 * GCC names no suffixes, only the function-like forms, which it always
 * provides; a compiler without the suffixes takes those.
 */
#if !defined(__UINT64_C_SUFFIX__) && defined(__UINT64_C)
#define INT8_C(value) __INT8_C(value)
#define UINT8_C(value) __UINT8_C(value)
#define INT16_C(value) __INT16_C(value)
#define UINT16_C(value) __UINT16_C(value)
#define INT32_C(value) __INT32_C(value)
#define UINT32_C(value) __UINT32_C(value)
#define INT64_C(value) __INT64_C(value)
#define UINT64_C(value) __UINT64_C(value)
#define INTMAX_C(value) __INTMAX_C(value)
#define UINTMAX_C(value) __UINTMAX_C(value)
#else
#define INT8_C(value) __ZED_INT_C(value, __INT8_C_SUFFIX__)
#define UINT8_C(value) __ZED_INT_C(value, __UINT8_C_SUFFIX__)
#define INT16_C(value) __ZED_INT_C(value, __INT16_C_SUFFIX__)
#define UINT16_C(value) __ZED_INT_C(value, __UINT16_C_SUFFIX__)
#define INT32_C(value) __ZED_INT_C(value, __INT32_C_SUFFIX__)
#define UINT32_C(value) __ZED_INT_C(value, __UINT32_C_SUFFIX__)
#define INT64_C(value) __ZED_INT_C(value, __INT64_C_SUFFIX__)
#define UINT64_C(value) __ZED_INT_C(value, __UINT64_C_SUFFIX__)
#define INTMAX_C(value) __ZED_INT_C(value, __INTMAX_C_SUFFIX__)
#define UINTMAX_C(value) __ZED_INT_C(value, __UINTMAX_C_SUFFIX__)
#endif

#endif
