/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the host tests of the long double code share: checks, random operands,
 * and an oracle that knows the correct results.
 *
 * The oracle computes with MPFR and encodes and decodes values by itself, so
 * no expected value comes from the code under test.  MPFR rounds a result to
 * P bits with a practically unlimited exponent range, which is the definition
 * of tininess after rounding, and mpfr_subnormalize then gives the result of
 * the format without rounding twice.  oracle-test.c compares the oracle with
 * the host's x87 unit and with the binary128 functions of the host's library.
 */

#ifndef LIBC_LONGDOUBLE_TESTLIB_H
#define LIBC_LONGDOUBLE_TESTLIB_H

#include <stdint.h>
#include <stdio.h>
#include <gmp.h>
#include <mpfr.h>

#include "src/libc/fpformat.h"
#include "tests/libc-longdouble/stub.h"

/* How many ordinary directions there are: loops go from 0 to ZFP_MODES - 1. */
#define ZFP_MODES 4

/* A correct result: the encoding, and the ZFP_ status bits it comes with. */
struct oracle_value {
	struct zfp_bits bits;
	unsigned int status;
};

/* Prepares MPFR and the random numbers; called first in every main. */
void test_start(const char *name);

/*
 * Prints "<name>: N checks, F failed" and returns the exit status of main.
 * No check at all counts as a failure.
 */
int test_finish(void);

/*
 * Counts one check.  When condition is 0 it prints the message (printf style)
 * and counts a failure; only the first 40 failures are printed.
 */
void check(int condition, const char *message, ...) __attribute__((format(printf, 2, 3)));

/* Checks that two encodings are the same bits. */
void check_bits(struct zfp_bits got, struct zfp_bits want, const char *message, ...) __attribute__((format(printf, 3, 4)));

/*
 * Checks what the library reported since zed_reset: the exceptions (ZED_FE_
 * bits, raised with one call of feraiseexcept at most) and errno, where
 * want_errno 0 means that errno was not touched.
 */
void check_report(unsigned int want_exceptions, int want_errno, const char *message, ...) __attribute__((format(printf, 3, 4)));

/* The exceptions (ZED_FE_ bits) that go with ZFP_ status bits. */
unsigned int exceptions_of(unsigned int status);

/* zed_erange for a status with ZFP_OVERFLOW or ZFP_UNDERFLOW, and 0 otherwise. */
int errno_of(unsigned int status);

/* The four formats, their names, and the names of the directions. */
extern const struct zfp_format *const all_formats[4];
extern const struct zfp_format *const long_formats[2];
const char *format_name(const struct zfp_format *format);
const char *mode_name(int mode);

/* Builds an encoding from its two halves. */
struct zfp_bits make_bits(uint64_t high, uint64_t low);

/*
 * Builds a value of a format from its parts, without the code under test: the
 * magnitude significand * 2^(exponent - (P - 1)) with significand below 2^P
 * given as two halves.  A significand without its leading bit is only allowed
 * with exponent emin (a subnormal value).
 */
struct zfp_bits make_value(const struct zfp_format *format, unsigned int sign, int exponent, uint64_t high, uint64_t low);

/* The special values, written from the definitions of the formats. */
struct zfp_bits make_zero(const struct zfp_format *format, unsigned int sign);
struct zfp_bits make_infinity(const struct zfp_format *format, unsigned int sign);
struct zfp_bits make_maximum(const struct zfp_format *format, unsigned int sign);
struct zfp_bits make_smallest_normal(const struct zfp_format *format, unsigned int sign);
struct zfp_bits make_smallest(const struct zfp_format *format, unsigned int sign);

/* A NaN with a payload of the low 32 fraction bits; quiet is 1 or 0 (then payload is not 0). */
struct zfp_bits make_nan(const struct zfp_format *format, unsigned int sign, int quiet, uint32_t payload);

/* A small integer, exactly. */
struct zfp_bits make_integer(const struct zfp_format *format, int64_t value);

/* Random numbers, the same in every run. */
uint64_t random_64(void);
uint64_t random_below(uint64_t limit);

/*
 * A random finite value that is not 0, of either sign, whose leading bit
 * weighs 2^lowest to 2^highest (both are cut to the range of the format; a
 * lowest below emin gives subnormal values).  Its significand is one of
 * several kinds: any bits, a few bits, long runs of ones or zeros.  Only
 * canonical encodings are made.
 */
struct zfp_bits random_value(const struct zfp_format *format, int lowest, int highest);

/* A random finite value over the whole range, with the ends of it often. */
struct zfp_bits random_any(const struct zfp_format *format);

/*
 * The oracle.
 *
 * Operands are finite unless a comment says otherwise.  mode is one of the
 * first four ZFP_ROUND_ values.
 */

/* Sets value, which the caller has initialized with at least P bits, to an encoding (an infinity too). */
void oracle_load(mpfr_ptr value, const struct zfp_format *format, struct zfp_bits bits);

/*
 * Turns a result into the format: rounded has exactly P bits of precision and
 * was rounded in the direction mode from the exact value, and ternary is what
 * MPFR returned for that.  rounded is changed.
 */
struct oracle_value oracle_finish(const struct zfp_format *format, int mode, mpfr_ptr rounded, int ternary);

/* The result zfp_round_pack must give; sticky stands for one half of the last bit of wide. */
struct oracle_value oracle_pack(const struct zfp_format *format, int mode, unsigned int sign, int64_t scale, const struct zfp_wide *wide, int sticky);

/*
 * The value of a decimal or 0x number that takes the whole text: no inf or nan
 * and no space, and an exponent of at most nine digits.
 */
struct oracle_value oracle_text(const struct zfp_format *format, int mode, const char *text);

/* x * y + z, the square root of x >= 0 or -0, x - y, and x * 2^n (n within 2^40). */
struct oracle_value oracle_fma(const struct zfp_format *format, int mode, struct zfp_bits x, struct zfp_bits y, struct zfp_bits z);
struct oracle_value oracle_sqrt(const struct zfp_format *format, int mode, struct zfp_bits x);
struct oracle_value oracle_subtract(const struct zfp_format *format, int mode, struct zfp_bits x, struct zfp_bits y);
struct oracle_value oracle_scale(const struct zfp_format *format, int mode, struct zfp_bits x, int64_t n);

/* x rounded to an integral value; mode may be ZFP_ROUND_NEAREST_AWAY.  status is ZFP_INEXACT when it changed. */
struct oracle_value oracle_integral(const struct zfp_format *format, int mode, struct zfp_bits x);

/* The remainders, for a finite y other than 0; quotient gets the low 31 bits of |n| with the sign of x / y. */
struct oracle_value oracle_fmod(const struct zfp_format *format, struct zfp_bits x, struct zfp_bits y);
struct oracle_value oracle_remquo(const struct zfp_format *format, struct zfp_bits x, struct zfp_bits y, int *quotient);

/*
 * The text of x by %e, %f or %g (conversion is that letter) with a precision,
 * as printf writes it with no flag.  Returns the number of characters, and
 * ends the program when size is too small.
 */
int oracle_print(char *output, size_t size, const struct zfp_format *format, int mode, struct zfp_bits x, char conversion, int precision);

/* -1, 0 or 1 as x is less than, equal to or greater than y; infinities are allowed. */
int oracle_compare(const struct zfp_format *format, struct zfp_bits x, struct zfp_bits y);

#endif
