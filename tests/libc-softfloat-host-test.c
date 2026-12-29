/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Exercises IEEE 754 directed rounding, overflow saturation, underflow to
 * minimum subnormals, signed zero cancellation, and after-rounding tininess
 * across softfloat.c and softfloat128.c against src/libc/fenv.c.
 *
 * Every symbol under test is prefixed with zed_ so the host C library is left
 * untouched.  Expected bit patterns and exception flags are derived directly
 * from IEEE 754.
 */

#include <stdint.h>
#include <stdio.h>

#include "include/libc/fenv.h"

/* Object layout of binary128 in softfloat128.h. */
struct zsf128 {
	uint64_t high;
	uint64_t low;
};

/* Prefixed fenv.c entry points. */
int zed_feclearexcept(int);
int zed_fegetround(void);
int zed_fesetenv(const fenv_t *);
int zed_fesetround(int);
int zed_fetestexcept(int);

/* Prefixed softfloat.c entry points. */
uint32_t zed_zsf32_add(uint32_t, uint32_t);
uint32_t zed_zsf32_sub(uint32_t, uint32_t);
uint32_t zed_zsf32_mul(uint32_t, uint32_t);
uint32_t zed_zsf32_div(uint32_t, uint32_t);
uint64_t zed_zsf64_add(uint64_t, uint64_t);
uint64_t zed_zsf64_sub(uint64_t, uint64_t);
uint64_t zed_zsf64_mul(uint64_t, uint64_t);
uint64_t zed_zsf64_div(uint64_t, uint64_t);
uint32_t zed_zsf64_to_32(uint64_t);
uint32_t zed_zsf32_round_pack(unsigned int, int, uint64_t);
uint64_t zed_zsf64_round_pack(unsigned int, int, uint64_t);

/* Prefixed softfloat128.c entry points. */
struct zsf128 zed_zsf128_add(struct zsf128, struct zsf128);
struct zsf128 zed_zsf128_sub(struct zsf128, struct zsf128);
struct zsf128 zed_zsf128_mul(struct zsf128, struct zsf128);
struct zsf128 zed_zsf128_div(struct zsf128, struct zsf128);
uint32_t zed_zsf128_to_32(struct zsf128);
uint64_t zed_zsf128_to_64(struct zsf128);

/* Counts total assertions and mismatches. */
static int checks;
static int failed;

static void check_u32(uint32_t actual, uint32_t expected, const char *what);
static void check_u64(uint64_t actual, uint64_t expected, const char *what);
static void check_u128(struct zsf128 actual, struct zsf128 expected, const char *what);
static void check_except(int expected, const char *what);
static void set_mode(int mode, const char *what);
static void test_one_third(void);
static void test_overflow(void);
static void test_underflow(void);
static void test_zero_signs(void);
static void test_tininess(void);
static void test_conversions(void);

/* Records one check of a 32-bit pattern. */
static void
check_u32(
	uint32_t actual,
	uint32_t expected,
	const char *what)
{
	/* Counts the assertion and prints a diagnostic on mismatch. */
	checks++;
	if (actual != expected) {
		failed++;
		printf("FAIL: %s: got 0x%08x, want 0x%08x\n",
		       what, actual, expected);
	}
}

/* Records one check of a 64-bit pattern. */
static void
check_u64(
	uint64_t actual,
	uint64_t expected,
	const char *what)
{
	/* Counts the assertion and prints a diagnostic on mismatch. */
	checks++;
	if (actual != expected) {
		failed++;
		printf("FAIL: %s: got 0x%016llx, want 0x%016llx\n",
		       what, (unsigned long long)actual,
		       (unsigned long long)expected);
	}
}

/* Records one check of a 128-bit pattern. */
static void
check_u128(
	struct zsf128 actual,
	struct zsf128 expected,
	const char *what)
{
	/* Counts the assertion and prints both halves on mismatch. */
	checks++;
	if (actual.high != expected.high || actual.low != expected.low) {
		failed++;
		printf("FAIL: %s: got 0x%016llx:%016llx, want 0x%016llx:%016llx\n",
		       what, (unsigned long long)actual.high,
		       (unsigned long long)actual.low,
		       (unsigned long long)expected.high,
		       (unsigned long long)expected.low);
	}
}

