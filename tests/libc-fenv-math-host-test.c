/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks directed-rounding behavior of src/libc/math (rint, nearbyint,
 * lrint, fma, fmaf, fdim, nextafter, __libm_narrow, __libm_pack) against
 * src/libc/fenv.c on the host without linking the host's libm.
 */

#include <float.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Values from include/libc/fenv.h. */
#define ZED_FE_INVALID    0x01
#define ZED_FE_DIVBYZERO  0x02
#define ZED_FE_OVERFLOW   0x04
#define ZED_FE_UNDERFLOW  0x08
#define ZED_FE_INEXACT    0x10
#define ZED_FE_ALL_EXCEPT 0x1f

#define ZED_FE_TONEAREST  0
#define ZED_FE_TOWARDZERO 1
#define ZED_FE_DOWNWARD   2
#define ZED_FE_UPWARD     3

/* Tree functions prefixed with zed_ via objcopy. */
int zed_feclearexcept(int);
int zed_fegetround(void);
int zed_fesetround(int);
int zed_fetestexcept(int);

double zed_rint(double);
double zed_nearbyint(double);
long zed_lrint(double);
double zed_fma(double, double, double);
float zed_fmaf(float, float, float);
double zed_fdim(double, double);
double zed_nextafter(double, double);
float zed___libm_narrow(double);
double zed___libm_pack(unsigned int, int, uint64_t);
int *zed___libc_errno_location(void);
extern const int zed_zed_edom_value;
extern const int zed_zed_erange_value;

#define ZED_EDOM   zed_zed_edom_value
#define ZED_ERANGE zed_zed_erange_value

static int failures;

static uint64_t
double_bits(
	double value)
{
	uint64_t bits;

	/* Reads the IEEE binary64 encoding without strict-aliasing issues. */
	memcpy(&bits, &value, sizeof(bits));
	return bits;
}

static double
double_from_bits(
	uint64_t bits)
{
	double value;

	/* Builds the IEEE binary64 value from its encoding. */
	memcpy(&value, &bits, sizeof(value));
	return value;
}

static uint32_t
float_bits(
	float value)
{
	uint32_t bits;

	/* Reads the IEEE binary32 encoding. */
	memcpy(&bits, &value, sizeof(bits));
	return bits;
}

static void
reset_state(
	int mode)
{
	/* Clears flags and errno, and installs the requested rounding mode. */
	*zed___libc_errno_location() = 0;
	zed_feclearexcept(ZED_FE_ALL_EXCEPT);
	if (zed_fesetround(mode) != 0 || zed_fegetround() != mode) {
		printf("FAIL: fesetround(%d) failed\n", mode);
		failures++;
	}
}

static void
check_u64(
	const char *name,
	int mode,
	uint64_t got,
	uint64_t want,
	int want_except,
	int check_except,
	int want_errno)
{
	int raised;
	int err;

	/* Checks encoding, exception mask (exact or subset), and errno. */
	raised = zed_fetestexcept(ZED_FE_ALL_EXCEPT);
	err = *zed___libc_errno_location();
	if (got != want ||
	    (check_except != 0 && raised != want_except) ||
	    err != want_errno) {
		printf("FAIL: %s [mode=%d] got=0x%016llx want=0x%016llx "
		       "exc=0x%x want_exc=0x%x errno=%d want_errno=%d\n",
		       name,
		       mode,
		       (unsigned long long)got,
		       (unsigned long long)want,
		       raised,
		       want_except,
		       err,
		       want_errno);
		failures++;
	}
}

static void
check_u32(
	const char *name,
	int mode,
	uint32_t got,
	uint32_t want,
	int want_except,
	int check_except,
	int want_errno)
{
	int raised;
	int err;

	/* Checks binary32 encoding, exceptions, and errno. */
	raised = zed_fetestexcept(ZED_FE_ALL_EXCEPT);
	err = *zed___libc_errno_location();
	if (got != want ||
	    (check_except != 0 && raised != want_except) ||
	    err != want_errno) {
		printf("FAIL: %s [mode=%d] got=0x%08x want=0x%08x "
		       "exc=0x%x want_exc=0x%x errno=%d want_errno=%d\n",
		       name,
		       mode,
		       got,
		       want,
		       raised,
		       want_except,
		       err,
		       want_errno);
		failures++;
	}
}

