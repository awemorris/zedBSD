/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The long double test: what the C library of the machine it runs on gives
 * for strtold, wcstold and sscanf, for printf of a long double, and for the
 * functions whose results the C standard fixes, compared bit for bit.
 *
 *   libc-longdouble
 *
 * Only failures are printed, then "libc-longdouble: N checks, F failed" and
 * PASS or FAIL.  The status is 0 when every check passed and 1 otherwise.
 *
 * The tables hold two columns, one for the x87 extended format (LDBL_MANT_DIG
 * 64) and one for binary128 (113).  A value is its encoding (for x87 the sign
 * and exponent in high and the significand in low, for binary128 the two
 * halves) and whether the call that gives it sets errno to ERANGE, which
 * happens when a result overflows or is tiny and inexact.
 *
 * The expected values were computed with MPFR, not with the code under test,
 * by the oracle of the host tests (tests/libc-longdouble/testlib.c): the
 * exact value rounded once to the format, and for %Le, %Lf and %Lg the digits
 * MPFR gives for that value.  The text of %La is written from the bits by the
 * rules of printf(3): a first digit of 1, exact digits without trailing
 * zeros, and the exponent of two.  A text longer than 64 characters is kept
 * as its length, its FNV-1a hash and its beginning.
 *
 * Where long double is double (LDBL_MANT_DIG 53) there is nothing to check.
 */

#include <errno.h>
#include <fenv.h>
#include <float.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#if LDBL_MANT_DIG == 64 || LDBL_MANT_DIG == 113

/* The most characters printf writes for one long double here (LDBL_MAX by %Lf). */
#define TEXT_SIZE 8192

/* The longest wide copy of an input text. */
#define WIDE_SIZE 32

/* The column of this machine's format. */
#if LDBL_MANT_DIG == 64
#define COLUMN_OF(table) (&(table)->x87)
#else
#define COLUMN_OF(table) (&(table)->quad)
#endif

/* One value, and whether the call that gives it sets ERANGE. */
struct value {
	uint64_t high;
	uint64_t low;
	int range;
};

/* One value in each format. */
struct column {
	struct value x87;
	struct value quad;
};

/* One integer for each format. */
struct numbers {
	long x87;
	long quad;
};

/* One text for each format. */
struct text {
	const char *x87;
	const char *quad;
};

/* A long text of one format: its length, its hash and its beginning. */
struct long_value {
	size_t length;
	uint64_t hash;
	const char *head;
};

/* One long text for each format. */
struct long_text {
	struct long_value x87;
	struct long_value quad;
};

/* A long double and the two 64-bit words it is stored in; all the machines are little-endian. */
union layout {
	long double number;
	uint64_t word[2];
};

/* One input of the text conversions. */
struct reading {
	const char *name;
	const char *text;
	const struct column *want;
};

/* The inputs of the text conversions and the values they give. */
static const struct column read_tenth = {
	{ 0x3ffbULL, 0xcccccccccccccccdULL, 0 },
	{ 0x3ffb999999999999ULL, 0x999999999999999aULL, 0 }
};
static const struct column read_huge = {
	{ 0x73e6ULL, 0xd1ba8323fe558c61ULL, 0 },
	{ 0x73e6a3750647fcabULL, 0x18c21ab905450cc3ULL, 0 }
};
static const struct column read_over = {
	{ 0x7fffULL, 0x8000000000000000ULL, 1 },
	{ 0x7fff000000000000ULL, 0x0000000000000000ULL, 1 }
};
static const struct column read_tiny = {
	{ 0x0000ULL, 0x0000000000000003ULL, 1 },
	{ 0x0000000000000000ULL, 0x00057c9647e1a018ULL, 1 }
};
static const struct column read_x87_least = {
	{ 0x0000ULL, 0x0000000000000001ULL, 0 },
	{ 0x0000000000000000ULL, 0x0002000000000000ULL, 0 }
};
static const struct column read_quad_least = {
	{ 0x0000ULL, 0x0000000000000000ULL, 1 },
	{ 0x0000000000000000ULL, 0x0000000000000001ULL, 0 }
};