/* Records one check of the raised floating-point exception mask. */
static void
check_except(
	int expected,
	const char *what)
{
	int actual;

	/* Reads all five exception flags at once. */
	actual = zed_fetestexcept(FE_ALL_EXCEPT);
	checks++;
	if (actual != expected) {
		failed++;
		printf("FAIL: %s: flags got 0x%x, want 0x%x\n",
		       what, actual, expected);
	}
}

/* Selects a rounding direction and clears all pending exception flags. */
static void
set_mode(
	int mode,
	const char *what)
{
	int rc;

	/* Sets the rounding direction and verifies the environment accepted it. */
	rc = zed_fesetround(mode);
	checks++;
	if (rc != 0 || zed_fegetround() != mode) {
		failed++;
		printf("FAIL: %s: fesetround(%d) failed\n", what, mode);
	}

	/* Starts each operation with empty exception flags. */
	zed_feclearexcept(FE_ALL_EXCEPT);
}

/* Checks directed rounding of +/- 1/3 in binary32, binary64, and binary128. */
static void
test_one_third(void)
{
	static const int modes[4] = {
		FE_TONEAREST, FE_TOWARDZERO, FE_DOWNWARD, FE_UPWARD
	};
	static const char *const names[4] = {
		"nearest", "towardzero", "downward", "upward"
	};
	static const uint32_t exp32_pos[4] = {
		0x3eaaaaabU, 0x3eaaaaaaU, 0x3eaaaaaaU, 0x3eaaaaabU
	};
	static const uint32_t exp32_neg[4] = {
		0xbeaaaaabU, 0xbeaaaaaaU, 0xbeaaaaabU, 0xbeaaaaaaU
	};
	static const uint64_t exp64_pos[4] = {
		0x3fd5555555555555ULL, 0x3fd5555555555555ULL,
		0x3fd5555555555555ULL, 0x3fd5555555555556ULL
	};
	static const uint64_t exp64_neg[4] = {
		0xbfd5555555555555ULL, 0xbfd5555555555555ULL,
		0xbfd5555555555556ULL, 0xbfd5555555555555ULL
	};
	static const uint64_t exp128_low[4] = {
		0x5555555555555555ULL, 0x5555555555555555ULL,
		0x5555555555555555ULL, 0x5555555555555556ULL
	};
	static const uint64_t exp128_neg_low[4] = {
		0x5555555555555555ULL, 0x5555555555555555ULL,
		0x5555555555555556ULL, 0x5555555555555555ULL
	};
	struct zsf128 pos_one;
	struct zsf128 neg_one;
	struct zsf128 three;
	struct zsf128 res128;
	struct zsf128 want128;
	int i;

	pos_one.high = 0x3fff000000000000ULL;
	pos_one.low = 0ULL;
	neg_one.high = 0xbfff000000000000ULL;
	neg_one.low = 0ULL;
	three.high = 0x4000800000000000ULL;
	three.low = 0ULL;

	/* Verifies +1/3 and -1/3 across all four rounding modes. */
	for (i = 0; i < 4; i++) {
		set_mode(modes[i], names[i]);
		check_u32(zed_zsf32_div(0x3f800000U, 0x40400000U),
			  exp32_pos[i], "f32 +1/3");
		check_except(FE_INEXACT, "f32 +1/3 flags");

		zed_feclearexcept(FE_ALL_EXCEPT);
		check_u32(zed_zsf32_div(0xbf800000U, 0x40400000U),
			  exp32_neg[i], "f32 -1/3");
		check_except(FE_INEXACT, "f32 -1/3 flags");

		zed_feclearexcept(FE_ALL_EXCEPT);
		check_u64(zed_zsf64_div(0x3ff0000000000000ULL,
					0x4008000000000000ULL),
			  exp64_pos[i], "f64 +1/3");
		check_except(FE_INEXACT, "f64 +1/3 flags");

		zed_feclearexcept(FE_ALL_EXCEPT);
		check_u64(zed_zsf64_div(0xbff0000000000000ULL,
					0x4008000000000000ULL),
			  exp64_neg[i], "f64 -1/3");
		check_except(FE_INEXACT, "f64 -1/3 flags");

		zed_feclearexcept(FE_ALL_EXCEPT);
		res128 = zed_zsf128_div(pos_one, three);
		want128.high = 0x3ffd555555555555ULL;
		want128.low = exp128_low[i];
		check_u128(res128, want128, "f128 +1/3");
		check_except(FE_INEXACT, "f128 +1/3 flags");

		zed_feclearexcept(FE_ALL_EXCEPT);
		res128 = zed_zsf128_div(neg_one, three);
		want128.high = 0xbffd555555555555ULL;
		want128.low = exp128_neg_low[i];
		check_u128(res128, want128, "f128 -1/3");
		check_except(FE_INEXACT, "f128 -1/3 flags");
	}
}

