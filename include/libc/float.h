/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef LIBC_FLOAT_H
#define LIBC_FLOAT_H

#include <features.h>

#define FLT_RADIX 2

/*
 * Rounding is always to nearest: fesetround accepts only FE_TONEAREST, so
 * the mode cannot change and a constant meets C90 and C99 5.2.4.2.2.
 */
#define FLT_ROUNDS 1

#define FLT_MANT_DIG 24
#define FLT_MIN_EXP (-125)
#define FLT_MAX_EXP 128
#define FLT_DIG 6
#define FLT_MIN_10_EXP (-37)
#define FLT_MAX_10_EXP 38
#define FLT_MIN 1.17549435082228750797e-38F
#define FLT_MAX 3.40282346638528859812e+38F
#define FLT_EPSILON 1.1920928955078125e-07F

#define DBL_MANT_DIG 53
#define DBL_MIN_EXP (-1021)
#define DBL_MAX_EXP 1024
#define DBL_DIG 15
#define DBL_MIN_10_EXP (-307)
#define DBL_MAX_10_EXP 308
#define DBL_MIN 2.22507385850720138309e-308
#define DBL_MAX 1.79769313486231570815e+308
#define DBL_EPSILON 2.22044604925031308085e-16

/* Describe the compiler ABI used by the selected zedBSD target. */
#ifdef __LDBL_MANT_DIG__
#define LDBL_MANT_DIG __LDBL_MANT_DIG__
#define LDBL_MIN_EXP __LDBL_MIN_EXP__
#define LDBL_MAX_EXP __LDBL_MAX_EXP__
#define LDBL_MIN __LDBL_MIN__
#define LDBL_MAX __LDBL_MAX__
#define LDBL_EPSILON __LDBL_EPSILON__
#define LDBL_DIG __LDBL_DIG__
#define LDBL_MIN_10_EXP __LDBL_MIN_10_EXP__
#define LDBL_MAX_10_EXP __LDBL_MAX_10_EXP__
#else
#define LDBL_MANT_DIG DBL_MANT_DIG
#define LDBL_MIN_EXP DBL_MIN_EXP
#define LDBL_MAX_EXP DBL_MAX_EXP
#define LDBL_MIN DBL_MIN
#define LDBL_MAX DBL_MAX
#define LDBL_EPSILON DBL_EPSILON
#define LDBL_DIG DBL_DIG
#define LDBL_MIN_10_EXP DBL_MIN_10_EXP
#define LDBL_MAX_10_EXP DBL_MAX_10_EXP
#endif

/* C99 names, hidden from a strict C90 compilation. */
#if __LIBC_C99_VISIBLE
/* The decimal digits that round-trip the widest floating type, long double. */
#ifdef __LDBL_MANT_DIG__
#define DECIMAL_DIG __LDBL_DECIMAL_DIG__
#else
#define DECIMAL_DIG 17	/* long double is double: DBL_DECIMAL_DIG */
#endif

#define FLT_EVAL_METHOD __FLT_EVAL_METHOD__
#endif

/* C11 names, hidden from a strict C90 or C99 compilation. */
#if __LIBC_C11_VISIBLE
#define FLT_DECIMAL_DIG 9
#define FLT_TRUE_MIN 1.40129846432481707092e-45F
#define DBL_DECIMAL_DIG 17
#define DBL_TRUE_MIN 4.94065645841246544177e-324
#ifdef __LDBL_MANT_DIG__
#define LDBL_DECIMAL_DIG __LDBL_DECIMAL_DIG__
#define LDBL_TRUE_MIN __LDBL_DENORM_MIN__
#else
#define LDBL_DECIMAL_DIG DBL_DECIMAL_DIG
#define LDBL_TRUE_MIN DBL_TRUE_MIN
#endif

/* Every floating type has subnormal numbers; no target flushes them to zero. */
#define FLT_HAS_SUBNORM 1
#define DBL_HAS_SUBNORM 1
#define LDBL_HAS_SUBNORM 1
#endif

#endif