/* The operands of the functions. */
static const struct column v_one = {
	{ 0x3fffULL, 0x8000000000000000ULL, 0 },
	{ 0x3fff000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column v_minus_one = {
	{ 0xbfffULL, 0x8000000000000000ULL, 0 },
	{ 0xbfff000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column v_two = {
	{ 0x4000ULL, 0x8000000000000000ULL, 0 },
	{ 0x4000000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column v_three = {
	{ 0x4000ULL, 0xc000000000000000ULL, 0 },
	{ 0x4000800000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column v_ten = {
	{ 0x4002ULL, 0xa000000000000000ULL, 0 },
	{ 0x4002400000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column v_minus_eight = {
	{ 0xc002ULL, 0x8000000000000000ULL, 0 },
	{ 0xc002000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column v_zero = {
	{ 0x0000ULL, 0x0000000000000000ULL, 0 },
	{ 0x0000000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column v_minus_zero = {
	{ 0x8000ULL, 0x0000000000000000ULL, 0 },
	{ 0x8000000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column v_tenth = {
	{ 0x3ffbULL, 0xcccccccccccccccdULL, 0 },
	{ 0x3ffb999999999999ULL, 0x999999999999999aULL, 0 }
};
static const struct column v_huge = {
	{ 0x73e6ULL, 0xd1ba8323fe558c61ULL, 0 },
	{ 0x73e6a3750647fcabULL, 0x18c21ab905450cc3ULL, 0 }
};
static const struct column v_minus_huge = {
	{ 0xf3e6ULL, 0xd1ba8323fe558c61ULL, 0 },
	{ 0xf3e6a3750647fcabULL, 0x18c21ab905450cc3ULL, 0 }
};
static const struct column v_two_and_half = {
	{ 0x4000ULL, 0xa000000000000000ULL, 0 },
	{ 0x4000400000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column v_minus_two_and_half = {
	{ 0xc000ULL, 0xa000000000000000ULL, 0 },
	{ 0xc000400000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column v_minus_two_and_three_quarters = {
	{ 0xc000ULL, 0xb000000000000000ULL, 0 },
	{ 0xc000600000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column v_big_half = {
	{ 0x403dULL, 0x8000000000000001ULL, 0 },
	{ 0x403d000000000000ULL, 0x0002000000000000ULL, 0 }
};
static const struct column v_hundred_and_half = {
	{ 0x4005ULL, 0xc900000000000000ULL, 0 },
	{ 0x4005920000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column v_one_up = {
	{ 0x3fffULL, 0x8000000000000001ULL, 0 },
	{ 0x3fff000000000000ULL, 0x0000000000000001ULL, 0 }
};
static const struct column v_one_down = {
	{ 0x3ffeULL, 0xfffffffffffffffeULL, 0 },
	{ 0x3ffeffffffffffffULL, 0xfffffffffffffffeULL, 0 }
};
static const struct column v_maximum = {
	{ 0x7ffeULL, 0xffffffffffffffffULL, 0 },
	{ 0x7ffeffffffffffffULL, 0xffffffffffffffffULL, 0 }
};
static const struct column v_minus_maximum = {
	{ 0xfffeULL, 0xffffffffffffffffULL, 0 },
	{ 0xfffeffffffffffffULL, 0xffffffffffffffffULL, 0 }
};
static const struct column v_minimum = {
	{ 0x0001ULL, 0x8000000000000000ULL, 0 },
	{ 0x0001000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column v_least = {
	{ 0x0000ULL, 0x0000000000000001ULL, 0 },
	{ 0x0000000000000000ULL, 0x0000000000000001ULL, 0 }
};
static const struct column v_minus_least = {
	{ 0x8000ULL, 0x0000000000000001ULL, 0 },
	{ 0x8000000000000000ULL, 0x0000000000000001ULL, 0 }
};
static const struct column v_infinity = {
	{ 0x7fffULL, 0x8000000000000000ULL, 0 },
	{ 0x7fff000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column v_nan = {
	{ 0x7fffULL, 0xc000000000000000ULL, 0 },
	{ 0x7fff800000000000ULL, 0x0000000000000000ULL, 0 }
};

/* sqrtl, fmal, fmodl, remquol and ldexpl. */
static const struct column w_sqrt_two = {
	{ 0x3fffULL, 0xb504f333f9de6484ULL, 0 },
	{ 0x3fff6a09e667f3bcULL, 0xc908b2fb1366ea95ULL, 0 }
};
static const struct column w_sqrt_huge = {
	{ 0x59f2ULL, 0xe7b64e4de2fc4251ULL, 0 },
	{ 0x59f2cf6c9c9bc5f8ULL, 0x84a294e53edc9560ULL, 0 }
};
static const struct column w_fma_near_one = {
	{ 0xbf81ULL, 0x8000000000000000ULL, 0 },
	{ 0xbf1f000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column w_fma_tenth = {
	{ 0x3fbdULL, 0x8000000000000000ULL, 0 },
	{ 0x3f8d000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column w_fma_maximum = {
	{ 0x7ffeULL, 0xffffffffffffffffULL, 0 },
	{ 0x7ffeffffffffffffULL, 0xffffffffffffffffULL, 0 }
};
static const struct column w_fmod_huge = {
	{ 0x0000ULL, 0x0000000000000000ULL, 0 },
	{ 0x0000000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column w_fmod_minus_huge = {
	{ 0x8000ULL, 0x0000000000000000ULL, 0 },
	{ 0x8000000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column w_remquo_huge = {
	{ 0x0000ULL, 0x0000000000000000ULL, 0 },
	{ 0x0000000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct numbers q_remquo_huge = { 0, 0 };
static const struct column w_remquo_hundred = {
	{ 0xbfffULL, 0xc000000000000000ULL, 0 },
	{ 0xbfff800000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct numbers q_remquo_hundred = { 34, 34 };
static const struct column w_ldexp_subnormal = {
	{ 0x0000ULL, 0x0000200000000000ULL, 0 },
	{ 0x0000000040000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column w_ldexp_rounded = {
	{ 0x0000ULL, 0x0000200000000000ULL, 1 },
	{ 0x0000000040000000ULL, 0x0000000000000000ULL, 1 }
};
static const struct column w_ldexp_overflow = {
	{ 0x7fffULL, 0x8000000000000000ULL, 1 },
	{ 0x7fff000000000000ULL, 0x0000000000000000ULL, 1 }
};

/* frexpl, logbl and nextafterl. */
static const struct column w_frexp_huge = {
	{ 0x3ffeULL, 0xd1ba8323fe558c61ULL, 0 },
	{ 0x3ffea3750647fcabULL, 0x18c21ab905450cc3ULL, 0 }
};
static const struct numbers e_frexp_huge = { 13288, 13288 };
static const struct column w_frexp_least = {
	{ 0x3ffeULL, 0x8000000000000000ULL, 0 },
	{ 0x3ffe000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct numbers e_frexp_least = { -16444, -16493 };
static const struct column w_frexp_minus_eight = {
	{ 0xbffeULL, 0x8000000000000000ULL, 0 },
	{ 0xbffe000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct numbers e_frexp_minus_eight = { 4, 4 };
static const struct column w_logb_least = {
	{ 0xc00dULL, 0x807a000000000000ULL, 0 },
	{ 0xc00d01b800000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column w_logb_huge = {
	{ 0x400cULL, 0xcf9c000000000000ULL, 0 },
	{ 0x400c9f3800000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column w_logb_tenth = {
	{ 0xc001ULL, 0x8000000000000000ULL, 0 },
	{ 0xc001000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column w_next_after_one = {
	{ 0x3fffULL, 0x8000000000000001ULL, 0 },
	{ 0x3fff000000000000ULL, 0x0000000000000001ULL, 0 }
};
static const struct column w_next_after_minimum = {
	{ 0x0000ULL, 0x7fffffffffffffffULL, 1 },
	{ 0x0000ffffffffffffULL, 0xffffffffffffffffULL, 1 }
};
static const struct column w_next_after_maximum = {
	{ 0x7fffULL, 0x8000000000000000ULL, 1 },
	{ 0x7fff000000000000ULL, 0x0000000000000000ULL, 1 }
};

/* The integral values, modfl, fdiml and fmaxl. */
static const struct column w_rint_two_and_half = {
	{ 0x4000ULL, 0x8000000000000000ULL, 0 },
	{ 0x4000000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column w_trunc_two_and_half = {
	{ 0x4000ULL, 0x8000000000000000ULL, 0 },
	{ 0x4000000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column w_floor_two_and_half = {
	{ 0x4000ULL, 0x8000000000000000ULL, 0 },
	{ 0x4000000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column w_ceil_two_and_half = {
	{ 0x4000ULL, 0xc000000000000000ULL, 0 },
	{ 0x4000800000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column w_round_two_and_half = {
	{ 0x4000ULL, 0xc000000000000000ULL, 0 },
	{ 0x4000800000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column w_rint_minus_two_and_half = {
	{ 0xc000ULL, 0x8000000000000000ULL, 0 },
	{ 0xc000000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column w_trunc_minus_two_and_half = {
	{ 0xc000ULL, 0x8000000000000000ULL, 0 },
	{ 0xc000000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column w_floor_minus_two_and_half = {
	{ 0xc000ULL, 0xc000000000000000ULL, 0 },
	{ 0xc000800000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column w_ceil_minus_two_and_half = {
	{ 0xc000ULL, 0x8000000000000000ULL, 0 },
	{ 0xc000000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column w_round_minus_two_and_half = {
	{ 0xc000ULL, 0xc000000000000000ULL, 0 },
	{ 0xc000800000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column w_rint_big_half = {
	{ 0x403dULL, 0x8000000000000000ULL, 0 },
	{ 0x403d000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column w_trunc_big_half = {
	{ 0x403dULL, 0x8000000000000000ULL, 0 },
	{ 0x403d000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column w_floor_big_half = {
	{ 0x403dULL, 0x8000000000000000ULL, 0 },
	{ 0x403d000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column w_ceil_big_half = {
	{ 0x403dULL, 0x8000000000000002ULL, 0 },
	{ 0x403d000000000000ULL, 0x0004000000000000ULL, 0 }
};
static const struct column w_round_big_half = {
	{ 0x403dULL, 0x8000000000000002ULL, 0 },
	{ 0x403d000000000000ULL, 0x0004000000000000ULL, 0 }
};
static const struct column w_modf_whole = {
	{ 0xc000ULL, 0x8000000000000000ULL, 0 },
	{ 0xc000000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column w_modf_fraction = {
	{ 0xbffeULL, 0xc000000000000000ULL, 0 },
	{ 0xbffe800000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column w_fdim_three_one = {
	{ 0x4000ULL, 0x8000000000000000ULL, 0 },
	{ 0x4000000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column w_fdim_one_three = {
	{ 0x0000ULL, 0x0000000000000000ULL, 0 },
	{ 0x0000000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column w_fdim_one_minus_least = {
	{ 0x3fffULL, 0x8000000000000000ULL, 0 },
	{ 0x3fff000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column w_fmax_nan_one = {
	{ 0x3fffULL, 0x8000000000000000ULL, 0 },
	{ 0x3fff000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column w_fmax_zeros = {
	{ 0x0000ULL, 0x0000000000000000ULL, 0 },
	{ 0x0000000000000000ULL, 0x0000000000000000ULL, 0 }
};

/* printf of 0.1L, LDBL_MAX, LDBL_MIN and LDBL_TRUE_MIN. */
static const struct text p_e_tenth = {
	"1.000000e-01",
	"1.000000e-01"
};
static const struct text p_f_tenth = {
	"0.100000",
	"0.100000"
};
static const struct text p_g_tenth = {
	"0.1",
	"0.1"
};
static const struct text p_a_tenth = {
	"0x1.999999999999999ap-4",
	"0x1.999999999999999999999999999ap-4"
};
static const struct text p_e_maximum = {
	"1.189731e+4932",
	"1.189731e+4932"
};
static const struct long_text p_f_maximum = {
	{ 4940, 0x0b5504f9ff696824ULL, "1189731495357231765021263853030970205169" },
	{ 4940, 0x57c6effcdc03c1c8ULL, "1189731495357231765085759326628007016196" }
};
static const struct text p_g_maximum = {
	"1.18973e+4932",
	"1.18973e+4932"
};
static const struct text p_a_maximum = {
	"0x1.fffffffffffffffep+16383",
	"0x1.ffffffffffffffffffffffffffffp+16383"
};
static const struct text p_e_minimum = {
	"3.362103e-4932",
	"3.362103e-4932"
};
static const struct text p_f_minimum = {
	"0.000000",
	"0.000000"
};
static const struct text p_g_minimum = {
	"3.3621e-4932",
	"3.3621e-4932"
};
static const struct text p_a_minimum = {
	"0x1p-16382",
	"0x1p-16382"
};
static const struct text p_e_least = {
	"3.645200e-4951",
	"6.475175e-4966"
};
static const struct text p_f_least = {
	"0.000000",
	"0.000000"
};
static const struct text p_g_least = {
	"3.6452e-4951",
	"6.47518e-4966"
};
static const struct text p_a_least = {
	"0x1p-16445",
	"0x1p-16494"
};

/* The other three directions, for a <fenv.h> that defines them. */
#ifdef FE_TOWARDZERO
static const struct column d_read_tenth_zero = {
	{ 0x3ffbULL, 0xccccccccccccccccULL, 0 },
	{ 0x3ffb999999999999ULL, 0x9999999999999999ULL, 0 }
};
static const struct column d_read_minus_over_zero = {
	{ 0xfffeULL, 0xffffffffffffffffULL, 1 },
	{ 0xfffeffffffffffffULL, 0xffffffffffffffffULL, 1 }
};
static const struct column d_sqrt_two_zero = {
	{ 0x3fffULL, 0xb504f333f9de6484ULL, 0 },
	{ 0x3fff6a09e667f3bcULL, 0xc908b2fb1366ea95ULL, 0 }
};
static const struct column d_fma_tenth_zero = {
	{ 0x3fbdULL, 0x8000000000000000ULL, 0 },
	{ 0x3f8d000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column d_rint_two_and_half_zero = {
	{ 0x4000ULL, 0x8000000000000000ULL, 0 },
	{ 0x4000000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column d_rint_minus_two_and_half_zero = {
	{ 0xc000ULL, 0x8000000000000000ULL, 0 },
	{ 0xc000000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct text d_e_tenth_zero = {
	"1.000000e-01",
	"1.000000e-01"
};
#endif
#ifdef FE_DOWNWARD
static const struct column d_read_tenth_down = {
	{ 0x3ffbULL, 0xccccccccccccccccULL, 0 },
	{ 0x3ffb999999999999ULL, 0x9999999999999999ULL, 0 }
};
static const struct column d_read_minus_over_down = {
	{ 0xffffULL, 0x8000000000000000ULL, 1 },
	{ 0xffff000000000000ULL, 0x0000000000000000ULL, 1 }
};
static const struct column d_sqrt_two_down = {
	{ 0x3fffULL, 0xb504f333f9de6484ULL, 0 },
	{ 0x3fff6a09e667f3bcULL, 0xc908b2fb1366ea95ULL, 0 }
};
static const struct column d_fma_tenth_down = {
	{ 0x3fbdULL, 0x8000000000000000ULL, 0 },
	{ 0x3f8d000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column d_rint_two_and_half_down = {
	{ 0x4000ULL, 0x8000000000000000ULL, 0 },
	{ 0x4000000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column d_rint_minus_two_and_half_down = {
	{ 0xc000ULL, 0xc000000000000000ULL, 0 },
	{ 0xc000800000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct text d_e_tenth_down = {
	"1.000000e-01",
	"1.000000e-01"
};
#endif
#ifdef FE_UPWARD
static const struct column d_read_tenth_up = {
	{ 0x3ffbULL, 0xcccccccccccccccdULL, 0 },
	{ 0x3ffb999999999999ULL, 0x999999999999999aULL, 0 }
};
static const struct column d_read_minus_over_up = {
	{ 0xfffeULL, 0xffffffffffffffffULL, 1 },
	{ 0xfffeffffffffffffULL, 0xffffffffffffffffULL, 1 }
};
static const struct column d_sqrt_two_up = {
	{ 0x3fffULL, 0xb504f333f9de6485ULL, 0 },
	{ 0x3fff6a09e667f3bcULL, 0xc908b2fb1366ea96ULL, 0 }
};
static const struct column d_fma_tenth_up = {
	{ 0x3fbdULL, 0x8000000000000000ULL, 0 },
	{ 0x3f8d000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column d_rint_two_and_half_up = {
	{ 0x4000ULL, 0xc000000000000000ULL, 0 },
	{ 0x4000800000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct column d_rint_minus_two_and_half_up = {
	{ 0xc000ULL, 0x8000000000000000ULL, 0 },
	{ 0xc000000000000000ULL, 0x0000000000000000ULL, 0 }
};
static const struct text d_e_tenth_up = {
	"1.000001e-01",
	"1.000001e-01"
};
#endif

/* The inputs of strtold, wcstold and sscanf. */
static const struct reading readings[] = {
	{ "0.1", "0.1", &read_tenth },
	{ "1e4000", "1e4000", &read_huge },
	{ "1e5000", "1e5000", &read_over },
	{ "1e-4950", "1e-4950", &read_tiny },
	{ "0x1p-16445", "0x1p-16445", &read_x87_least },
	{ "0x1p-16494", "0x1p-16494", &read_quad_least }
};

/* How many checks were made and how many of them failed. */
static unsigned int checks;
static unsigned int failures;

/* The text of the last printf. */
static char written[TEXT_SIZE];

static void check_readings(void);
static void check_printing(void);
static void check_arithmetic(void);
static void check_exponents(void);
static void check_integrals(void);
static void check_directions(void);
static long double operand(const struct column *table);
static void check_value(const char *name, long double got, const struct column *table);
static void check_number(const char *name, long got, long want);
static void check_text(const char *name, const struct text *want);
static void check_long_text(const char *name, const struct long_text *want);

int
main(void)
{
	/* The conversions, then the functions, then the other directions. */
	check_readings();
	check_printing();
	check_arithmetic();
	check_exponents();
	check_integrals();
	check_directions();

	/* The counts decide the exit status. */
	printf("libc-longdouble: %u checks, %u failed\n", checks, failures);
	if (failures != 0U) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");

	return 0;
}

/* Reads every input with strtold, wcstold and sscanf. */
static void
check_readings(
	void)
{
	const struct reading *reading;
	wchar_t wide[WIDE_SIZE];
	wchar_t *wide_end;
	long double number;
	size_t index;
	size_t at;
	size_t length;
	char *end;
	int count;

	for (index = 0; index < sizeof(readings) / sizeof(readings[0]); index++) {
		reading = &readings[index];
		length = strlen(reading->text);

		/* The byte string, taken to its end. */
		errno = 0;
		number = strtold(reading->text, &end);
		check_value(reading->name, number, reading->want);
		check_number(reading->name, (long)(end - reading->text), (long)length);

		/* The same characters as a wide string. */
		for (at = 0; at <= length; at++)
			wide[at] = (wchar_t)reading->text[at];
		errno = 0;
		number = wcstold(wide, &wide_end);
		check_value(reading->name, number, reading->want);
		check_number(reading->name, (long)(wide_end - wide), (long)length);

		/* One item of sscanf. */
		number = 0;
		errno = 0;
		count = sscanf(reading->text, "%Lf", &number);
		check_value(reading->name, number, reading->want);
		check_number(reading->name, count, 1);
	}
}

/* Writes 0.1, LDBL_MAX, LDBL_MIN and LDBL_TRUE_MIN by %Le, %Lf, %Lg and %La. */
static void
check_printing(
	void)
{
	long double number;

	/* 0.1, which takes all the digits of the format. */
	number = operand(&v_tenth);
	(void)snprintf(written, sizeof(written), "%Le", number);
	check_text("%Le of 0.1", &p_e_tenth);
	(void)snprintf(written, sizeof(written), "%Lf", number);
	check_text("%Lf of 0.1", &p_f_tenth);
	(void)snprintf(written, sizeof(written), "%Lg", number);
	check_text("%Lg of 0.1", &p_g_tenth);
	(void)snprintf(written, sizeof(written), "%La", number);
	check_text("%La of 0.1", &p_a_tenth);

	/* The largest finite value; %f writes its whole integral part. */
	number = operand(&v_maximum);
	(void)snprintf(written, sizeof(written), "%Le", number);
	check_text("%Le of the maximum", &p_e_maximum);
	(void)snprintf(written, sizeof(written), "%Lf", number);
	check_long_text("%Lf of the maximum", &p_f_maximum);
	(void)snprintf(written, sizeof(written), "%Lg", number);
	check_text("%Lg of the maximum", &p_g_maximum);
	(void)snprintf(written, sizeof(written), "%La", number);
	check_text("%La of the maximum", &p_a_maximum);

	/* The smallest normal value. */
	number = operand(&v_minimum);
	(void)snprintf(written, sizeof(written), "%Le", number);
	check_text("%Le of the minimum", &p_e_minimum);
	(void)snprintf(written, sizeof(written), "%Lf", number);
	check_text("%Lf of the minimum", &p_f_minimum);
	(void)snprintf(written, sizeof(written), "%Lg", number);
	check_text("%Lg of the minimum", &p_g_minimum);
	(void)snprintf(written, sizeof(written), "%La", number);
	check_text("%La of the minimum", &p_a_minimum);

	/* The smallest subnormal value. */
	number = operand(&v_least);
	(void)snprintf(written, sizeof(written), "%Le", number);
	check_text("%Le of the least", &p_e_least);
	(void)snprintf(written, sizeof(written), "%Lf", number);
	check_text("%Lf of the least", &p_f_least);
	(void)snprintf(written, sizeof(written), "%Lg", number);
	check_text("%Lg of the least", &p_g_least);
	(void)snprintf(written, sizeof(written), "%La", number);
	check_text("%La of the least", &p_a_least);
}

/* sqrtl, fmal, fmodl, remquol, ldexpl, fdiml and fmaxl. */
static void
check_arithmetic(
	void)
{
	long double x;
	long double y;
	long double z;
	long double got;
	int quotient;

	/* Square roots. */
	x = operand(&v_two);
	errno = 0;
	got = sqrtl(x);
	check_value("sqrtl(2)", got, &w_sqrt_two);
	x = operand(&v_huge);
	errno = 0;
	got = sqrtl(x);
	check_value("sqrtl(1e4000)", got, &w_sqrt_huge);

	/* fmal rounds once: the product is kept exact, even above the maximum. */
	x = operand(&v_one_up);
	y = operand(&v_one_down);
	z = operand(&v_minus_one);
	errno = 0;
	got = fmal(x, y, z);
	check_value("fmal near 1", got, &w_fma_near_one);
	x = operand(&v_tenth);
	y = operand(&v_ten);
	errno = 0;
	got = fmal(x, y, z);
	check_value("fmal(0.1, 10, -1)", got, &w_fma_tenth);
	x = operand(&v_maximum);
	y = operand(&v_two);
	z = operand(&v_minus_maximum);
	errno = 0;
	got = fmal(x, y, z);
	check_value("fmal(MAX, 2, -MAX)", got, &w_fma_maximum);

	/* The remainders of a large value. */
	x = operand(&v_huge);
	y = operand(&v_three);
	errno = 0;
	got = fmodl(x, y);
	check_value("fmodl(1e4000, 3)", got, &w_fmod_huge);
	x = operand(&v_minus_huge);
	errno = 0;
	got = fmodl(x, y);
	check_value("fmodl(-1e4000, 3)", got, &w_fmod_minus_huge);
	x = operand(&v_huge);
	errno = 0;
	quotient = 0;
	got = remquol(x, y, &quotient);
	check_value("remquol(1e4000, 3)", got, &w_remquo_huge);
	check_number("remquol(1e4000, 3) quotient", quotient, *COLUMN_OF(&q_remquo_huge));
	x = operand(&v_hundred_and_half);
	errno = 0;
	quotient = 0;
	got = remquol(x, y, &quotient);
	check_value("remquol(100.5, 3)", got, &w_remquo_hundred);
	check_number("remquol(100.5, 3) quotient", quotient, *COLUMN_OF(&q_remquo_hundred));

	/* Scaling into the subnormal range and past the maximum. */
	x = operand(&v_one);
	errno = 0;
	got = ldexpl(x, -16400);
	check_value("ldexpl(1, -16400)", got, &w_ldexp_subnormal);
	errno = 0;
	got = ldexpl(x, 16384);
	check_value("ldexpl(1, 16384)", got, &w_ldexp_overflow);
	x = operand(&v_one_up);
	errno = 0;
	got = ldexpl(x, -16400);
	check_value("ldexpl(1 + ulp, -16400)", got, &w_ldexp_rounded);

	/* The positive difference and the larger of two. */
	x = operand(&v_three);
	y = operand(&v_one);
	errno = 0;
	got = fdiml(x, y);
	check_value("fdiml(3, 1)", got, &w_fdim_three_one);
	errno = 0;
	got = fdiml(y, x);
	check_value("fdiml(1, 3)", got, &w_fdim_one_three);
	x = operand(&v_minus_least);
	errno = 0;
	got = fdiml(y, x);
	check_value("fdiml(1, -TRUE_MIN)", got, &w_fdim_one_minus_least);
	x = operand(&v_nan);
	errno = 0;
	got = fmaxl(x, y);
	check_value("fmaxl(NaN, 1)", got, &w_fmax_nan_one);
	x = operand(&v_minus_zero);
	y = operand(&v_zero);
	errno = 0;
	got = fmaxl(x, y);
	check_value("fmaxl(-0, +0)", got, &w_fmax_zeros);
}

/* frexpl, logbl and nextafterl. */
static void
check_exponents(
	void)
{
	long double x;
	long double y;
	long double got;
	int exponent;

	/* The fraction and the exponent of frexpl. */
	x = operand(&v_huge);
	errno = 0;
	exponent = 0;
	got = frexpl(x, &exponent);
	check_value("frexpl(1e4000)", got, &w_frexp_huge);
	check_number("frexpl(1e4000) exponent", exponent, *COLUMN_OF(&e_frexp_huge));
	x = operand(&v_least);
	errno = 0;
	exponent = 0;
	got = frexpl(x, &exponent);
	check_value("frexpl(TRUE_MIN)", got, &w_frexp_least);
	check_number("frexpl(TRUE_MIN) exponent", exponent, *COLUMN_OF(&e_frexp_least));
	x = operand(&v_minus_eight);
	errno = 0;
	exponent = 0;
	got = frexpl(x, &exponent);
	check_value("frexpl(-8)", got, &w_frexp_minus_eight);
	check_number("frexpl(-8) exponent", exponent, *COLUMN_OF(&e_frexp_minus_eight));

	/* The exponents as values. */
	x = operand(&v_least);
	errno = 0;
	got = logbl(x);
	check_value("logbl(TRUE_MIN)", got, &w_logb_least);
	x = operand(&v_huge);
	errno = 0;
	got = logbl(x);
	check_value("logbl(1e4000)", got, &w_logb_huge);
	x = operand(&v_tenth);
	errno = 0;
	got = logbl(x);
	check_value("logbl(0.1)", got, &w_logb_tenth);

	/* The neighbours, into the subnormal range and past the maximum too. */
	x = operand(&v_one);
	y = operand(&v_two);
	errno = 0;
	got = nextafterl(x, y);
	check_value("nextafterl(1, 2)", got, &w_next_after_one);
	x = operand(&v_minimum);
	y = operand(&v_zero);
	errno = 0;
	got = nextafterl(x, y);
	check_value("nextafterl(MIN, 0)", got, &w_next_after_minimum);
	x = operand(&v_maximum);
	y = operand(&v_infinity);
	errno = 0;
	got = nextafterl(x, y);
	check_value("nextafterl(MAX, inf)", got, &w_next_after_maximum);
}

/* The functions that round to an integral value, lrintl and modfl. */
static void
check_integrals(
	void)
{
	long double x;
	long double whole;
	long double got;
	long number;

	/* Each way of rounding a tie above zero. */
	x = operand(&v_two_and_half);
	errno = 0;
	got = rintl(x);
	check_value("rintl(2.5)", got, &w_rint_two_and_half);
	got = truncl(x);
	check_value("truncl(2.5)", got, &w_trunc_two_and_half);
	got = floorl(x);
	check_value("floorl(2.5)", got, &w_floor_two_and_half);
	got = ceill(x);
	check_value("ceill(2.5)", got, &w_ceil_two_and_half);
	got = roundl(x);
	check_value("roundl(2.5)", got, &w_round_two_and_half);

	/* And below zero. */
	x = operand(&v_minus_two_and_half);
	got = rintl(x);
	check_value("rintl(-2.5)", got, &w_rint_minus_two_and_half);
	got = truncl(x);
	check_value("truncl(-2.5)", got, &w_trunc_minus_two_and_half);
	got = floorl(x);
	check_value("floorl(-2.5)", got, &w_floor_minus_two_and_half);
	got = ceill(x);
	check_value("ceill(-2.5)", got, &w_ceil_minus_two_and_half);
	got = roundl(x);
	check_value("roundl(-2.5)", got, &w_round_minus_two_and_half);
	number = lrintl(x);
	check_number("lrintl(-2.5)", number, -2);

	/* 2^62 + 0.5 is exact in both formats; the tie goes to the even 2^62. */
	x = operand(&v_big_half);
	got = rintl(x);
	check_value("rintl(2^62 + 0.5)", got, &w_rint_big_half);
	got = truncl(x);
	check_value("truncl(2^62 + 0.5)", got, &w_trunc_big_half);
	got = floorl(x);
	check_value("floorl(2^62 + 0.5)", got, &w_floor_big_half);
	got = ceill(x);
	check_value("ceill(2^62 + 0.5)", got, &w_ceil_big_half);
	got = roundl(x);
	check_value("roundl(2^62 + 0.5)", got, &w_round_big_half);
	number = lrintl(x);
	check_number("lrintl(2^62 + 0.5)", number, 4611686018427387904L);

	/* The two parts of modfl keep the sign. */
	x = operand(&v_minus_two_and_three_quarters);
	errno = 0;
	got = modfl(x, &whole);
	check_value("modfl(-2.75) fraction", got, &w_modf_fraction);
	check_value("modfl(-2.75) whole", whole, &w_modf_whole);
}

/* The other three rounding directions, when <fenv.h> defines them. */
static void
check_directions(
	void)
{
#if defined(FE_TOWARDZERO) || defined(FE_DOWNWARD) || defined(FE_UPWARD)
	long double x;
	long double y;
	long double z;
	long double got;
	int status;
#endif

#ifdef FE_TOWARDZERO
	/* Toward zero. */
	status = fesetround(FE_TOWARDZERO);
	check_number("fesetround toward zero", status, 0);
	errno = 0;
	got = strtold("0.1", NULL);
	check_value("strtold toward zero", got, &d_read_tenth_zero);
	errno = 0;
	got = strtold("-1e5000", NULL);
	check_value("strtold toward zero over", got, &d_read_minus_over_zero);
	x = operand(&v_two);
	errno = 0;
	got = sqrtl(x);
	check_value("sqrtl toward zero", got, &d_sqrt_two_zero);
	x = operand(&v_tenth);
	y = operand(&v_ten);
	z = operand(&v_minus_one);
	errno = 0;
	got = fmal(x, y, z);
	check_value("fmal toward zero", got, &d_fma_tenth_zero);
	x = operand(&v_two_and_half);
	got = rintl(x);
	check_value("rintl(2.5) toward zero", got, &d_rint_two_and_half_zero);
	x = operand(&v_minus_two_and_half);
	got = rintl(x);
	check_value("rintl(-2.5) toward zero", got, &d_rint_minus_two_and_half_zero);
	x = operand(&v_tenth);
	(void)snprintf(written, sizeof(written), "%Le", x);
	check_text("%Le toward zero", &d_e_tenth_zero);
#endif

#ifdef FE_DOWNWARD
	/* Downward. */
	status = fesetround(FE_DOWNWARD);
	check_number("fesetround downward", status, 0);
	errno = 0;
	got = strtold("0.1", NULL);
	check_value("strtold downward", got, &d_read_tenth_down);
	errno = 0;
	got = strtold("-1e5000", NULL);
	check_value("strtold downward over", got, &d_read_minus_over_down);
	x = operand(&v_two);
	errno = 0;
	got = sqrtl(x);
	check_value("sqrtl downward", got, &d_sqrt_two_down);
	x = operand(&v_tenth);
	y = operand(&v_ten);
	z = operand(&v_minus_one);
	errno = 0;
	got = fmal(x, y, z);
	check_value("fmal downward", got, &d_fma_tenth_down);
	x = operand(&v_two_and_half);
	got = rintl(x);
	check_value("rintl(2.5) downward", got, &d_rint_two_and_half_down);
	x = operand(&v_minus_two_and_half);
	got = rintl(x);
	check_value("rintl(-2.5) downward", got, &d_rint_minus_two_and_half_down);
	x = operand(&v_tenth);
	(void)snprintf(written, sizeof(written), "%Le", x);
	check_text("%Le downward", &d_e_tenth_down);
#endif

#ifdef FE_UPWARD
	/* Upward. */
	status = fesetround(FE_UPWARD);
	check_number("fesetround upward", status, 0);
	errno = 0;
	got = strtold("0.1", NULL);
	check_value("strtold upward", got, &d_read_tenth_up);
	errno = 0;
	got = strtold("-1e5000", NULL);
	check_value("strtold upward over", got, &d_read_minus_over_up);
	x = operand(&v_two);
	errno = 0;
	got = sqrtl(x);
	check_value("sqrtl upward", got, &d_sqrt_two_up);
	x = operand(&v_tenth);
	y = operand(&v_ten);
	z = operand(&v_minus_one);
	errno = 0;
	got = fmal(x, y, z);
	check_value("fmal upward", got, &d_fma_tenth_up);
	x = operand(&v_two_and_half);
	got = rintl(x);
	check_value("rintl(2.5) upward", got, &d_rint_two_and_half_up);
	x = operand(&v_minus_two_and_half);
	got = rintl(x);
	check_value("rintl(-2.5) upward", got, &d_rint_minus_two_and_half_up);
	x = operand(&v_tenth);
	(void)snprintf(written, sizeof(written), "%Le", x);
	check_text("%Le upward", &d_e_tenth_up);
#endif

	/* Back to the direction the other checks expect. */
#if defined(FE_TOWARDZERO) || defined(FE_DOWNWARD) || defined(FE_UPWARD)
	(void)fesetround(FE_TONEAREST);
#endif
}

/*
 * The long double of this machine's column.  The words go through volatile
 * objects, so that the compiler cannot compute a call on them itself.
 */
static long double
operand(
	const struct column *table)
{
	const struct value *value;
	volatile uint64_t low;
	volatile uint64_t high;
	union layout layout;

	value = COLUMN_OF(table);
	low = value->low;
	high = value->high;
	memset(&layout, 0, sizeof(layout));
	layout.word[0] = low;
	layout.word[1] = high;

	return layout.number;
}

/*
 * Checks the bits of a result and errno, which was set to 0 before the call
 * when the call may set it.
 */
static void
check_value(
	const char *name,
	long double got,
	const struct column *table)
{
	const struct value *want;
	union layout layout;
	uint64_t high;
	int error;
	int expected;

	/* errno first, before anything here can change it. */
	error = errno;
	want = COLUMN_OF(table);
	expected = 0;
	if (want->range != 0)
		expected = ERANGE;

	/* The stored words; the x87 format has 16 bits in the upper one. */
	memset(&layout, 0, sizeof(layout));
	layout.number = got;
	high = layout.word[1];
#if LDBL_MANT_DIG == 64
	high &= 0xffffU;
#endif

	checks++;
	if (high != want->high || layout.word[0] != want->low) {
		failures++;
		printf("%s: got %016llx %016llx want %016llx %016llx\n", name, (unsigned long long)high, (unsigned long long)layout.word[0],
		       (unsigned long long)want->high, (unsigned long long)want->low);
	}

	checks++;
	if (error != expected) {
		failures++;
		printf("%s: errno %d want %d\n", name, error, expected);
	}
}

/* Checks one integer. */
static void
check_number(
	const char *name,
	long got,
	long want)
{
	checks++;
	if (got != want) {
		failures++;
		printf("%s: got %ld want %ld\n", name, got, want);
	}
}

/* Checks the text of the last printf. */
static void
check_text(
	const char *name,
	const struct text *want)
{
	const char *expected;
	int differs;

	expected = *COLUMN_OF(want);
	differs = strcmp(written, expected);
	checks++;
	if (differs != 0) {
		failures++;
		printf("%s: got %.100s want %.100s\n", name, written, expected);
	}
}

/* Checks the length, the hash and the beginning of the text of the last printf. */
static void
check_long_text(
	const char *name,
	const struct long_text *want)
{
	const struct long_value *expected;
	uint64_t hash;
	size_t length;
	size_t head;
	size_t at;
	int differs;

	expected = COLUMN_OF(want);
	length = strlen(written);
	head = strlen(expected->head);

	/* FNV-1a, 64 bits. */
	hash = UINT64_C(0xcbf29ce484222325);
	for (at = 0; at < length; at++) {
		hash ^= (unsigned char)written[at];
		hash *= UINT64_C(0x100000001b3);
	}

	differs = strncmp(written, expected->head, head);
	checks++;
	if (length != expected->length || hash != expected->hash || differs != 0) {
		failures++;
		printf("%s: got %zu characters %.64s want %zu characters %s\n", name, length, written, expected->length, expected->head);
	}
}

#else

int
main(void)
{
	printf("libc-longdouble: long double is double here, nothing to check\n");

	return 0;
}

#endif