/* Checks overflow to infinity or MAX across modes and signs. */
static void
test_overflow(void)
{
	static const int modes[4] = {
		FE_TONEAREST, FE_TOWARDZERO, FE_DOWNWARD, FE_UPWARD
	};
	static const uint32_t exp32_pos[4] = {
		0x7f800000U, 0x7f7fffffU, 0x7f7fffffU, 0x7f800000U
	};
	static const uint32_t exp32_neg[4] = {
		0xff800000U, 0xff7fffffU, 0xff800000U, 0xff7fffffU
	};
	static const uint64_t exp64_pos[4] = {
		0x7ff0000000000000ULL, 0x7fefffffffffffffULL,
		0x7fefffffffffffffULL, 0x7ff0000000000000ULL
	};
	static const uint64_t exp64_neg[4] = {
		0xfff0000000000000ULL, 0xffefffffffffffffULL,
		0xfff0000000000000ULL, 0xffefffffffffffffULL
	};
	struct zsf128 max_pos;
	struct zsf128 max_neg;
	struct zsf128 two;
	struct zsf128 inf_pos;
	struct zsf128 inf_neg;
	int i;

	max_pos.high = 0x7ffeffffffffffffULL;
	max_pos.low = 0xffffffffffffffffULL;
	max_neg.high = 0xfffeffffffffffffULL;
	max_neg.low = 0xffffffffffffffffULL;
	two.high = 0x4000000000000000ULL;
	two.low = 0ULL;
	inf_pos.high = 0x7fff000000000000ULL;
	inf_pos.low = 0ULL;
	inf_neg.high = 0xffff000000000000ULL;
	inf_neg.low = 0ULL;

	/* Verifies MAX * 2 for both signs in all three formats. */
	for (i = 0; i < 4; i++) {
		set_mode(modes[i], "overflow");
		check_u32(zed_zsf32_mul(0x7f7fffffU, 0x40000000U),
			  exp32_pos[i], "f32 +MAX*2");
		check_except(FE_OVERFLOW | FE_INEXACT, "f32 +MAX*2 flags");

		zed_feclearexcept(FE_ALL_EXCEPT);
		check_u32(zed_zsf32_mul(0xff7fffffU, 0x40000000U),
			  exp32_neg[i], "f32 -MAX*2");
		check_except(FE_OVERFLOW | FE_INEXACT, "f32 -MAX*2 flags");

		zed_feclearexcept(FE_ALL_EXCEPT);
		check_u64(zed_zsf64_mul(0x7fefffffffffffffULL,
					0x4000000000000000ULL),
			  exp64_pos[i], "f64 +MAX*2");
		check_except(FE_OVERFLOW | FE_INEXACT, "f64 +MAX*2 flags");

		zed_feclearexcept(FE_ALL_EXCEPT);
		check_u64(zed_zsf64_mul(0xffefffffffffffffULL,
					0x4000000000000000ULL),
			  exp64_neg[i], "f64 -MAX*2");
		check_except(FE_OVERFLOW | FE_INEXACT, "f64 -MAX*2 flags");

		zed_feclearexcept(FE_ALL_EXCEPT);
		check_u128(zed_zsf128_mul(max_pos, two),
			   (modes[i] == FE_TONEAREST || modes[i] == FE_UPWARD) ?
			   inf_pos : max_pos,
			   "f128 +MAX*2");
		check_except(FE_OVERFLOW | FE_INEXACT, "f128 +MAX*2 flags");

		zed_feclearexcept(FE_ALL_EXCEPT);
		check_u128(zed_zsf128_mul(max_neg, two),
			   (modes[i] == FE_TONEAREST || modes[i] == FE_DOWNWARD) ?
			   inf_neg : max_neg,
			   "f128 -MAX*2");
		check_except(FE_OVERFLOW | FE_INEXACT, "f128 -MAX*2 flags");
	}
}

