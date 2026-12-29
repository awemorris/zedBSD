/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks that the mathematical library objects do not raise spurious
 * floating-point exception flags on ordinary inputs, and still raise the
 * flags that IEEE 754 and C17 require.
 *
 * Every mathematical and floating-point environment function is linked from
 * this tree's own objects with its symbol prefixed by zed_, so the host's
 * math library is never called.  Volatile operands keep the test compiler
 * from folding any call at compile time.
 */

#include <stdio.h>

#include "include/libc/fenv.h"

/* The prefixed entry points of the tree's floating-point environment. */
int zed_feclearexcept(int);
int zed_fetestexcept(int);
int zed_fesetenv(const fenv_t *);

/* The prefixed entry points of the tree's mathematical library. */
double zed_sqrt(double);
double zed_log(double);
double zed_log2(double);
double zed_log10(double);
double zed_log1p(double);
double zed_cbrt(double);
double zed_asinh(double);
double zed_acosh(double);
double zed_floor(double);
double zed_ceil(double);
double zed_trunc(double);
double zed_exp(double);

/* Counts the checks performed and the ones that did not match. */
static int checks;
static int failed;

static int call_flags(double (*func)(double), double input);
static void check_flag_clear(double (*func)(double), double input, int forbidden, const char *name);
static void check_flag_set(double (*func)(double), double input, int required, const char *name);

/*
 * Runs every exception-flag check and reports the verdict.
 */
int
main(void)
{
	/* Starts from the default floating-point environment. */
	zed_fesetenv(FE_DFL_ENV);

	/* Ordinary large and exact arguments must not raise FE_OVERFLOW. */
	check_flag_clear(zed_sqrt, 1e10, FE_OVERFLOW, "sqrt(1e10) no FE_OVERFLOW");
	check_flag_clear(zed_log, 1e300, FE_OVERFLOW, "log(1e300) no FE_OVERFLOW");
	check_flag_clear(zed_log2, 1e300, FE_OVERFLOW, "log2(1e300) no FE_OVERFLOW");
	check_flag_clear(zed_log10, 1e300, FE_OVERFLOW, "log10(1e300) no FE_OVERFLOW");
	check_flag_clear(zed_log1p, 1e300, FE_OVERFLOW, "log1p(1e300) no FE_OVERFLOW");
	check_flag_clear(zed_cbrt, 1e300, FE_OVERFLOW, "cbrt(1e300) no FE_OVERFLOW");
	check_flag_clear(zed_asinh, 1e300, FE_OVERFLOW, "asinh(1e300) no FE_OVERFLOW");
	check_flag_clear(zed_acosh, 1e300, FE_OVERFLOW, "acosh(1e300) no FE_OVERFLOW");

	/* Exact square root and already-integral values must not raise FE_INEXACT. */
	check_flag_clear(zed_sqrt, 1e10, FE_INEXACT, "sqrt(1e10) no FE_INEXACT");
	check_flag_clear(zed_floor, 1e19, FE_INEXACT, "floor(1e19) no FE_INEXACT");
	check_flag_clear(zed_ceil, 1e19, FE_INEXACT, "ceil(1e19) no FE_INEXACT");
	check_flag_clear(zed_trunc, 1e19, FE_INEXACT, "trunc(1e19) no FE_INEXACT");

	/* Operations that genuinely raise an exception must still raise it. */
	check_flag_set(zed_sqrt, 2.0, FE_INEXACT, "sqrt(2.0) raises FE_INEXACT");
	check_flag_set(zed_sqrt, -1.0, FE_INVALID, "sqrt(-1.0) raises FE_INVALID");
	check_flag_set(zed_log, 0.0, FE_DIVBYZERO, "log(0.0) raises FE_DIVBYZERO");
	check_flag_set(zed_exp, 1000.0, FE_OVERFLOW, "exp(1000.0) raises FE_OVERFLOW");

	/* Reports the totals to the driver script. */
	printf("checks: %d, failures: %d\n", checks, failed);

	/* Reports failure if any check did not match. */
	if (failed != 0)
		return 1;

	/* Succeeded: every exception check passed. */
	return 0;
}

/* Clears all flags, calls func on input, and returns the flags raised. */
static int
call_flags(
	double (*func)(double),
	double input)
{
	volatile double argument;
	volatile double result;
	int flags;

	/* Clears the accrued exception flags before the call. */
	zed_feclearexcept(FE_ALL_EXCEPT);

	/* Calls the library function through a volatile argument and sink. */
	argument = input;
	result = func(argument);
	(void)result;

	/* Reads the flags that the call raised. */
	flags = zed_fetestexcept(FE_ALL_EXCEPT);

	/* Returns the observed exception mask. */
	return flags;
}

/* Records a failure if any forbidden flag was raised by func(input). */
static void
check_flag_clear(
	double (*func)(double),
	double input,
	int forbidden,
	const char *name)
{
	int flags;

	/* Evaluates the function and observes its raised flags. */
	flags = call_flags(func, input);
	checks++;

	/* Reports a spurious exception flag. */
	if ((flags & forbidden) != 0) {
		failed++;
		printf("FAIL: %s: flags=0x%x forbidden=0x%x\n", name, flags, forbidden);
	}
}

/* Records a failure if a required flag was not raised by func(input). */
static void
check_flag_set(
	double (*func)(double),
	double input,
	int required,
	const char *name)
{
	int flags;

	/* Evaluates the function and observes its raised flags. */
	flags = call_flags(func, input);
	checks++;

	/* Reports a missing exception flag. */
	if ((flags & required) != required) {
		failed++;
		printf("FAIL: %s: flags=0x%x required=0x%x\n", name, flags, required);
	}
}
