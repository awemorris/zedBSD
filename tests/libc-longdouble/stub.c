/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * errno, the exceptions and the rounding direction for the files under test.
 *
 * This file is compiled with the headers of zedBSD, and with the same renames
 * (-Dfegetround=zed_fegetround and so on) as the files it serves.
 */

#include <errno.h>
#include <fenv.h>
#include <locale.h>
#include <math.h>

#include "tests/libc-longdouble/stub.h"

/* The values stub.h gives to the tests are those of the library. */
_Static_assert(ZED_FE_INVALID == FE_INVALID, "FE_INVALID");
_Static_assert(ZED_FE_DIVBYZERO == FE_DIVBYZERO, "FE_DIVBYZERO");
_Static_assert(ZED_FE_OVERFLOW == FE_OVERFLOW, "FE_OVERFLOW");
_Static_assert(ZED_FE_UNDERFLOW == FE_UNDERFLOW, "FE_UNDERFLOW");
_Static_assert(ZED_FE_INEXACT == FE_INEXACT, "FE_INEXACT");

/* The library's errno, which __libc_errno_location points to. */
int zed_errno;

/* The exceptions raised and the calls counted since the last zed_reset. */
unsigned int zed_raised;
unsigned int zed_raise_calls;

/* The direction fegetround answers with, set by the tests. */
int zed_direction = FE_TONEAREST;
unsigned int zed_direction_reads;

/* The constants of zedBSD that the tests compare results with. */
const int zed_edom = EDOM;
const int zed_erange = ERANGE;
const int zed_fp_nan = FP_NAN;
const int zed_fp_infinite = FP_INFINITE;
const int zed_fp_zero = FP_ZERO;
const int zed_fp_subnormal = FP_SUBNORMAL;
const int zed_fp_normal = FP_NORMAL;
const int zed_fp_ilogb0 = FP_ILOGB0;
const int zed_fp_ilogbnan = FP_ILOGBNAN;

/* The directions <fenv.h> defines on this target. */
#ifdef FE_TOWARDZERO
const int zed_fe_towardzero = FE_TOWARDZERO;
#else
const int zed_fe_towardzero = -1;
#endif
#ifdef FE_DOWNWARD
const int zed_fe_downward = FE_DOWNWARD;
#else
const int zed_fe_downward = -1;
#endif
#ifdef FE_UPWARD
const int zed_fe_upward = FE_UPWARD;
#else
const int zed_fe_upward = -1;
#endif

/*
 * Clears what a call may have changed.
 */
void
zed_reset(void)
{
	/* No exception, no call counted, and an errno no function sets. */
	zed_errno = -77;
	zed_raised = 0U;
	zed_raise_calls = 0U;
	zed_direction_reads = 0U;
}

/*
 * Tells the library where its errno is.
 */
int *
__libc_errno_location(void)
{
	/* The one variable the tests read. */
	return &zed_errno;
}

/*
 * Records the exceptions the library raises.
 */
int
feraiseexcept(
	int exceptions)
{
	/* Adds them to those raised already. */
	zed_raised |= (unsigned int)exceptions;
	zed_raise_calls++;

	/* Succeeded: the exceptions are recorded. */
	return 0;
}

/*
 * Answers with the direction the test has chosen.
 */
int
fegetround(void)
{
	/* Counts the question: a function asks once per call. */
	zed_direction_reads++;

	/* The direction, whatever value the test wants the library to see. */
	return zed_direction;
}

/*
 * Answers the scanner's question about MB_CUR_MAX.
 */
size_t
__libc_mb_cur_max(void)
{
	/* The tests run in the C locale, whose characters are single bytes. */
	return 1U;
}