/* Checks TRUE_MIN / 2 and deeper underflows across modes and signs. */
static void
test_underflow(void)
{
	static const int modes[4] = {
		FE_TONEAREST, FE_TOWARDZERO, FE_DOWNWARD, FE_UPWARD
	};
	struct zsf128 tmin_pos;
	struct zsf128 tmin_neg;
	struct zsf128 half;
	struct zsf128 quarter;
	struct zsf128 zero_pos;
	struct zsf128 zero_neg;
	int i;

	tmin_pos.high = 0ULL;
	tmin_pos.low = 1ULL;
	tmin_neg.high = 0x8000000000000000ULL;
	tmin_neg.low = 1ULL;
	half.high = 0x3ffe000000000000ULL;
	half.low = 0ULL;
	quarter.high = 0x3ffd000000000000ULL;
	quarter.low = 0ULL;
	zero_pos.high = 0ULL;
	zero_pos.low = 0ULL;
	zero_neg.high = 0x8000000000000000ULL;
	zero_neg.low = 0ULL;

	/* Verifies TRUE_MIN / 2 and TRUE_MIN / 4 for both signs. */
	for (i = 0; i < 4; i++) {
		set_mode(modes[i], "underflow");
		check_u32(zed_zsf32_mul(0x00000001U, 0x3f000000U),
			  modes[i] == FE_UPWARD ? 0x00000001U : 0x00000000U,
			  "f32 +TRUE_MIN/2");
		check_except(FE_UNDERFLOW | FE_INEXACT, "f32 +TRUE_MIN/2 flags");

		zed_feclearexcept(FE_ALL_EXCEPT);
		check_u32(zed_zsf32_mul(0x80000001U, 0x3f000000U),
			  modes[i] == FE_DOWNWARD ? 0x80000001U : 0x80000000U,
			  "f32 -TRUE_MIN/2");
		check_except(FE_UNDERFLOW | FE_INEXACT, "f32 -TRUE_MIN/2 flags");

		zed_feclearexcept(FE_ALL_EXCEPT);
		check_u32(zed_zsf32_mul(0x00000001U, 0x3e800000U),
			  modes[i] == FE_UPWARD ? 0x00000001U : 0x00000000U,
			  "f32 +TRUE_MIN/4");
		check_except(FE_UNDERFLOW | FE_INEXACT, "f32 +TRUE_MIN/4 flags");

		zed_feclearexcept(FE_ALL_EXCEPT);
		check_u64(zed_zsf64_mul(0x0000000000000001ULL,
					0x3fe0000000000000ULL),
			  modes[i] == FE_UPWARD ? 0x0000000000000001ULL :
						  0x0000000000000000ULL,
			  "f64 +TRUE_MIN/2");
		check_except(FE_UNDERFLOW | FE_INEXACT, "f64 +TRUE_MIN/2 flags");

		zed_feclearexcept(FE_ALL_EXCEPT);
		check_u64(zed_zsf64_mul(0x8000000000000001ULL,
					0x3fe0000000000000ULL),
			  modes[i] == FE_DOWNWARD ? 0x8000000000000001ULL :
						    0x8000000000000000ULL,
			  "f64 -TRUE_MIN/2");
		check_except(FE_UNDERFLOW | FE_INEXACT, "f64 -TRUE_MIN/2 flags");

		zed_feclearexcept(FE_ALL_EXCEPT);
		check_u128(zed_zsf128_mul(tmin_pos, half),
			   modes[i] == FE_UPWARD ? tmin_pos : zero_pos,
			   "f128 +TRUE_MIN/2");
		check_except(FE_UNDERFLOW | FE_INEXACT, "f128 +TRUE_MIN/2 flags");

		zed_feclearexcept(FE_ALL_EXCEPT);
		check_u128(zed_zsf128_mul(tmin_neg, half),
			   modes[i] == FE_DOWNWARD ? tmin_neg : zero_neg,
			   "f128 -TRUE_MIN/2");
		check_except(FE_UNDERFLOW | FE_INEXACT, "f128 -TRUE_MIN/2 flags");

		zed_feclearexcept(FE_ALL_EXCEPT);
		check_u128(zed_zsf128_mul(tmin_pos, quarter),
			   modes[i] == FE_UPWARD ? tmin_pos : zero_pos,
			   "f128 +TRUE_MIN/4");
		check_except(FE_UNDERFLOW | FE_INEXACT, "f128 +TRUE_MIN/4 flags");
	}
}

