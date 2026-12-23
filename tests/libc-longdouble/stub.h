/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The environment the C library's files run in when a host test calls them.
 *
 * The files under test are compiled with the headers of zedBSD, and the
 * tests with those of the host, whose errno and exception values differ.
 * stub.c is compiled with the headers of zedBSD; it keeps errno, the
 * exceptions and the rounding direction in plain variables, and shows the
 * values of zedBSD's constants to the tests.
 */

#ifndef LIBC_LONGDOUBLE_STUB_H
#define LIBC_LONGDOUBLE_STUB_H

/* The exceptions as zedBSD's <fenv.h> numbers them; stub.c checks the values. */
#define ZED_FE_INVALID 0x01U
#define ZED_FE_DIVBYZERO 0x02U
#define ZED_FE_OVERFLOW 0x04U
#define ZED_FE_UNDERFLOW 0x08U
#define ZED_FE_INEXACT 0x10U

/* What the library's errno holds; a test sets it to a mark and looks later. */
extern int zed_errno;

/* The exceptions raised since the last zed_reset. */
extern unsigned int zed_raised;

/* How many times feraiseexcept has been called since the last zed_reset. */
extern unsigned int zed_raise_calls;

/* What fegetround answers, and how often it has been asked since zed_reset. */
extern int zed_direction;
extern unsigned int zed_direction_reads;

/* zedBSD's error numbers and the constants of its <math.h>. */
extern const int zed_edom;
extern const int zed_erange;
extern const int zed_fp_nan;
extern const int zed_fp_infinite;
extern const int zed_fp_zero;
extern const int zed_fp_subnormal;
extern const int zed_fp_normal;
extern const int zed_fp_ilogb0;
extern const int zed_fp_ilogbnan;

/*
 * The values of FE_TOWARDZERO, FE_DOWNWARD and FE_UPWARD, or -1 for each one
 * zedBSD's <fenv.h> does not define.
 */
extern const int zed_fe_towardzero;
extern const int zed_fe_downward;
extern const int zed_fe_upward;

/* Clears the exceptions and the counters, and sets errno to the mark -77. */
void zed_reset(void);

#endif