static void
test_rounding_functions(void)
{
	static const int modes[4] = {
		ZED_FE_TONEAREST,
		ZED_FE_UPWARD,
		ZED_FE_DOWNWARD,
		ZED_FE_TOWARDZERO
	};
	static const double rint_pos25[4] = { 2.0, 3.0, 2.0, 2.0 };
	static const double rint_neg25[4] = { -2.0, -2.0, -3.0, -2.0 };
	static const double rint_pos05[4] = { 0.0, 1.0, 0.0, 0.0 };
	static const double rint_neg05[4] = { -0.0, -0.0, -1.0, -0.0 };
	static const long lrint_pos25[4] = { 2L, 3L, 2L, 2L };
	int i;
	long lres;
	int raised;
	int err;

	/* Checks rint, nearbyint, and lrint across all four rounding directions. */
	for (i = 0; i < 4; i++) {
		reset_state(modes[i]);
		check_u64("rint(2.5)",
			  modes[i],
			  double_bits(zed_rint(2.5)),
			  double_bits(rint_pos25[i]),
			  ZED_FE_INEXACT,
			  1,
			  0);

		reset_state(modes[i]);
		check_u64("rint(-2.5)",
			  modes[i],
			  double_bits(zed_rint(-2.5)),
			  double_bits(rint_neg25[i]),
			  ZED_FE_INEXACT,
			  1,
			  0);

		reset_state(modes[i]);
		check_u64("rint(0.5)",
			  modes[i],
			  double_bits(zed_rint(0.5)),
			  double_bits(rint_pos05[i]),
			  ZED_FE_INEXACT,
			  1,
			  0);

		reset_state(modes[i]);
		check_u64("rint(-0.5)",
			  modes[i],
			  double_bits(zed_rint(-0.5)),
			  double_bits(rint_neg05[i]),
			  ZED_FE_INEXACT,
			  1,
			  0);

		reset_state(modes[i]);
		check_u64("rint(2.0)",
			  modes[i],
			  double_bits(zed_rint(2.0)),
			  double_bits(2.0),
			  0,
			  1,
			  0);

		reset_state(modes[i]);
		check_u64("nearbyint(2.5)",
			  modes[i],
			  double_bits(zed_nearbyint(2.5)),
			  double_bits(rint_pos25[i]),
			  0,
			  1,
			  0);

		reset_state(modes[i]);
		lres = zed_lrint(2.5);
		raised = zed_fetestexcept(ZED_FE_ALL_EXCEPT);
		err = *zed___libc_errno_location();
		if (lres != lrint_pos25[i] || raised != ZED_FE_INEXACT || err != 0) {
			printf("FAIL: lrint(2.5) [mode=%d] got=%ld want=%ld exc=0x%x errno=%d\n",
			       modes[i],
			       lres,
			       lrint_pos25[i],
			       raised,
			       err);
			failures++;
		}

		reset_state(modes[i]);
		lres = zed_lrint(0x1p63);
		raised = zed_fetestexcept(ZED_FE_ALL_EXCEPT);
		err = *zed___libc_errno_location();
		if (lres != LONG_MIN || raised != ZED_FE_INVALID || err != ZED_EDOM) {
			printf("FAIL: lrint(0x1p63) [mode=%d] got=%ld exc=0x%x errno=%d\n",
			       modes[i],
			       lres,
			       raised,
			       err);
			failures++;
		}
	}
}