/* Checks IEEE 754 signed zero rules for exact zero sums and cancellations. */
static void
test_zero_signs(void)
{
	static const int modes[4] = {
		FE_TONEAREST, FE_TOWARDZERO, FE_DOWNWARD, FE_UPWARD
	};
	struct zsf128 pos_one;
	struct zsf128 neg_one;
	struct zsf128 pos_zero;
	struct zsf128 neg_zero;
	struct zsf128 expected;
	uint32_t exp32;
	uint64_t exp64;
	int i;

	pos_one.high = 0x3fff000000000000ULL;
	pos_one.low = 0ULL;
	neg_one.high = 0xbfff000000000000ULL;
	neg_one.low = 0ULL;
	pos_zero.high = 0ULL;
	pos_zero.low = 0ULL;
	neg_zero.high = 0x8000000000000000ULL;
	neg_zero.low = 0ULL;

	/* Verifies (-1)+1, 1-1, (+0)+(-0), and (-0)+(-0) in all widths. */
	for (i = 0; i < 4; i++) {
		set_mode(modes[i], "zero_signs");
		exp32 = modes[i] == FE_DOWNWARD ? 0x80000000U : 0x00000000U;
		exp64 = modes[i] == FE_DOWNWARD ? 0x8000000000000000ULL :
						  0x0000000000000000ULL;
		expected = modes[i] == FE_DOWNWARD ? neg_zero : pos_zero;

		check_u32(zed_zsf32_add(0xbf800000U, 0x3f800000U),
			  exp32, "f32 (-1)+1");
		check_u32(zed_zsf32_sub(0x3f800000U, 0x3f800000U),
			  exp32, "f32 1-1");
		check_u32(zed_zsf32_add(0x00000000U, 0x80000000U),
			  exp32, "f32 (+0)+(-0)");
		check_u32(zed_zsf32_add(0x80000000U, 0x80000000U),
			  0x80000000U, "f32 (-0)+(-0)");
		check_except(0, "f32 zero flags");

		check_u64(zed_zsf64_add(0xbff0000000000000ULL,
					0x3ff0000000000000ULL),
			  exp64, "f64 (-1)+1");
		check_u64(zed_zsf64_sub(0x3ff0000000000000ULL,
					0x3ff0000000000000ULL),
			  exp64, "f64 1-1");
		check_u64(zed_zsf64_add(0x0000000000000000ULL,
					0x8000000000000000ULL),
			  exp64, "f64 (+0)+(-0)");
		check_u64(zed_zsf64_add(0x8000000000000000ULL,
					0x8000000000000000ULL),
			  0x8000000000000000ULL, "f64 (-0)+(-0)");
		check_except(0, "f64 zero flags");

		check_u128(zed_zsf128_add(neg_one, pos_one),
			   expected, "f128 (-1)+1");
		check_u128(zed_zsf128_sub(pos_one, pos_one),
			   expected, "f128 1-1");
		check_u128(zed_zsf128_add(pos_zero, neg_zero),
			   expected, "f128 (+0)+(-0)");
		check_u128(zed_zsf128_add(neg_zero, pos_zero),
			   expected, "f128 (-0)+(+0)");
		check_u128(zed_zsf128_add(neg_zero, neg_zero),
			   neg_zero, "f128 (-0)+(-0)");
		check_except(0, "f128 zero flags");
	}
}

