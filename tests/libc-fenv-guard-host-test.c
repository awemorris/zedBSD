/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the round-to-nearest guard on transcendental functions in libm across
 * all four IEEE 754 rounding directions on the host x86-64 CPU.
 *
 * All libm and fenv symbols are linked from this tree's own objects with a
 * zed_ prefix so the host's libm is never called.
 */

#include <complex.h>
#include <float.h>
#include <stdint.h>
#include <stdio.h>

#include "include/libc/fenv.h"

int zed_feclearexcept(int);
int zed_feraiseexcept(int);
int zed_fetestexcept(int);
int zed_fegetround(void);
int zed_fesetround(int);
int zed_fesetenv(const fenv_t *);

double zed_exp(double);
double zed_sin(double);
double zed_log(double);
double zed_pow(double, double);
double zed_atan(double);
double zed_sinh(double);
double zed_cbrt(double);
double zed_erf(double);
double zed_tgamma(double);
double zed_j0(double);
double complex zed_cexp(double complex);
double complex zed_csin(double complex);
double complex zed_cacos(double complex);

int *zed___libc_errno_location(void);
extern const int zed_erange_value;

static int checks;
static int failed;

/* Returns the IEEE 754 binary64 bit pattern of a double. */
static uint64_t
double_bits(
	double value)
{
	union {
		double d;
		uint64_t u;
	} shape;

	shape.d = value;
	return shape.u;
}

/* Records one exact bit-pattern check. */
static void
check_bits(
	uint64_t actual,
	uint64_t expected,
	const char *what)
{
	checks++;
	if (actual != expected) {
		failed++;
		printf("FAIL: %s: got 0x%016llx, want 0x%016llx\n",
		    what, (unsigned long long)actual, (unsigned long long)expected);
	}
}

/* Records one integer check. */
static void
check_int(
	int actual,
	int expected,
	const char *what)
{
	checks++;
	if (actual != expected) {
		failed++;
		printf("FAIL: %s: got %d, want %d\n", what, actual, expected);
	}
}

/* Checks that two finite doubles are within 1 ulp of each other. */
static void
check_within_one_ulp(
	double actual,
	double reference,
	const char *what)
{
	uint64_t a_bits;
	uint64_t r_bits;
	uint64_t diff;

	a_bits = double_bits(actual);
	r_bits = double_bits(reference);
	if (a_bits >= r_bits)
		diff = a_bits - r_bits;
	else
		diff = r_bits - a_bits;

	checks++;
	if (diff > 1ULL) {
		failed++;
		printf("FAIL: %s: ulp diff %llu (got 0x%016llx, ref 0x%016llx)\n",
		    what, (unsigned long long)diff,
		    (unsigned long long)a_bits, (unsigned long long)r_bits);
	}
}

/* Checks overflow and underflow boundary adjustments across all four modes. */
static void
test_overflow_underflow(void)
{
	static const int modes[4] = {
		FE_TONEAREST, FE_TOWARDZERO, FE_DOWNWARD, FE_UPWARD
	};
	static const uint64_t exp_over[4] = {
		0x7ff0000000000000ULL,
		0x7fefffffffffffffULL,
		0x7fefffffffffffffULL,
		0x7ff0000000000000ULL
	};
	static const uint64_t exp_under[4] = {
		0x0000000000000000ULL,
		0x0000000000000000ULL,
		0x0000000000000000ULL,
		0x0000000000000001ULL
	};
	volatile double thousand;
	volatile double neg_thousand;
	volatile double tiny_gamma;
	double result;
	int *errp;
	int flags;
	int i;

	thousand = 1000.0;
	neg_thousand = -1000.0;
	tiny_gamma = 0x1p-1030;
	errp = zed___libc_errno_location();

	/* Tests exp(1000), exp(-1000), and tgamma(0x1p-1030) in every mode. */
	for (i = 0; i < 4; i++) {
		check_int(zed_fesetround(modes[i]), 0, "fesetround");

		/* exp(1000) overflows with FE_OVERFLOW and ERANGE. */
		zed_feclearexcept(FE_ALL_EXCEPT);
		*errp = 0;
		result = zed_exp(thousand);
		flags = zed_fetestexcept(FE_ALL_EXCEPT);
		check_bits(double_bits(result), exp_over[i], "exp(1000)");
		check_int((flags & FE_OVERFLOW) != 0, 1, "exp(1000) FE_OVERFLOW");
		check_int(*errp, zed_erange_value, "exp(1000) ERANGE");
		check_int(zed_fegetround(), modes[i], "exp(1000) preserves round");

		/* exp(-1000) underflows with FE_UNDERFLOW and ERANGE. */
		zed_feclearexcept(FE_ALL_EXCEPT);
		*errp = 0;
		result = zed_exp(neg_thousand);
		flags = zed_fetestexcept(FE_ALL_EXCEPT);
		check_bits(double_bits(result), exp_under[i], "exp(-1000)");
		check_int((flags & FE_UNDERFLOW) != 0, 1, "exp(-1000) FE_UNDERFLOW");
		check_int(*errp, zed_erange_value, "exp(-1000) ERANGE");
		check_int(zed_fegetround(), modes[i], "exp(-1000) preserves round");

		/* tgamma(0x1p-1030) overflows with FE_OVERFLOW and ERANGE. */
		zed_feclearexcept(FE_ALL_EXCEPT);
		*errp = 0;
		result = zed_tgamma(tiny_gamma);
		flags = zed_fetestexcept(FE_ALL_EXCEPT);
		check_bits(double_bits(result), exp_over[i], "tgamma(0x1p-1030)");
		check_int((flags & FE_OVERFLOW) != 0, 1, "tgamma(0x1p-1030) FE_OVERFLOW");
		check_int(*errp, zed_erange_value, "tgamma(0x1p-1030) ERANGE");
		check_int(zed_fegetround(), modes[i], "tgamma(0x1p-1030) preserves round");
	}

	zed_fesetenv(FE_DFL_ENV);
}