static void
test_fma_and_tininess(void)
{
	static const int modes[4] = {
		ZED_FE_TONEAREST,
		ZED_FE_UPWARD,
		ZED_FE_DOWNWARD,
		ZED_FE_TOWARDZERO
	};
	static const uint64_t fma_pos_bits[4] = {
		UINT64_C(0x3ff0000000000000),
		UINT64_C(0x3ff0000000000001),
		UINT64_C(0x3ff0000000000000),
		UINT64_C(0x3ff0000000000000)
	};
	static const uint64_t fma_neg_bits[4] = {
		UINT64_C(0xbff0000000000000),
		UINT64_C(0xbff0000000000000),
		UINT64_C(0xbff0000000000001),
		UINT64_C(0xbff0000000000000)
	};
	static const uint32_t fmaf_pos_bits[4] = {
		UINT32_C(0x3f800000),
		UINT32_C(0x3f800001),
		UINT32_C(0x3f800000),
		UINT32_C(0x3f800000)
	};
	static const uint32_t fmaf_neg_bits[4] = {
		UINT32_C(0xbf800000),
		UINT32_C(0xbf800000),
		UINT32_C(0xbf800001),
		UINT32_C(0xbf800000)
	};
	static const uint64_t cancel_zero_bits[4] = {
		UINT64_C(0x0000000000000000),
		UINT64_C(0x0000000000000000),
		UINT64_C(0x8000000000000000),
		UINT64_C(0x0000000000000000)
	};
	static const uint32_t cancel_zerof_bits[4] = {
		UINT32_C(0x00000000),
		UINT32_C(0x00000000),
		UINT32_C(0x80000000),
		UINT32_C(0x00000000)
	};
	static const uint64_t ta_bits[4] = {
		UINT64_C(0x0010000000000000),
		UINT64_C(0x0010000000000000),
		UINT64_C(0x000fffffffffffff),
		UINT64_C(0x000fffffffffffff)
	};
	static const int ta_exc[4] = {
		ZED_FE_INEXACT,
		ZED_FE_INEXACT,
		ZED_FE_UNDERFLOW | ZED_FE_INEXACT,
		ZED_FE_UNDERFLOW | ZED_FE_INEXACT
	};
	const int ta_err[4] = { 0, 0, ZED_ERANGE, ZED_ERANGE };
	static const uint64_t tb_bits[4] = {
		UINT64_C(0x0010000000000000),
		UINT64_C(0x0010000000000000),
		UINT64_C(0x000fffffffffffff),
		UINT64_C(0x000fffffffffffff)
	};
	static const int tb_exc[4] = {
		ZED_FE_UNDERFLOW | ZED_FE_INEXACT,
		ZED_FE_INEXACT,
		ZED_FE_UNDERFLOW | ZED_FE_INEXACT,
		ZED_FE_UNDERFLOW | ZED_FE_INEXACT
	};
	const int tb_err[4] = { ZED_ERANGE, 0, ZED_ERANGE, ZED_ERANGE };
	int i;

	/* Checks fma, fmaf, exact zero signs, and after-rounding tininess cases. */
	for (i = 0; i < 4; i++) {
		reset_state(modes[i]);
		check_u64("fma(1,1,0x1p-60)",
			  modes[i],
			  double_bits(zed_fma(1.0, 1.0, 0x1p-60)),
			  fma_pos_bits[i],
			  ZED_FE_INEXACT,
			  1,
			  0);

		reset_state(modes[i]);
		check_u64("fma(-1,1,-0x1p-60)",
			  modes[i],
			  double_bits(zed_fma(-1.0, 1.0, -0x1p-60)),
			  fma_neg_bits[i],
			  ZED_FE_INEXACT,
			  1,
			  0);

		reset_state(modes[i]);
		check_u64("fma(1,1,-1)",
			  modes[i],
			  double_bits(zed_fma(1.0, 1.0, -1.0)),
			  cancel_zero_bits[i],
			  0,
			  1,
			  0);

		reset_state(modes[i]);
		check_u64("fma(3,5,-15)",
			  modes[i],
			  double_bits(zed_fma(3.0, 5.0, -15.0)),
			  cancel_zero_bits[i],
			  0,
			  1,
			  0);

		reset_state(modes[i]);
		check_u64("fma(+0,1,-0)",
			  modes[i],
			  double_bits(zed_fma(0.0, 1.0, -0.0)),
			  cancel_zero_bits[i],
			  0,
			  1,
			  0);

		reset_state(modes[i]);
		check_u64("fma(-0,1,-0)",
			  modes[i],
			  double_bits(zed_fma(-0.0, 1.0, -0.0)),
			  UINT64_C(0x8000000000000000),
			  0,
			  1,
			  0);

		reset_state(modes[i]);
		check_u32("fmaf(1,1,0x1p-30)",
			  modes[i],
			  float_bits(zed_fmaf(1.0f, 1.0f, 0x1p-30f)),
			  fmaf_pos_bits[i],
			  ZED_FE_INEXACT,
			  1,
			  0);

		reset_state(modes[i]);
		check_u32("fmaf(-1,1,-0x1p-30)",
			  modes[i],
			  float_bits(zed_fmaf(-1.0f, 1.0f, -0x1p-30f)),
			  fmaf_neg_bits[i],
			  ZED_FE_INEXACT,
			  1,
			  0);

		reset_state(modes[i]);
		check_u32("fmaf(1,1,-1)",
			  modes[i],
			  float_bits(zed_fmaf(1.0f, 1.0f, -1.0f)),
			  cancel_zerof_bits[i],
			  0,
			  1,
			  0);

		reset_state(modes[i]);
		check_u64("T-a",
			  modes[i],
			  double_bits(zed_fma(-0x1p-3, 0x1p-1074, 0x1p-1022)),
			  ta_bits[i],
			  ta_exc[i],
			  1,
			  ta_err[i]);

		reset_state(modes[i]);
		check_u64("T-b",
			  modes[i],
			  double_bits(zed_fma(-0x1.8p-2, 0x1p-1074, 0x1p-1022)),
			  tb_bits[i],
			  tb_exc[i],
			  1,
			  tb_err[i]);
	}
}