/* Checks after-rounding tininess at the subnormal/normal boundary. */
static void
test_tininess(void)
{
	static const int modes[4] = {
		FE_TONEAREST, FE_TOWARDZERO, FE_DOWNWARD, FE_UPWARD
	};
	/* T-a: 2^-1022 - 2^-1077; T-b: 2^-1022 - 3*2^-1077 (both at exp -1023). */
	uint64_t sig_ta;
	uint64_t sig_tb;
	/* T-a for binary32: 2^-126 - 2^-152 at exp -127. */
	uint64_t sig32_ta;
	uint64_t sig32_tb;
	struct zsf128 ta_a;
	struct zsf128 ta_b;
	struct zsf128 tb_a;
	struct zsf128 tb_b;
	struct zsf128 min_norm128;
	struct zsf128 max_sub128;
	int i;

	sig_ta = 0x00fffffffffffffeULL;
	sig_tb = 0x00fffffffffffffaULL;
	sig32_ta = (0x01000000ULL << 3) - 2ULL;
	sig32_tb = (0x01000000ULL << 3) - 6ULL;

	/*
	 * binary128 T-a and T-b via exact products (1 - c) * (1 + c) * 2^-16382:
	 * c = 3 * 2^-59 gives 2^-16382 - 9 * 2^-16500 (T-a);
	 * c = 5 * 2^-59 gives 2^-16382 - 25 * 2^-16500 (T-b).
	 */
	ta_a.high = 0x3ffeffffffffffffULL;
	ta_a.low = 0xff40000000000000ULL;
	ta_b.high = 0x0001000000000000ULL;
	ta_b.low = 0x0060000000000000ULL;

	tb_a.high = 0x3ffeffffffffffffULL;
	tb_a.low = 0xfec0000000000000ULL;
	tb_b.high = 0x0001000000000000ULL;
	tb_b.low = 0x00a0000000000000ULL;

	min_norm128.high = 0x0001000000000000ULL;
	min_norm128.low = 0ULL;
	max_sub128.high = 0x0000ffffffffffffULL;
	max_sub128.low = 0xffffffffffffffffULL;

	/* Verifies binary64, binary32, and binary128 tininess boundaries. */
	for (i = 0; i < 4; i++) {
		set_mode(modes[i], "tininess");

		/* T-a: N and U round to min_normal without FE_UNDERFLOW. */
		check_u64(zed_zsf64_round_pack(0U, -1023, sig_ta),
			  (modes[i] == FE_TONEAREST || modes[i] == FE_UPWARD) ?
			  0x0010000000000000ULL : 0x000fffffffffffffULL,
			  "f64 T-a");
		check_except((modes[i] == FE_TONEAREST || modes[i] == FE_UPWARD) ?
			     FE_INEXACT : (FE_UNDERFLOW | FE_INEXACT),
			     "f64 T-a flags");

		/* T-b: N rounds to min_normal WITH FE_UNDERFLOW; U without. */
		zed_feclearexcept(FE_ALL_EXCEPT);
		check_u64(zed_zsf64_round_pack(0U, -1023, sig_tb),
			  (modes[i] == FE_TONEAREST || modes[i] == FE_UPWARD) ?
			  0x0010000000000000ULL : 0x000fffffffffffffULL,
			  "f64 T-b");
		check_except(modes[i] == FE_UPWARD ?
			     FE_INEXACT : (FE_UNDERFLOW | FE_INEXACT),
			     "f64 T-b flags");

		/* Exact binary64 subnormal raises neither UNDERFLOW nor INEXACT. */
		zed_feclearexcept(FE_ALL_EXCEPT);
		check_u64(zed_zsf64_round_pack(0U, -1022, 0x0000000000000001ULL << 3),
			  0x0000000000000001ULL, "f64 exact TRUE_MIN");
		check_except(0, "f64 exact TRUE_MIN flags");

		/* binary32 T-a and T-b. */
		zed_feclearexcept(FE_ALL_EXCEPT);
		check_u32(zed_zsf32_round_pack(0U, -127, sig32_ta),
			  (modes[i] == FE_TONEAREST || modes[i] == FE_UPWARD) ?
			  0x00800000U : 0x007fffffU,
			  "f32 T-a");
		check_except((modes[i] == FE_TONEAREST || modes[i] == FE_UPWARD) ?
			     FE_INEXACT : (FE_UNDERFLOW | FE_INEXACT),
			     "f32 T-a flags");

		zed_feclearexcept(FE_ALL_EXCEPT);
		check_u32(zed_zsf32_round_pack(0U, -127, sig32_tb),
			  (modes[i] == FE_TONEAREST || modes[i] == FE_UPWARD) ?
			  0x00800000U : 0x007fffffU,
			  "f32 T-b");
		check_except(modes[i] == FE_UPWARD ?
			     FE_INEXACT : (FE_UNDERFLOW | FE_INEXACT),
			     "f32 T-b flags");

		/* binary128 T-a and T-b. */
		zed_feclearexcept(FE_ALL_EXCEPT);
		check_u128(zed_zsf128_mul(ta_a, ta_b),
			   (modes[i] == FE_TONEAREST || modes[i] == FE_UPWARD) ?
			   min_norm128 : max_sub128,
			   "f128 T-a");
		check_except((modes[i] == FE_TONEAREST || modes[i] == FE_UPWARD) ?
			     FE_INEXACT : (FE_UNDERFLOW | FE_INEXACT),
			     "f128 T-a flags");

		zed_feclearexcept(FE_ALL_EXCEPT);
		check_u128(zed_zsf128_mul(tb_a, tb_b),
			   (modes[i] == FE_TONEAREST || modes[i] == FE_UPWARD) ?
			   min_norm128 : max_sub128,
			   "f128 T-b");
		check_except(modes[i] == FE_UPWARD ?
			     FE_INEXACT : (FE_UNDERFLOW | FE_INEXACT),
			     "f128 T-b flags");
	}
}