/* Checks unary transcendental stability and flag/mode preservation. */
static void
check_unary_guarded(
	double (*fn)(double),
	double x,
	const char *name)
{
	static const int modes[4] = {
		FE_TONEAREST, FE_TOWARDZERO, FE_DOWNWARD, FE_UPWARD
	};
	volatile double vx;
	double ref;
	double val;
	int flags;
	int i;

	vx = x;

	/* Computes the reference value in round-to-nearest. */
	zed_fesetenv(FE_DFL_ENV);
	ref = fn(vx);

	/* Verifies accuracy, rounding restoration, and flag merging in all modes. */
	for (i = 0; i < 4; i++) {
		check_int(zed_fesetround(modes[i]), 0, name);
		zed_feclearexcept(FE_ALL_EXCEPT);
		zed_feraiseexcept(FE_DIVBYZERO);

		val = fn(vx);
		flags = zed_fetestexcept(FE_ALL_EXCEPT);
		check_within_one_ulp(val, ref, name);
		check_int(zed_fegetround(), modes[i], name);
		check_int((flags & FE_DIVBYZERO) != 0, 1, name);
	}

	zed_fesetenv(FE_DFL_ENV);
}

/* Checks two-argument and complex transcendental functions across modes. */
static void
test_transcendental_guards(void)
{
	static const int modes[4] = {
		FE_TONEAREST, FE_TOWARDZERO, FE_DOWNWARD, FE_UPWARD
	};
	volatile double two;
	volatile double half;
	volatile double complex z_one;
	volatile double complex z_half;
	double pow_ref;
	double pow_val;
	double complex cexp_ref;
	double complex cexp_val;
	double complex csin_ref;
	double complex csin_val;
	double complex cacos_ref;
	double complex cacos_val;
	int flags;
	int i;

	/* Checks single-argument functions across all four modes. */
	check_unary_guarded(zed_exp, 1.0, "exp(1)");
	check_unary_guarded(zed_sin, 1.0, "sin(1)");
	check_unary_guarded(zed_log, 2.0, "log(2)");
	check_unary_guarded(zed_atan, 1.0, "atan(1)");
	check_unary_guarded(zed_sinh, 1.0, "sinh(1)");
	check_unary_guarded(zed_cbrt, 2.0, "cbrt(2)");
	check_unary_guarded(zed_erf, 1.0, "erf(1)");
	check_unary_guarded(zed_j0, 1.0, "j0(1)");

	two = 2.0;
	half = 0.5;
	z_one = CMPLX(1.0, 1.0);
	z_half = CMPLX(0.5, 0.5);

	/* Computes reference values in round-to-nearest. */
	zed_fesetenv(FE_DFL_ENV);
	pow_ref = zed_pow(two, half);
	cexp_ref = zed_cexp(z_one);
	csin_ref = zed_csin(z_one);
	cacos_ref = zed_cacos(z_half);

	/* Verifies pow and complex functions across all four modes. */
	for (i = 0; i < 4; i++) {
		check_int(zed_fesetround(modes[i]), 0, "binary/complex fesetround");
		zed_feclearexcept(FE_ALL_EXCEPT);
		zed_feraiseexcept(FE_DIVBYZERO);

		pow_val = zed_pow(two, half);
		check_within_one_ulp(pow_val, pow_ref, "pow(2, 0.5)");
		check_int(zed_fegetround(), modes[i], "pow preserves round");
		flags = zed_fetestexcept(FE_ALL_EXCEPT);
		check_int((flags & FE_DIVBYZERO) != 0, 1, "pow merges flags");

		cexp_val = zed_cexp(z_one);
		check_within_one_ulp(__real__ cexp_val, __real__ cexp_ref, "cexp real");
		check_within_one_ulp(__imag__ cexp_val, __imag__ cexp_ref, "cexp imag");
		check_int(zed_fegetround(), modes[i], "cexp preserves round");

		csin_val = zed_csin(z_one);
		check_within_one_ulp(__real__ csin_val, __real__ csin_ref, "csin real");
		check_within_one_ulp(__imag__ csin_val, __imag__ csin_ref, "csin imag");
		check_int(zed_fegetround(), modes[i], "csin preserves round");

		cacos_val = zed_cacos(z_half);
		check_within_one_ulp(__real__ cacos_val, __real__ cacos_ref, "cacos real");
		check_within_one_ulp(__imag__ cacos_val, __imag__ cacos_ref, "cacos imag");
		check_int(zed_fegetround(), modes[i], "cacos preserves round");
		flags = zed_fetestexcept(FE_ALL_EXCEPT);
		check_int((flags & FE_DIVBYZERO) != 0, 1, "complex merges flags");
	}

	zed_fesetenv(FE_DFL_ENV);
}

int
main(void)
{
	test_overflow_underflow();
	test_transcendental_guards();

	printf("checks: %d, failures: %d\n", checks, failed);
	return failed == 0 ? 0 : 1;
}