static void
test_range_and_narrow(void)
{
	static const int modes[4] = {
		ZED_FE_TONEAREST,
		ZED_FE_UPWARD,
		ZED_FE_DOWNWARD,
		ZED_FE_TOWARDZERO
	};
	static const uint32_t narrow_a_bits[4] = {
		UINT32_C(0x7f800000),
		UINT32_C(0x7f800000),
		UINT32_C(0x7f7fffff),
		UINT32_C(0x7f7fffff)
	};
	static const int narrow_a_exc[4] = {
		ZED_FE_OVERFLOW | ZED_FE_INEXACT,
		ZED_FE_OVERFLOW | ZED_FE_INEXACT,
		ZED_FE_INEXACT,
		ZED_FE_INEXACT
	};
	const int narrow_a_err[4] = { ZED_ERANGE, ZED_ERANGE, 0, 0 };
	static const uint32_t narrow_b_bits[4] = {
		UINT32_C(0x7f800000),
		UINT32_C(0x7f800000),
		UINT32_C(0x7f7fffff),
		UINT32_C(0x7f7fffff)
	};
	static const uint32_t narrow_neg_bits[4] = {
		UINT32_C(0xff800000),
		UINT32_C(0xff7fffff),
		UINT32_C(0xff800000),
		UINT32_C(0xff7fffff)
	};
	static const uint64_t fdim_half_bits[4] = {
		UINT64_C(0x7ff0000000000000),
		UINT64_C(0x7ff0000000000000),
		UINT64_C(0x7fefffffffffffff),
		UINT64_C(0x7fefffffffffffff)
	};
	static const uint64_t fdim_full_bits[4] = {
		UINT64_C(0x7ff0000000000000),
		UINT64_C(0x7ff0000000000000),
		UINT64_C(0x7fefffffffffffff),
		UINT64_C(0x7fefffffffffffff)
	};
	static const uint64_t fdim_sub_bits[4] = {
		UINT64_C(0x7fefffffffffffff),
		UINT64_C(0x7ff0000000000000),
		UINT64_C(0x7fefffffffffffff),
		UINT64_C(0x7fefffffffffffff)
	};
	static const int fdim_sub_exc[4] = {
		ZED_FE_INEXACT,
		ZED_FE_OVERFLOW | ZED_FE_INEXACT,
		ZED_FE_INEXACT,
		ZED_FE_INEXACT
	};
	const int fdim_sub_err[4] = { 0, ZED_ERANGE, 0, 0 };
	static const uint64_t pack_pos_uf[4] = {
		UINT64_C(0x0000000000000000),
		UINT64_C(0x0000000000000001),
		UINT64_C(0x0000000000000000),
		UINT64_C(0x0000000000000000)
	};
	static const uint64_t pack_neg_uf[4] = {
		UINT64_C(0x8000000000000000),
		UINT64_C(0x8000000000000000),
		UINT64_C(0x8000000000000001),
		UINT64_C(0x8000000000000000)
	};
	int i;

	/* Checks __libm_narrow, fdim, nextafter, and __libm_pack underflow. */
	for (i = 0; i < 4; i++) {
		reset_state(modes[i]);
		check_u32("narrow(0x1.ffffffp127)",
			  modes[i],
			  float_bits(zed___libm_narrow(0x1.ffffffp127)),
			  narrow_a_bits[i],
			  narrow_a_exc[i],
			  1,
			  narrow_a_err[i]);

		reset_state(modes[i]);
		check_u32("narrow(0x1p128)",
			  modes[i],
			  float_bits(zed___libm_narrow(0x1p128)),
			  narrow_b_bits[i],
			  ZED_FE_OVERFLOW | ZED_FE_INEXACT,
			  1,
			  ZED_ERANGE);

		reset_state(modes[i]);
		check_u32("narrow(-0x1p128)",
			  modes[i],
			  float_bits(zed___libm_narrow(-0x1p128)),
			  narrow_neg_bits[i],
			  ZED_FE_OVERFLOW | ZED_FE_INEXACT,
			  1,
			  ZED_ERANGE);

		reset_state(modes[i]);
		check_u64("fdim(DBL_MAX,-0x1p970)",
			  modes[i],
			  double_bits(zed_fdim(DBL_MAX, -0x1p970)),
			  fdim_half_bits[i],
			  narrow_a_exc[i],
			  1,
			  narrow_a_err[i]);

		reset_state(modes[i]);
		check_u64("fdim(DBL_MAX,-0x1p971)",
			  modes[i],
			  double_bits(zed_fdim(DBL_MAX, -0x1p971)),
			  fdim_full_bits[i],
			  ZED_FE_OVERFLOW | ZED_FE_INEXACT,
			  1,
			  ZED_ERANGE);

		reset_state(modes[i]);
		check_u64("fdim(DBL_MAX,-0x1p-1074)",
			  modes[i],
			  double_bits(zed_fdim(DBL_MAX, -0x1p-1074)),
			  fdim_sub_bits[i],
			  fdim_sub_exc[i],
			  1,
			  fdim_sub_err[i]);

		reset_state(modes[i]);
		check_u64("nextafter(DBL_MAX,+inf)",
			  modes[i],
			  double_bits(zed_nextafter(DBL_MAX, double_from_bits(UINT64_C(0x7ff0000000000000)))),
			  UINT64_C(0x7ff0000000000000),
			  ZED_FE_OVERFLOW | ZED_FE_INEXACT,
			  1,
			  ZED_ERANGE);

		reset_state(modes[i]);
		check_u64("pack(+2^-1080)",
			  modes[i],
			  double_bits(zed___libm_pack(0U, -1080, UINT64_C(0x8000000000000000))),
			  pack_pos_uf[i],
			  ZED_FE_UNDERFLOW | ZED_FE_INEXACT,
			  1,
			  ZED_ERANGE);

		reset_state(modes[i]);
		check_u64("pack(-2^-1080)",
			  modes[i],
			  double_bits(zed___libm_pack(1U, -1080, UINT64_C(0x8000000000000000))),
			  pack_neg_uf[i],
			  ZED_FE_UNDERFLOW | ZED_FE_INEXACT,
			  1,
			  ZED_ERANGE);
	}

	/* Checks after-rounding tininess in __libm_narrow at FLT_MIN. */
	reset_state(ZED_FE_TONEAREST);
	check_u32("narrow(0x1.fffffep-127)",
		  ZED_FE_TONEAREST,
		  float_bits(zed___libm_narrow(0x1.fffffep-127)),
		  UINT32_C(0x00800000),
		  ZED_FE_UNDERFLOW | ZED_FE_INEXACT,
		  1,
		  ZED_ERANGE);

	reset_state(ZED_FE_TONEAREST);
	check_u32("narrow(0x1.ffffffp-127)",
		  ZED_FE_TONEAREST,
		  float_bits(zed___libm_narrow(0x1.ffffffp-127)),
		  UINT32_C(0x00800000),
		  ZED_FE_INEXACT,
		  1,
		  0);
}

int
main(void)
{
	/* Runs all directed-rounding math checks. */
	test_rounding_functions();
	test_fma_and_tininess();
	test_range_and_narrow();

	/* Reports the overall outcome. */
	if (failures != 0) {
		printf("failures: %d\n", failures);
		return 1;
	}
	printf("all checks passed\n");
	return 0;
}