/* Checks narrowing conversions from binary64 and binary128. */
static void
test_conversions(void)
{
	static const int modes[4] = {
		FE_TONEAREST, FE_TOWARDZERO, FE_DOWNWARD, FE_UPWARD
	};
	/* 1.0 + 2^-24 in binary64 and binary128. */
	uint64_t f64_val;
	struct zsf128 f128_val;
	int i;

	f64_val = 0x3ff0000010000000ULL;
	f128_val.high = 0x3fff000001000000ULL;
	f128_val.low = 0ULL;

	/* Verifies that narrowing conversions obey the active rounding direction. */
	for (i = 0; i < 4; i++) {
		set_mode(modes[i], "conversions");
		check_u32(zed_zsf64_to_32(f64_val),
			  modes[i] == FE_UPWARD ? 0x3f800001U : 0x3f800000U,
			  "f64->f32 1+2^-24");
		check_except(FE_INEXACT, "f64->f32 flags");

		zed_feclearexcept(FE_ALL_EXCEPT);
		check_u32(zed_zsf128_to_32(f128_val),
			  modes[i] == FE_UPWARD ? 0x3f800001U : 0x3f800000U,
			  "f128->f32 1+2^-24");
		check_except(FE_INEXACT, "f128->f32 flags");

		zed_feclearexcept(FE_ALL_EXCEPT);
		check_u64(zed_zsf128_to_64(f128_val),
			  0x3ff0000010000000ULL,
			  "f128->f64 exact");
		check_except(0, "f128->f64 exact flags");
	}
}

/*
 * Runs all softfloat rounding and exception tests and prints the summary.
 */
int
main(void)
{
	/* Starts from the default environment. */
	zed_fesetenv(FE_DFL_ENV);

	/* Runs every group of checks. */
	test_one_third();
	test_overflow();
	test_underflow();
	test_zero_signs();
	test_tininess();
	test_conversions();

	/* Reports the totals to the driver script. */
	printf("checks: %d, failures: %d\n", checks, failed);
	if (failed != 0)
		return 1;

	/* Succeeded: every check matched. */
	return 0;
}
