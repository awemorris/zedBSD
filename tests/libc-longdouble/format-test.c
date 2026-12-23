/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The integer arithmetic on limbs, the decision of a rounding, the reading of
 * the rounding direction, the special values, the taking apart of encodings and
 * the rounding into a format, of fpformat.c, and the reports and NaN operands of
 * long-double-support.c.
 *
 * The expected values come from GMP and MPFR, from the builders of testlib.c,
 * or are written here by hand from the definitions of the formats.
 */

#include <string.h>

#include "tests/libc-longdouble/testlib.h"
#include "src/libc/math/long-double-core.h"

/* How many random operand pairs each limb function is given. */
#define LIMB_ROUNDS 20000

/* How many random encodings of each format are taken apart. */
#define UNPACK_ROUNDS 50000

/* How many random values of each format and direction are rounded. */
#define PACK_ROUNDS 100000

/* The longest random value given to the rounding: all four limbs. */
#define WIDE_BITS (64U * ZFP_WIDE_LIMBS)

/* The most limbs a limb function takes. */
#define LIMB_MAXIMUM 8U

/* The bits an oracle operand is loaded into: more than any P. */
#define VALUE_PRECISION 256

/*
 * The answer of zfp_round_increment, written by hand from the rules of
 * fpformat.h: indexed by mode, sign, rest (zero, below, half, above) and
 * whether the last digit is odd.
 */
static const int increment_table[5][2][4][2] = {
	/* To nearest, ties to even: the sign does not matter. */
	{
		{ { 0, 0 }, { 0, 0 }, { 0, 1 }, { 1, 1 } },
		{ { 0, 0 }, { 0, 0 }, { 0, 1 }, { 1, 1 } }
	},
	/* Toward zero: never. */
	{
		{ { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 } },
		{ { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 } }
	},
	/* Downward: inexact negative values only. */
	{
		{ { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 } },
		{ { 0, 0 }, { 1, 1 }, { 1, 1 }, { 1, 1 } }
	},
	/* Upward: inexact positive values only. */
	{
		{ { 0, 0 }, { 1, 1 }, { 1, 1 }, { 1, 1 } },
		{ { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 } }
	},
	/* To nearest, ties away from zero: half and above. */
	{
		{ { 0, 0 }, { 0, 0 }, { 1, 1 }, { 1, 1 } },
		{ { 0, 0 }, { 0, 0 }, { 1, 1 }, { 1, 1 } }
	}
};

/*
 * The hand values of each format: +MAX, the smallest normal value, the
 * smallest subnormal one and the quiet NaN, as high and low halves.
 */
struct special_values {
	struct zfp_bits maximum;
	struct zfp_bits smallest_normal;
	struct zfp_bits smallest;
	struct zfp_bits quiet_nan;
};

/* In the order of all_formats: binary32, binary64, x87, binary128. */
static const struct special_values hand_values[4] = {
	{ { 0U, 0x7f7fffffU }, { 0U, 0x00800000U }, { 0U, 1U }, { 0U, 0x7fc00000U } },
	{ { 0U, 0x7fefffffffffffffU }, { 0U, 0x0010000000000000U }, { 0U, 1U }, { 0U, 0x7ff8000000000000U } },
	{ { 0x7ffeU, 0xffffffffffffffffU }, { 1U, 0x8000000000000000U }, { 0U, 1U }, { 0x7fffU, 0xc000000000000000U } },
	{ { 0x7ffeffffffffffffU, 0xffffffffffffffffU }, { 0x0001000000000000U, 0U }, { 0U, 1U }, { 0x7fff800000000000U, 0U } }
};

/*
 * One x87 encoding with a wrong or unusual leading bit, and what it must be
 * read as.
 */
struct x87_row {
	uint64_t high;
	uint64_t low;
	enum zfp_kind kind;
	int quiet;
	int exponent;
	uint64_t significand;
};

/* The table of the x87 encodings (Intel SDM volume 1, table 8-3). */
static const struct x87_row x87_rows[] = {
	{ 0x7fffU, 0x8000000000000000U, ZFP_KIND_INFINITE, 0, 0, 0U },
	{ 0x7fffU, 0xc000000000000001U, ZFP_KIND_NAN, 1, 0, 0U },
	{ 0x7fffU, 0xa000000000000000U, ZFP_KIND_NAN, 0, 0, 0U },
	{ 0x7fffU, 0U, ZFP_KIND_INVALID, 0, 0, 0U },
	{ 0x7fffU, 0x4000000000000000U, ZFP_KIND_INVALID, 0, 0, 0U },
	{ 0x3fffU, 0x7fffffffffffffffU, ZFP_KIND_INVALID, 0, 0, 0U },
	{ 0x3fffU, 0U, ZFP_KIND_INVALID, 0, 0, 0U },
	{ 1U, 0x7fffffffffffffffU, ZFP_KIND_INVALID, 0, 0, 0U },
	{ 1U, 0U, ZFP_KIND_INVALID, 0, 0, 0U },
	{ 0x7ffeU, 0x7fffffffffffffffU, ZFP_KIND_INVALID, 0, 0, 0U },
	{ 0U, 0x8000000000000001U, ZFP_KIND_NORMAL, 0, -16382, 0x8000000000000001U },
	{ 0U, 0x7fffffffffffffffU, ZFP_KIND_SUBNORMAL, 0, -16383, 0xfffffffffffffffeU },
	{ 0U, 0U, ZFP_KIND_ZERO, 0, 0, 0U }
};

/* The values a row of the hand table of the rounding can give. */
enum result_class {
	RESULT_ZERO,
	RESULT_MIN_SUBNORMAL,
	RESULT_MIN_NORMAL,
	RESULT_MAXIMUM,
	RESULT_INFINITY
};

/* What one direction must give for one value: a value of the sign and the status. */
struct pack_expected {
	enum result_class result;
	unsigned int status;
};

/*
 * One exact value at the end of a range, and what every sign and direction
 * make of it: indexed by sign, then by mode in the order of the ZFP_ROUND_
 * values (nearest, toward zero, downward, upward).
 */
struct pack_row {
	const char *name;
	struct pack_expected expected[2][ZFP_MODES];
};

/* Short names of the statuses of the table. */
#define STATUS_OVERFLOW (ZFP_OVERFLOW | ZFP_INEXACT)
#define STATUS_UNDERFLOW (ZFP_UNDERFLOW | ZFP_INEXACT)

/* MAX and one half of its last bit, which round to MAX or to the infinity. */
static const struct pack_row row_half_above_maximum = {
	"MAX + 1/2 ulp",
	{
		{ { RESULT_INFINITY, STATUS_OVERFLOW }, { RESULT_MAXIMUM, ZFP_INEXACT }, { RESULT_MAXIMUM, ZFP_INEXACT }, { RESULT_INFINITY, STATUS_OVERFLOW } },
		{ { RESULT_INFINITY, STATUS_OVERFLOW }, { RESULT_MAXIMUM, ZFP_INEXACT }, { RESULT_INFINITY, STATUS_OVERFLOW }, { RESULT_MAXIMUM, ZFP_INEXACT } }
	}
};

/* 2^(emax + 1), which overflows in every direction. */
static const struct pack_row row_overflow = {
	"2^(emax+1)",
	{
		{ { RESULT_INFINITY, STATUS_OVERFLOW }, { RESULT_MAXIMUM, STATUS_OVERFLOW }, { RESULT_MAXIMUM, STATUS_OVERFLOW }, { RESULT_INFINITY, STATUS_OVERFLOW } },
		{ { RESULT_INFINITY, STATUS_OVERFLOW }, { RESULT_MAXIMUM, STATUS_OVERFLOW }, { RESULT_INFINITY, STATUS_OVERFLOW }, { RESULT_MAXIMUM, STATUS_OVERFLOW } }
	}
};

/* One half of the smallest subnormal value, a tie with 0. */
static const struct pack_row row_half_of_minimum = {
	"TRUE_MIN / 2 or less",
	{
		{ { RESULT_ZERO, STATUS_UNDERFLOW }, { RESULT_ZERO, STATUS_UNDERFLOW }, { RESULT_ZERO, STATUS_UNDERFLOW }, { RESULT_MIN_SUBNORMAL, STATUS_UNDERFLOW } },
		{ { RESULT_ZERO, STATUS_UNDERFLOW }, { RESULT_ZERO, STATUS_UNDERFLOW }, { RESULT_MIN_SUBNORMAL, STATUS_UNDERFLOW }, { RESULT_ZERO, STATUS_UNDERFLOW } }
	}
};

/* Three quarters of the smallest subnormal value. */
static const struct pack_row row_three_quarters_of_minimum = {
	"TRUE_MIN * 3/4",
	{
		{ { RESULT_MIN_SUBNORMAL, STATUS_UNDERFLOW }, { RESULT_ZERO, STATUS_UNDERFLOW }, { RESULT_ZERO, STATUS_UNDERFLOW }, { RESULT_MIN_SUBNORMAL, STATUS_UNDERFLOW } },
		{ { RESULT_MIN_SUBNORMAL, STATUS_UNDERFLOW }, { RESULT_ZERO, STATUS_UNDERFLOW }, { RESULT_MIN_SUBNORMAL, STATUS_UNDERFLOW }, { RESULT_ZERO, STATUS_UNDERFLOW } }
	}
};

static void random_limbs(uint64_t *limbs, unsigned int count);
static void load_limbs(mpz_ptr integer, const uint64_t *limbs, unsigned int count);
static void store_limbs(uint64_t *limbs, unsigned int count, mpz_srcptr integer);
static int same_limbs(const uint64_t *left, const uint64_t *right, unsigned int count);
static void check_addition(unsigned int count);
static void check_shift(unsigned int count, unsigned int distance);
static void check_product(unsigned int count);
static void check_limbs(void);
static void check_increment(void);
static void check_current_round(void);
static void check_special_values(void);
static void check_value(const struct zfp_format *format, struct zfp_bits bits);
static void check_number(const struct zfp_format *format, struct zfp_bits bits, enum zfp_kind kind);
static void check_fixed_values(const struct zfp_format *format);
static void check_nans(const struct zfp_format *format);
static void check_x87_table(void);
static void unpack(const struct zfp_format *format, struct zfp_bits bits, struct zfp_unpacked *unpacked);
static void check_unpack(void);
static void wide_set_bit(struct zfp_wide *wide, unsigned int position);
static void wide_ones(struct zfp_wide *wide, unsigned int count);
static unsigned int random_wide(const struct zfp_format *format, struct zfp_wide *wide);
static int64_t random_weight(const struct zfp_format *format);
static void check_pack_case(const struct zfp_format *format, int mode, unsigned int sign, int64_t scale, const struct zfp_wide *wide, int sticky);
static void check_pack_random(void);
static void check_pack_exhaustive(void);
static struct zfp_bits class_value(const struct zfp_format *format, enum result_class result, unsigned int sign);
static void check_pack_value(const struct zfp_format *format, int mode, unsigned int sign, int64_t scale, const struct zfp_wide *wide, int sticky, enum result_class result, unsigned int status, const char *name);
static void check_pack_row(const struct zfp_format *format, const struct pack_row *row, const struct zfp_wide *wide, int64_t scale);
static void check_pack_table(void);
static void check_propagated(const struct zfp_format *format, const struct zfp_bits *operands, unsigned int count, struct zfp_bits want, unsigned int want_exceptions, const char *name);
static void check_propagate(const struct zfp_format *format);
static void check_reports(const struct zfp_format *format);
static void check_finish_value(const struct zfp_format *format, int mode, unsigned int sign, int64_t scale, const struct zfp_wide *wide, int sticky, struct zfp_bits want, unsigned int status, const char *name);
static void check_finish(const struct zfp_format *format);
static void check_finish_sticky(const struct zfp_format *format);
static void check_high_payload(void);
static void check_support(void);

/*
 * Runs every group of checks.
 */
int
main(void)
{
	int status;

	/* Each group checks one part of the file. */
	test_start("format");
	check_limbs();
	check_increment();
	check_current_round();
	check_special_values();
	check_unpack();
	check_pack_random();
	check_pack_exhaustive();
	check_pack_table();
	check_support();

	/* The counts. */
	status = test_finish();
	return status;
}

/*
 * Fills limbs with one of several kinds of random values.
 */
static void
random_limbs(
	uint64_t *limbs,
	unsigned int count)
{
	uint64_t kind;
	uint64_t pick;
	unsigned int index;

	/* Chooses one kind for the whole value. */
	kind = random_below(5U);

	/* Every limb takes its part of that kind. */
	for (index = 0U; index < count; index++) {
		limbs[index] = random_64();
		if (kind == 1U) {
			/* All bits set. */
			limbs[index] = UINT64_MAX;
		} else if (kind == 2U) {
			/* The value 0. */
			limbs[index] = 0U;
		} else if (kind == 3U) {
			/* Only the top bit of the whole value. */
			limbs[index] = 0U;
			if (index == count - 1U)
				limbs[index] = (uint64_t)1 << 63;
		} else if (kind == 4U) {
			/* A mix of whole limbs of ones and zeros, and of random ones. */
			pick = random_below(3U);
			if (pick == 0U)
				limbs[index] = 0U;
			if (pick == 1U)
				limbs[index] = UINT64_MAX;
		}
	}
}

/*
 * Reads limbs into a GMP integer.
 */
static void
load_limbs(
	mpz_ptr integer,
	const uint64_t *limbs,
	unsigned int count)
{
	/* The least significant limb comes first, in the host's byte order. */
	mpz_import(integer, count, -1, sizeof(uint64_t), 0, 0U, limbs);
}

/*
 * Writes the low 64 * count bits of a GMP integer into limbs.
 */
static void
store_limbs(
	uint64_t *limbs,
	unsigned int count,
	mpz_srcptr integer)
{
	mpz_t low;
	size_t written;
	unsigned int index;

	/* The low bits, taken as non-negative even for a negative integer. */
	mpz_init(low);
	mpz_fdiv_r_2exp(low, integer, 64UL * count);

	/* GMP writes nothing for the limbs above the value. */
	for (index = 0U; index < count; index++)
		limbs[index] = 0U;
	(void)mpz_export(limbs, &written, -1, sizeof(uint64_t), 0, 0U, low);
	mpz_clear(low);
}

/*
 * Reports whether two limb arrays hold the same value.
 */
static int
same_limbs(
	const uint64_t *left,
	const uint64_t *right,
	unsigned int count)
{
	unsigned int index;

	/* The first difference decides. */
	for (index = 0U; index < count; index++) {
		if (left[index] != right[index])
			return 0;
	}

	/* Equal in every limb. */
	return 1;
}

/*
 * Compares add, subtract, compare and bit_length with GMP for one pair of
 * random operands, in the case that the operands are one array too.
 */
static void
check_addition(
	unsigned int count)
{
	uint64_t left[LIMB_MAXIMUM];
	uint64_t right[LIMB_MAXIMUM];
	uint64_t result[LIMB_MAXIMUM];
	uint64_t want[LIMB_MAXIMUM];
	mpz_t a;
	mpz_t b;
	mpz_t exact;
	uint64_t change;
	unsigned int got;
	unsigned int want_flag;
	unsigned int length;
	unsigned int bit;
	int order;
	int want_order;
	int same;
	int sign;

	/* Two operands, which are equal or differ by one bit often. */
	random_limbs(left, count);
	random_limbs(right, count);
	change = random_below(8U);
	if (change <= 1U)
		memcpy(right, left, sizeof(uint64_t) * count);
	if (change == 1U) {
		bit = (unsigned int)random_below(64U * count);
		right[bit / 64U] ^= (uint64_t)1 << (bit % 64U);
	}
	mpz_inits(a, b, exact, (mpz_ptr)0);
	load_limbs(a, left, count);
	load_limbs(b, right, count);

	/* The sum and its carry. */
	mpz_add(exact, a, b);
	want_flag = (unsigned int)mpz_tstbit(exact, 64UL * count);
	store_limbs(want, count, exact);
	memcpy(result, left, sizeof(uint64_t) * count);
	got = zfp_limbs_add(result, right, count);
	same = same_limbs(result, want, count);
	check(got == want_flag && same, "add, count %u", count);

	/* The sum of an array with itself. */
	mpz_add(exact, a, a);
	want_flag = (unsigned int)mpz_tstbit(exact, 64UL * count);
	store_limbs(want, count, exact);
	memcpy(result, left, sizeof(uint64_t) * count);
	got = zfp_limbs_add(result, result, count);
	same = same_limbs(result, want, count);
	check(got == want_flag && same, "add x to x, count %u", count);

	/* The difference and its borrow. */
	mpz_sub(exact, a, b);
	want_flag = 0U;
	sign = mpz_sgn(exact);
	if (sign < 0)
		want_flag = 1U;
	store_limbs(want, count, exact);
	memcpy(result, left, sizeof(uint64_t) * count);
	got = zfp_limbs_subtract(result, right, count);
	same = same_limbs(result, want, count);
	check(got == want_flag && same, "subtract, count %u", count);

	/* The difference of an array with itself. */
	memset(want, 0, sizeof(want));
	memcpy(result, left, sizeof(uint64_t) * count);
	got = zfp_limbs_subtract(result, result, count);
	same = same_limbs(result, want, count);
	check(got == 0U && same, "subtract x from x, count %u", count);

	/* The order, of the pair and of an operand with itself. */
	want_order = mpz_cmp(a, b);
	if (want_order < 0)
		want_order = -1;
	if (want_order > 0)
		want_order = 1;
	order = zfp_limbs_compare(left, right, count);
	check(order == want_order, "compare, count %u", count);
	order = zfp_limbs_compare(left, left, count);
	check(order == 0, "compare x with x, count %u", count);

	/* The bits up to the highest one set; GMP says 1 for the value 0. */
	want_flag = 0U;
	sign = mpz_sgn(a);
	if (sign != 0)
		want_flag = (unsigned int)mpz_sizeinbase(a, 2);
	length = zfp_limbs_bit_length(left, count);
	check(length == want_flag, "bit_length, count %u: %u, want %u", count, length, want_flag);
	mpz_clears(a, b, exact, (mpz_ptr)0);
}

/*
 * Compares both shifts with GMP for one random operand and one distance.
 */
static void
check_shift(
	unsigned int count,
	unsigned int distance)
{
	uint64_t operand[LIMB_MAXIMUM];
	uint64_t result[LIMB_MAXIMUM];
	uint64_t want[LIMB_MAXIMUM];
	mpz_t a;
	mpz_t exact;
	mpz_t dropped;
	unsigned long width;
	unsigned long shift;
	int lost;
	int want_lost;
	int same;
	int sign;

	/* The operand. */
	random_limbs(operand, count);
	mpz_inits(a, exact, dropped, (mpz_ptr)0);
	load_limbs(a, operand, count);

	/* A distance of the whole width or more leaves nothing, however large. */
	width = 64UL * count;
	shift = distance;
	if (shift > width)
		shift = width;

	/* The shift to the left loses the bits past the top. */
	mpz_mul_2exp(exact, a, shift);
	store_limbs(want, count, exact);
	memcpy(result, operand, sizeof(uint64_t) * count);
	zfp_limbs_shift_left(result, count, distance);
	same = same_limbs(result, want, count);
	check(same, "shift_left, count %u, distance %u", count, distance);

	/* The shift to the right says whether it lost a set bit. */
	mpz_fdiv_q_2exp(exact, a, shift);
	mpz_fdiv_r_2exp(dropped, a, shift);
	want_lost = 0;
	sign = mpz_sgn(dropped);
	if (sign != 0)
		want_lost = 1;
	store_limbs(want, count, exact);
	memcpy(result, operand, sizeof(uint64_t) * count);
	lost = zfp_limbs_shift_right(result, count, distance);
	same = same_limbs(result, want, count);
	check(lost == want_lost && same, "shift_right, count %u, distance %u, lost %d", count, distance, lost);
	mpz_clears(a, exact, dropped, (mpz_ptr)0);
}

/*
 * Compares the product with GMP, and checks that nothing outside it changes.
 */
static void
check_product(
	unsigned int count)
{
	uint64_t left[LIMB_MAXIMUM];
	uint64_t right[LIMB_MAXIMUM];
	uint64_t product[LIMB_MAXIMUM + 1U];
	uint64_t want[LIMB_MAXIMUM];
	mpz_t a;
	mpz_t b;
	mpz_t exact;
	int same;

	/* Two factors, which have 2 * count limbs together. */
	random_limbs(left, count);
	random_limbs(right, count);
	mpz_inits(a, b, exact, (mpz_ptr)0);
	load_limbs(a, left, count);
	load_limbs(b, right, count);
	mpz_mul(exact, a, b);
	store_limbs(want, 2U * count, exact);

	/* A guard limb behind the product must stay as it was. */
	memset(product, 0xa5, sizeof(product));
	zfp_limbs_multiply(product, left, right, count);
	same = same_limbs(product, want, 2U * count);
	check(same, "multiply, count %u", count);
	check(product[2U * count] == 0xa5a5a5a5a5a5a5a5U, "multiply guard, count %u", count);
	mpz_clears(a, b, exact, (mpz_ptr)0);
}

/*
 * Checks every limb function on random operands.
 */
static void
check_limbs(void)
{
	static const unsigned int fixed_distances[] = { 0U, 1U, 63U, 64U, 65U, 127U, 1000U, UINT32_MAX };
	uint64_t cleared[LIMB_MAXIMUM + 1U];
	unsigned int count;
	unsigned int distance;
	unsigned int width;
	unsigned int index;
	int round;

	/* Additions, subtractions, orders and lengths, for every count. */
	for (round = 0; round < LIMB_ROUNDS; round++) {
		count = 1U + (unsigned int)random_below(LIMB_MAXIMUM);
		check_addition(count);
	}

	/* The distances at the limb boundaries and at the width, for every count. */
	for (count = 1U; count <= LIMB_MAXIMUM; count++) {
		width = 64U * count;
		for (index = 0U; index < sizeof(fixed_distances) / sizeof(fixed_distances[0]); index++)
			check_shift(count, fixed_distances[index]);
		check_shift(count, width - 1U);
		check_shift(count, width);
		check_shift(count, width + 1U);
	}

	/* Random distances, up to somewhat past the width. */
	for (round = 0; round < LIMB_ROUNDS; round++) {
		count = 1U + (unsigned int)random_below(LIMB_MAXIMUM);
		distance = (unsigned int)random_below(64U * count + 70U);
		check_shift(count, distance);
	}

	/* Products, of 1 to 4 limbs. */
	for (round = 0; round < LIMB_ROUNDS; round++) {
		count = 1U + (unsigned int)random_below(4U);
		check_product(count);
	}

	/* Clearing sets the limbs asked for and no more. */
	for (count = 1U; count <= LIMB_MAXIMUM; count++) {
		memset(cleared, 0xff, sizeof(cleared));
		zfp_limbs_clear(cleared, count);
		for (index = 0U; index < count; index++)
			check(cleared[index] == 0U, "clear, count %u, limb %u", count, index);
		check(cleared[count] == UINT64_MAX, "clear guard, count %u", count);
	}
}

/*
 * Checks the decision of a rounding for every input against the hand table.
 */
static void
check_increment(void)
{
	static const int unknown_modes[] = { 99, -1, 5 };
	unsigned int sign;
	unsigned int index;
	int mode;
	int rest;
	int odd;
	int got;

	/* The 80 cases of the five directions. */
	for (mode = 0; mode < 5; mode++) {
		for (sign = 0U; sign < 2U; sign++) {
			for (rest = 0; rest < 4; rest++) {
				for (odd = 0; odd < 2; odd++) {
					got = zfp_round_increment(mode, sign, rest, odd);
					check(got == increment_table[mode][sign][rest][odd], "increment mode %d sign %u rest %d odd %d: %d", mode, sign, rest, odd, got);
				}
			}
		}
	}

	/* A value that is no direction is taken as nearest. */
	for (index = 0U; index < sizeof(unknown_modes) / sizeof(unknown_modes[0]); index++) {
		for (sign = 0U; sign < 2U; sign++) {
			for (rest = 0; rest < 4; rest++) {
				for (odd = 0; odd < 2; odd++) {
					got = zfp_round_increment(unknown_modes[index], sign, rest, odd);
					check(got == increment_table[ZFP_ROUND_NEAREST][sign][rest][odd], "increment unknown mode %d sign %u rest %d odd %d: %d", unknown_modes[index], sign, rest, odd, got);
				}
			}
		}
	}

	/* Any nonzero value says that the last digit is odd. */
	got = zfp_round_increment(ZFP_ROUND_NEAREST, 0U, ZFP_REST_HALF, 2);
	check(got == 1, "increment with odd 2: %d", got);
}

/*
 * Checks the translation of the environment's direction, and that it is asked
 * for once.
 */
static void
check_current_round(void)
{
	int directions[8];
	int wants[8];
	int count;
	int index;
	int value;
	int got;

	/* The directions the environment may give, and what each must become. */
	count = 0;
	directions[count] = 0;
	wants[count] = ZFP_ROUND_NEAREST;
	count++;
	for (value = 1; value <= 3; value++) {
		/* A number that is no direction of this target is nearest. */
		directions[count] = value;
		wants[count] = ZFP_ROUND_NEAREST;
		if (value == zed_fe_towardzero)
			wants[count] = ZFP_ROUND_TOWARDZERO;
		if (value == zed_fe_downward)
			wants[count] = ZFP_ROUND_DOWNWARD;
		if (value == zed_fe_upward)
			wants[count] = ZFP_ROUND_UPWARD;
		count++;
	}

	/* Values that no direction has. */
	directions[count] = -1;
	wants[count] = ZFP_ROUND_NEAREST;
	count++;
	directions[count] = 77;
	wants[count] = ZFP_ROUND_NEAREST;
	count++;

	/* Each is read once. */
	for (index = 0; index < count; index++) {
		zed_direction = directions[index];
		zed_reset();
		got = zfp_current_round();
		check(got == wants[index], "current_round, direction %d: %d, want %d", directions[index], got, wants[index]);
		check(zed_direction_reads == 1U, "current_round, direction %d: %u reads", directions[index], zed_direction_reads);
		check_report(0U, 0, "current_round, direction %d", directions[index]);
	}

	/* The other checks run in the default direction. */
	zed_direction = 0;
}

/*
 * Checks the special values of every format and sign against testlib's
 * builders and the hand table.
 */
static void
check_special_values(void)
{
	const struct zfp_format *format;
	const struct special_values *hand;
	struct zfp_bits sign_bit;
	struct zfp_bits got;
	struct zfp_bits want;
	unsigned int number;
	unsigned int sign;

	/* Nothing here reports anything. */
	zed_reset();
	for (number = 0U; number < 4U; number++) {
		format = all_formats[number];
		hand = &hand_values[number];
		for (sign = 0U; sign < 2U; sign++) {
			/* The place of the sign in the hand values. */
			sign_bit = make_bits(0U, 0U);
			if (sign != 0U) {
				if (format->precision == 24U)
					sign_bit.low = (uint64_t)1 << 31;
				if (format->precision == 53U)
					sign_bit.low = (uint64_t)1 << 63;
				if (format->precision == 64U)
					sign_bit.high = (uint64_t)1 << 15;
				if (format->precision == 113U)
					sign_bit.high = (uint64_t)1 << 63;
			}

			/* Zero, against the builder. */
			got = zfp_zero(format, sign);
			want = make_zero(format, sign);
			check_bits(got, want, "zero, %s, sign %u", format_name(format), sign);

			/* Infinity. */
			got = zfp_infinity(format, sign);
			want = make_infinity(format, sign);
			check_bits(got, want, "infinity, %s, sign %u", format_name(format), sign);

			/* The largest value, against both. */
			got = zfp_maximum(format, sign);
			want = make_maximum(format, sign);
			check_bits(got, want, "maximum, %s, sign %u", format_name(format), sign);
			want = make_bits(hand->maximum.high | sign_bit.high, hand->maximum.low | sign_bit.low);
			check_bits(got, want, "maximum by hand, %s, sign %u", format_name(format), sign);

			/* The smallest value. */
			got = zfp_smallest(format, sign);
			want = make_smallest(format, sign);
			check_bits(got, want, "smallest, %s, sign %u", format_name(format), sign);
			want = make_bits(hand->smallest.high | sign_bit.high, hand->smallest.low | sign_bit.low);
			check_bits(got, want, "smallest by hand, %s, sign %u", format_name(format), sign);

			/* The quiet NaN. */
			got = zfp_quiet_nan(format, sign);
			want = make_nan(format, sign, 1, 0U);
			check_bits(got, want, "quiet_nan, %s, sign %u", format_name(format), sign);
			want = make_bits(hand->quiet_nan.high | sign_bit.high, hand->quiet_nan.low | sign_bit.low);
			check_bits(got, want, "quiet_nan by hand, %s, sign %u", format_name(format), sign);

			/* The smallest normal value has no function; the hand value checks the builder. */
			got = make_smallest_normal(format, sign);
			want = make_bits(hand->smallest_normal.high | sign_bit.high, hand->smallest_normal.low | sign_bit.low);
			check_bits(got, want, "smallest normal by hand, %s, sign %u", format_name(format), sign);
		}
	}
	check_report(0U, 0, "special values");
	check(zed_raise_calls == 0U, "special values raised");
}

/*
 * Takes an encoding apart into a struct that starts full of ones, so that a
 * member left unwritten shows.
 */
static void
unpack(
	const struct zfp_format *format,
	struct zfp_bits bits,
	struct zfp_unpacked *unpacked)
{
	/* Every byte of the result is set before the call. */
	memset(unpacked, 0xff, sizeof(*unpacked));
	zfp_unpack(format, bits, unpacked);
}

/*
 * Checks an encoding that is a number against the value MPFR reads from it.
 */
static void
check_number(
	const struct zfp_format *format,
	struct zfp_bits bits,
	enum zfp_kind kind)
{
	struct zfp_unpacked unpacked;
	mpfr_t value;
	mpfr_t rebuilt;
	mpz_t significand;
	unsigned int want_sign;
	unsigned int position;
	unsigned long leading;
	long weight;
	int exact;
	int negative;
	int order;

	/* The value of the encoding, and its sign. */
	mpfr_init2(value, VALUE_PRECISION);
	mpfr_init2(rebuilt, VALUE_PRECISION);
	mpz_init(significand);
	oracle_load(value, format, bits);
	want_sign = 0U;
	negative = mpfr_signbit(value);
	if (negative != 0)
		want_sign = 1U;

	/* The kind and the sign are as expected, and it is not quiet. */
	unpack(format, bits, &unpacked);
	check(unpacked.kind == kind, "unpack kind, %s, %016llx %016llx: %d, want %d", format_name(format), (unsigned long long)bits.high, (unsigned long long)bits.low, (int)unpacked.kind, (int)kind);
	check(unpacked.sign == want_sign, "unpack sign, %s, %016llx %016llx", format_name(format), (unsigned long long)bits.high, (unsigned long long)bits.low);
	check(unpacked.quiet == 0, "unpack quiet of a number, %s", format_name(format));

	/* The leading bit is at P - 1, with nothing above it. */
	position = format->precision - 1U;
	load_limbs(significand, unpacked.significand, ZFP_SIGNIFICAND_LIMBS);
	leading = (unsigned long)mpz_sizeinbase(significand, 2);
	check(leading == (unsigned long)format->precision, "unpack leading bit, %s, %016llx %016llx: %lu bits", format_name(format), (unsigned long long)bits.high, (unsigned long long)bits.low, leading);

	/* significand * 2^(exponent - (P - 1)) is the magnitude. */
	weight = (long)unpacked.exponent - (long)position;
	exact = mpfr_set_z_2exp(rebuilt, significand, (mpfr_exp_t)weight, MPFR_RNDN);
	mpfr_abs(value, value, MPFR_RNDN);
	order = mpfr_cmp(rebuilt, value);
	check(exact == 0 && order == 0, "unpack value, %s, %016llx %016llx: exponent %d", format_name(format), (unsigned long long)bits.high, (unsigned long long)bits.low, unpacked.exponent);
	mpz_clear(significand);
	mpfr_clear(rebuilt);
	mpfr_clear(value);
}

/*
 * Checks a finite value that is not 0: whether it is normal follows from its
 * magnitude.
 */
static void
check_value(
	const struct zfp_format *format,
	struct zfp_bits bits)
{
	mpfr_t value;
	enum zfp_kind kind;
	int order;

	/* A value below 2^emin is subnormal. */
	mpfr_init2(value, VALUE_PRECISION);
	oracle_load(value, format, bits);
	mpfr_abs(value, value, MPFR_RNDN);
	kind = ZFP_KIND_NORMAL;
	order = mpfr_cmp_ui_2exp(value, 1U, (mpfr_exp_t)format->min_exponent);
	if (order < 0)
		kind = ZFP_KIND_SUBNORMAL;
	mpfr_clear(value);

	/* The rest of the checks. */
	check_number(format, bits, kind);
}

/*
 * Checks the infinities, the zeros and the ends of the finite range of one
 * format.
 */
static void
check_fixed_values(
	const struct zfp_format *format)
{
	struct zfp_unpacked unpacked;
	struct zfp_bits bits;
	unsigned int sign;
	unsigned int kind;

	/* Both signs of zero and infinity carry nothing but the sign. */
	for (sign = 0U; sign < 2U; sign++) {
		for (kind = 0U; kind < 2U; kind++) {
			bits = make_zero(format, sign);
			if (kind == 1U)
				bits = make_infinity(format, sign);
			unpack(format, bits, &unpacked);
			if (kind == 0U) {
				check(unpacked.kind == ZFP_KIND_ZERO, "unpack zero kind, %s", format_name(format));
			} else {
				check(unpacked.kind == ZFP_KIND_INFINITE, "unpack infinity kind, %s", format_name(format));
			}
			check(unpacked.sign == sign, "unpack special sign, %s", format_name(format));
			check(unpacked.quiet == 0 && unpacked.exponent == 0, "unpack special quiet and exponent, %s", format_name(format));
			check(unpacked.significand[0] == 0U && unpacked.significand[1] == 0U, "unpack special significand, %s", format_name(format));
		}

		/* The largest, the smallest normal and the smallest subnormal value. */
		bits = make_maximum(format, sign);
		check_value(format, bits);
		bits = make_smallest_normal(format, sign);
		check_value(format, bits);
		bits = make_smallest(format, sign);
		check_value(format, bits);
	}
}

/*
 * Checks the quiet and the signaling NaNs of one format.
 */
static void
check_nans(
	const struct zfp_format *format)
{
	static const uint32_t payloads[] = { 1U, 0x1234U, 0xffffffffU, 0U };
	struct zfp_unpacked unpacked;
	struct zfp_bits bits;
	unsigned int sign;
	unsigned int index;
	int quiet;

	/* Every payload, quiet and signaling; a signaling NaN needs a payload. */
	for (sign = 0U; sign < 2U; sign++) {
		for (quiet = 0; quiet < 2; quiet++) {
			for (index = 0U; index < sizeof(payloads) / sizeof(payloads[0]); index++) {
				if (quiet == 0 && payloads[index] == 0U)
					continue;
				bits = make_nan(format, sign, quiet, payloads[index]);
				unpack(format, bits, &unpacked);
				check(unpacked.kind == ZFP_KIND_NAN, "unpack NaN kind, %s, payload %x", format_name(format), (unsigned int)payloads[index]);
				check(unpacked.quiet == quiet, "unpack NaN quiet, %s, payload %x: %d", format_name(format), (unsigned int)payloads[index], unpacked.quiet);
				check(unpacked.sign == sign, "unpack NaN sign, %s", format_name(format));
				check(unpacked.exponent == 0 && unpacked.significand[0] == 0U && unpacked.significand[1] == 0U, "unpack NaN rest, %s", format_name(format));
			}
		}
	}
}

/*
 * Checks the x87 encodings with a wrong or unusual leading bit, with both
 * signs and with rubbish in the 48 bits above the sign.
 */
static void
check_x87_table(void)
{
	const struct x87_row *row;
	struct zfp_unpacked unpacked;
	struct zfp_bits bits;
	uint64_t rubbish;
	unsigned int index;
	unsigned int sign;
	unsigned int round;

	/* Every row, both signs, first clean and then with rubbish. */
	for (index = 0U; index < sizeof(x87_rows) / sizeof(x87_rows[0]); index++) {
		row = &x87_rows[index];
		for (sign = 0U; sign < 2U; sign++) {
			for (round = 0U; round < 2U; round++) {
				rubbish = 0U;
				if (round == 1U)
					rubbish = random_64() & ~(uint64_t)0xffffU;
				bits = make_bits(row->high | ((uint64_t)sign << 15) | rubbish, row->low);
				unpack(&zfp_x87_extended, bits, &unpacked);
				check(unpacked.kind == row->kind, "x87 row %u sign %u: kind %d, want %d", index, sign, (int)unpacked.kind, (int)row->kind);
				check(unpacked.sign == sign, "x87 row %u sign %u: sign %u", index, sign, unpacked.sign);
				check(unpacked.quiet == row->quiet, "x87 row %u sign %u: quiet %d", index, sign, unpacked.quiet);
				check(unpacked.exponent == row->exponent, "x87 row %u sign %u: exponent %d", index, sign, unpacked.exponent);
				check(unpacked.significand[0] == row->significand && unpacked.significand[1] == 0U, "x87 row %u sign %u: significand %016llx", index, sign, (unsigned long long)unpacked.significand[0]);
			}
		}
	}
}

/*
 * Checks unpack on random and special encodings of every format.
 */
static void
check_unpack(void)
{
	const struct zfp_format *format;
	struct zfp_unpacked unpacked;
	struct zfp_unpacked dirty;
	struct zfp_bits bits;
	struct zfp_bits rubbish;
	uint64_t noise;
	unsigned int number;
	int round;

	/* Nothing here reports anything. */
	zed_reset();
	for (number = 0U; number < 4U; number++) {
		format = all_formats[number];

		/* The random values. */
		for (round = 0; round < UNPACK_ROUNDS; round++) {
			bits = random_any(format);
			check_value(format, bits);

			/* The bits a format does not use must not matter. */
			noise = random_64();
			rubbish = bits;
			if (format->precision == 24U)
				rubbish.low |= noise << 32;
			if (format->precision == 64U)
				rubbish.high |= noise << 16;
			unpack(format, bits, &unpacked);
			unpack(format, rubbish, &dirty);
			check(unpacked.kind == dirty.kind && unpacked.sign == dirty.sign && unpacked.exponent == dirty.exponent &&
			    unpacked.significand[0] == dirty.significand[0] && unpacked.significand[1] == dirty.significand[1],
			    "unused bits, %s, %016llx %016llx", format_name(format), (unsigned long long)rubbish.high, (unsigned long long)rubbish.low);
		}

		/* The special values. */
		check_fixed_values(format);
		check_nans(format);
	}

	/* The x87 encodings of the table. */
	check_x87_table();
	check_report(0U, 0, "unpack");
	check(zed_raise_calls == 0U, "unpack raised");
}

/*
 * Sets one bit of a wide value.
 */
static void
wide_set_bit(
	struct zfp_wide *wide,
	unsigned int position)
{
	/* The limb and the bit in it. */
	wide->limb[position / 64U] |= (uint64_t)1 << (position % 64U);
}

/*
 * Makes the wide value 2^count - 1, or 0 for count 0.
 */
static void
wide_ones(
	struct zfp_wide *wide,
	unsigned int count)
{
	unsigned int index;

	/* Starts from 0. */
	for (index = 0U; index < ZFP_WIDE_LIMBS; index++)
		wide->limb[index] = 0U;

	/* Sets the low bits one by one. */
	for (index = 0U; index < count; index++)
		wide_set_bit(wide, index);
}

/*
 * Makes a random value of 1 to 256 bits and returns its bit length.  The kinds
 * are any bits, all ones, a one and zeros, a one and a few low bits, and a one
 * with bits near the place where a rounding to P bits cuts.
 */
static unsigned int
random_wide(
	const struct zfp_format *format,
	struct zfp_wide *wide)
{
	uint64_t kind;
	uint64_t near_precision;
	uint64_t last_bit;
	unsigned int length;
	unsigned int index;
	unsigned int count;
	unsigned int guard;
	unsigned int width;

	/* Picks a length, often near P, so that the bits to drop are few. */
	length = 1U + (unsigned int)random_below(WIDE_BITS);
	near_precision = random_below(2U);
	if (near_precision == 0U)
		length = format->precision - 2U + (unsigned int)random_below(8U);

	/* Fills the limbs with the bits of one kind. */
	kind = random_below(5U);
	for (index = 0U; index < ZFP_WIDE_LIMBS; index++) {
		wide->limb[index] = random_64();
		if (kind == 1U)
			wide->limb[index] = UINT64_MAX;
		if (kind >= 2U)
			wide->limb[index] = 0U;
	}
	if (kind == 3U)
		wide->limb[0] = random_below(16U);

	/* Sets bits around the guard bit, and sometimes the last one. */
	if (kind == 4U && length > format->precision + 1U) {
		guard = length - format->precision - 1U;
		for (count = 0U; count < 3U; count++)
			wide_set_bit(wide, guard - 1U + (unsigned int)random_below(3U));
		last_bit = random_below(2U);
		if (last_bit == 0U)
			wide_set_bit(wide, 0U);
	}

	/* Cuts the value to its length and sets the leading bit. */
	for (index = 0U; index < ZFP_WIDE_LIMBS; index++) {
		if (64U * index >= length) {
			wide->limb[index] = 0U;
		} else if (length - 64U * index < 64U) {
			width = length - 64U * index;
			wide->limb[index] &= ((uint64_t)1 << width) - 1U;
		}
	}
	wide_set_bit(wide, length - 1U);

	/* The bit length of the value. */
	return length;
}

/*
 * Picks the weight of a leading bit: near the bottom of the range, near 1 or
 * near the top.
 */
static int64_t
random_weight(
	const struct zfp_format *format)
{
	int64_t precision;
	int64_t weight;
	uint64_t pick;

	/* The three neighbourhoods. */
	precision = (int64_t)format->precision;
	pick = random_below(3U);
	if (pick == 0U) {
		weight = (int64_t)format->min_exponent - precision - 3 + (int64_t)random_below((uint64_t)precision + 7U);
	} else if (pick == 1U) {
		weight = -precision + (int64_t)random_below(2U * (uint64_t)precision + 1U);
	} else {
		weight = (int64_t)format->max_exponent - 2 + (int64_t)random_below(5U);
	}

	/* The weight of the leading bit. */
	return weight;
}

/*
 * Compares one rounding with the oracle: the bits, the status, the exceptions
 * and the one call that raises them, and errno, which must stay.
 */
static void
check_pack_case(
	const struct zfp_format *format,
	int mode,
	unsigned int sign,
	int64_t scale,
	const struct zfp_wide *wide,
	int sticky)
{
	struct oracle_value want;
	struct zfp_bits got;
	unsigned int status;
	unsigned int want_calls;
	unsigned int want_exceptions;

	/* The rounding, with a status that shows when it is not written. */
	status = 0xffffffffU;
	zed_reset();
	got = zfp_round_pack(format, mode, sign, scale, wide, sticky, &status);
	want = oracle_pack(format, mode, sign, scale, wide, sticky);

	/* The bits and the status. */
	check_bits(got, want.bits, "pack %s %s sign %u scale %lld limbs %016llx %016llx %016llx %016llx sticky %d", format_name(format), mode_name(mode), sign, (long long)scale,
	    (unsigned long long)wide->limb[3], (unsigned long long)wide->limb[2], (unsigned long long)wide->limb[1], (unsigned long long)wide->limb[0], sticky);
	check(status == want.status, "pack status %s %s sign %u scale %lld sticky %d: %u, want %u", format_name(format), mode_name(mode), sign, (long long)scale, sticky, status, want.status);

	/* The exceptions, raised by one call or none. */
	want_exceptions = exceptions_of(want.status);
	check_report(want_exceptions, 0, "pack report %s %s sign %u scale %lld sticky %d", format_name(format), mode_name(mode), sign, (long long)scale, sticky);
	want_calls = 0U;
	if (want.status != 0U)
		want_calls = 1U;
	check(zed_raise_calls == want_calls, "pack raise calls %s %s: %u, want %u", format_name(format), mode_name(mode), zed_raise_calls, want_calls);
}

/*
 * Rounds random values of every format in every direction.
 */
static void
check_pack_random(void)
{
	const struct zfp_format *format;
	struct zfp_wide wide;
	unsigned int number;
	unsigned int sign;
	unsigned int length;
	int64_t weight;
	int64_t scale;
	int sticky;
	int allowed;
	int mode;
	int round;

	/* Every format and direction takes its share of random values. */
	for (number = 0U; number < 4U; number++) {
		format = all_formats[number];
		for (mode = 0; mode < ZFP_MODES; mode++) {
			for (round = 0; round < PACK_ROUNDS; round++) {
				length = random_wide(format, &wide);
				weight = random_weight(format);
				scale = weight - ((int64_t)length - 1);
				sign = (unsigned int)random_below(2U);

				/* A sticky rest only where the caller may leave the rest unknown. */
				allowed = 0;
				if (length >= format->precision + 2U) {
					allowed = 1;
				} else if (weight < (int64_t)format->min_exponent - 1 && scale <= (int64_t)format->min_exponent - (int64_t)format->precision) {
					allowed = 1;
				}
				sticky = 0;
				if (allowed != 0)
					sticky = (int)random_below(2U);
				check_pack_case(format, mode, sign, scale, &wide, sticky);
			}
		}
	}
}

/*
 * Rounds W = 8 K + g for the three kinds of K and every g, at the weights
 * where the ranges meet.
 */
static void
check_pack_exhaustive(void)
{
	const struct zfp_format *format;
	struct zfp_wide wide;
	int64_t weights[4];
	int64_t scale;
	unsigned int number;
	unsigned int precision;
	unsigned int kind;
	unsigned int guard_bits;
	unsigned int index;
	unsigned int sign;
	unsigned int place;
	int sticky;
	int mode;

	/* Every format, with K of P bits. */
	for (number = 0U; number < 4U; number++) {
		format = all_formats[number];
		precision = format->precision;
		weights[0] = 0;
		weights[1] = format->min_exponent;
		weights[2] = (int64_t)format->min_exponent - 1;
		weights[3] = format->max_exponent;
		for (kind = 0U; kind < 3U; kind++) {
			for (guard_bits = 0U; guard_bits < 8U; guard_bits++) {
				/* K is 2^(P-1), 2^(P-1) + 1 or 2^P - 1, three places up, with g below. */
				wide_ones(&wide, 0U);
				wide_set_bit(&wide, precision + 2U);
				if (kind == 1U)
					wide_set_bit(&wide, 3U);
				if (kind == 2U) {
					for (index = 3U; index < precision + 3U; index++)
						wide_set_bit(&wide, index);
				}
				wide.limb[0] |= guard_bits;

				/* Every weight, sticky, sign and direction. */
				for (place = 0U; place < 4U; place++) {
					scale = weights[place] - (int64_t)(precision + 2U);
					for (sticky = 0; sticky < 2; sticky++) {
						for (sign = 0U; sign < 2U; sign++) {
							for (mode = 0; mode < ZFP_MODES; mode++)
								check_pack_case(format, mode, sign, scale, &wide, sticky);
						}
					}
				}
			}
		}
	}
}

/*
 * Returns the value of a row's class with a sign, from testlib's builders.
 */
static struct zfp_bits
class_value(
	const struct zfp_format *format,
	enum result_class result,
	unsigned int sign)
{
	struct zfp_bits value;

	/* One builder for each class. */
	switch (result) {
	case RESULT_ZERO:
		value = make_zero(format, sign);
		break;
	case RESULT_MIN_SUBNORMAL:
		value = make_smallest(format, sign);
		break;
	case RESULT_MIN_NORMAL:
		value = make_smallest_normal(format, sign);
		break;
	case RESULT_MAXIMUM:
		value = make_maximum(format, sign);
		break;
	default:
		value = make_infinity(format, sign);
		break;
	}

	/* The value of the class. */
	return value;
}

/*
 * Compares one rounding with a value and a status written by hand.
 */
static void
check_pack_value(
	const struct zfp_format *format,
	int mode,
	unsigned int sign,
	int64_t scale,
	const struct zfp_wide *wide,
	int sticky,
	enum result_class result,
	unsigned int status,
	const char *name)
{
	struct zfp_bits got;
	struct zfp_bits want;
	unsigned int got_status;
	unsigned int want_exceptions;
	unsigned int want_calls;

	/* The rounding and the value the table gives. */
	got_status = 0xffffffffU;
	zed_reset();
	got = zfp_round_pack(format, mode, sign, scale, wide, sticky, &got_status);
	want = class_value(format, result, sign);

	/* The value, the status, the exceptions and the number of calls. */
	check_bits(got, want, "%s, %s, %s, sign %u", name, format_name(format), mode_name(mode), sign);
	check(got_status == status, "%s status, %s, %s, sign %u: %u, want %u", name, format_name(format), mode_name(mode), sign, got_status, status);
	want_exceptions = exceptions_of(status);
	check_report(want_exceptions, 0, "%s report, %s, %s, sign %u", name, format_name(format), mode_name(mode), sign);
	want_calls = 0U;
	if (status != 0U)
		want_calls = 1U;
	check(zed_raise_calls == want_calls, "%s raise calls, %s, %s, sign %u: %u", name, format_name(format), mode_name(mode), sign, zed_raise_calls);
}

/*
 * Rounds one value of a row with both signs in every direction.
 */
static void
check_pack_row(
	const struct zfp_format *format,
	const struct pack_row *row,
	const struct zfp_wide *wide,
	int64_t scale)
{
	const struct pack_expected *expected;
	unsigned int sign;
	int mode;

	/* Both signs and the four directions. */
	for (sign = 0U; sign < 2U; sign++) {
		for (mode = 0; mode < ZFP_MODES; mode++) {
			expected = &row->expected[sign][mode];
			check_pack_value(format, mode, sign, scale, wide, 0, expected->result, expected->status, row->name);
		}
	}
}

/*
 * Checks the values at the ends of every format against the table written by
 * hand from the rules of fpformat.h.
 */
static void
check_pack_table(void)
{
	const struct zfp_format *format;
	struct zfp_wide wide;
	int64_t emin;
	int64_t emax;
	int64_t precision;
	int64_t far;
	unsigned int number;
	unsigned int sign;
	int mode;

	/* Every format has the same rows at its own ends. */
	far = (int64_t)1 << 60;
	for (number = 0U; number < 4U; number++) {
		format = all_formats[number];
		emin = format->min_exponent;
		emax = format->max_exponent;
		precision = format->precision;

		/* MAX + 1/2 ulp: P + 1 ones up to emax. */
		wide_ones(&wide, format->precision + 1U);
		check_pack_row(format, &row_half_above_maximum, &wide, emax - precision);

		/* 2^(emax + 1), and the same far past the range. */
		wide_ones(&wide, 1U);
		check_pack_row(format, &row_overflow, &wide, emax + 1);
		check_pack_row(format, &row_overflow, &wide, far);

		/* One half of the smallest subnormal value, and the same far below. */
		check_pack_row(format, &row_half_of_minimum, &wide, emin - precision);
		check_pack_row(format, &row_half_of_minimum, &wide, -far);

		/*
		 * 3 with its last bit 2^32 + 1 places below that of a subnormal value: the
		 * bits to drop do not fit in 32 bits, and the value rounds as any below half.
		 */
		wide_ones(&wide, 2U);
		check_pack_row(format, &row_half_of_minimum, &wide, emin - (precision - 1) - (((int64_t)1 << 32) + 1));

		/* Three quarters of it. */
		wide_ones(&wide, 2U);
		check_pack_row(format, &row_three_quarters_of_minimum, &wide, emin - precision - 1);

		/* The values just below 2^emin, to nearest: whether tiny differs. */
		for (sign = 0U; sign < 2U; sign++) {
			wide_ones(&wide, format->precision + 2U);
			wide.limb[0] &= ~(uint64_t)2U;
			check_pack_value(format, ZFP_ROUND_NEAREST, sign, emin - precision - 2, &wide, 0, RESULT_MIN_NORMAL, STATUS_UNDERFLOW, "2^emin - 3 * 2^(emin-P-2)");
			wide_ones(&wide, format->precision + 2U);
			check_pack_value(format, ZFP_ROUND_NEAREST, sign, emin - precision - 2, &wide, 0, RESULT_MIN_NORMAL, ZFP_INEXACT, "2^emin - 2^(emin-P-2)");
		}

		/* An exact subnormal value raises nothing, and a wide of 0 is a zero of the sign. */
		for (mode = 0; mode < ZFP_MODES; mode++) {
			for (sign = 0U; sign < 2U; sign++) {
				wide_ones(&wide, 1U);
				check_pack_value(format, mode, sign, emin - precision + 1, &wide, 0, RESULT_MIN_SUBNORMAL, 0U, "exact TRUE_MIN");
				wide_ones(&wide, 0U);
				check_pack_value(format, mode, sign, 0, &wide, 0, RESULT_ZERO, 0U, "zero");
				check_pack_value(format, mode, sign, far, &wide, 0, RESULT_ZERO, 0U, "zero, far scale");
			}
		}
	}
}

/*
 * Checks that the NaN operands give one result and the exceptions wanted.
 */
static void
check_propagated(
	const struct zfp_format *format,
	const struct zfp_bits *operands,
	unsigned int count,
	struct zfp_bits want,
	unsigned int want_exceptions,
	const char *name)
{
	struct zfp_bits result;
	unsigned int want_calls;
	int handled;

	/* The call, with a result that shows when it is not written. */
	result = make_bits(0x1234U, 0x5678U);
	zed_reset();
	handled = __libm_ld_propagate(format, operands, count, &result);

	/* It takes over, with this result and at most one raising call. */
	check(handled == 1, "propagate %s, %s: not handled", name, format_name(format));
	check_bits(result, want, "propagate %s, %s", name, format_name(format));
	check_report(want_exceptions, 0, "propagate %s report, %s", name, format_name(format));
	want_calls = 0U;
	if (want_exceptions != 0U)
		want_calls = 1U;
	check(zed_raise_calls == want_calls, "propagate %s raise calls, %s: %u", name, format_name(format), zed_raise_calls);
}

/*
 * Checks the choice of the NaN result of a long format.
 */
static void
check_propagate(
	const struct zfp_format *format)
{
	struct zfp_bits operands[3];
	struct zfp_bits invalid[3];
	struct zfp_bits number;
	struct zfp_bits quiet;
	struct zfp_bits other_quiet;
	struct zfp_bits signaling;
	struct zfp_bits quieted;
	struct zfp_bits default_nan;
	struct zfp_bits result;
	struct zfp_bits untouched;
	unsigned int sign;
	unsigned int index;
	int handled;

	/* Numbers, zeros and infinities leave the result alone. */
	number = make_integer(format, 3);
	operands[0] = number;
	operands[1] = make_zero(format, 1U);
	operands[2] = make_infinity(format, 0U);
	untouched = make_bits(0x1234U, 0x5678U);
	result = untouched;
	zed_reset();
	handled = __libm_ld_propagate(format, operands, 3U, &result);
	check(handled == 0, "propagate numbers, %s: handled", format_name(format));
	check_bits(result, untouched, "propagate numbers keep the result, %s", format_name(format));
	check_report(0U, 0, "propagate numbers report, %s", format_name(format));
	check(zed_raise_calls == 0U, "propagate numbers raised, %s", format_name(format));

	/* Quiet and signaling NaNs of both signs. */
	default_nan = make_nan(format, 0U, 1, 0U);
	for (sign = 0U; sign < 2U; sign++) {
		quiet = make_nan(format, sign, 1, 5U);
		other_quiet = make_nan(format, sign ^ 1U, 1, 9U);
		signaling = make_nan(format, sign, 0, 5U);
		quieted = make_nan(format, sign, 1, 5U);

		/* One quiet NaN keeps its bits and raises nothing. */
		operands[0] = quiet;
		check_propagated(format, operands, 1U, quiet, 0U, "quiet");

		/* A signaling one is made quiet, keeps payload and sign, and raises. */
		operands[0] = signaling;
		check_propagated(format, operands, 1U, quieted, ZED_FE_INVALID, "signaling");
		operands[0] = number;
		operands[1] = signaling;
		check_propagated(format, operands, 2U, quieted, ZED_FE_INVALID, "number, signaling");

		/* The first NaN gives the result. */
		operands[0] = quiet;
		operands[1] = other_quiet;
		check_propagated(format, operands, 2U, quiet, 0U, "quiet, quiet");
		operands[0] = quiet;
		operands[1] = make_nan(format, sign ^ 1U, 0, 7U);
		check_propagated(format, operands, 2U, quiet, ZED_FE_INVALID, "quiet, signaling");
		operands[0] = number;
		operands[1] = quiet;
		operands[2] = make_nan(format, sign ^ 1U, 0, 7U);
		check_propagated(format, operands, 3U, quiet, ZED_FE_INVALID, "number, quiet, signaling");

		/* Several signaling ones raise once. */
		operands[0] = signaling;
		operands[1] = make_nan(format, sign ^ 1U, 0, 7U);
		operands[2] = signaling;
		check_propagated(format, operands, 3U, quieted, ZED_FE_INVALID, "three signaling");
	}

	/* The three invalid encodings of the x87 format give the default NaN. */
	if (format->precision != 64U)
		return;
	for (sign = 0U; sign < 2U; sign++) {
		invalid[0] = make_bits(0x7fffU | ((uint64_t)sign << 15), 0U);
		invalid[1] = make_bits(0x7fffU | ((uint64_t)sign << 15), 0x4000000000000000U);
		invalid[2] = make_bits(0x3fffU | ((uint64_t)sign << 15), 0x7fffffffffffffffU);
		for (index = 0U; index < 3U; index++) {
			operands[0] = invalid[index];
			check_propagated(format, operands, 1U, default_nan, ZED_FE_INVALID, "invalid");
			operands[1] = make_nan(format, sign, 1, 5U);
			check_propagated(format, operands, 2U, default_nan, ZED_FE_INVALID, "invalid, quiet");
			operands[0] = operands[1];
			operands[1] = invalid[index];
			check_propagated(format, operands, 2U, operands[0], ZED_FE_INVALID, "quiet, invalid");
		}
	}
}

/*
 * Checks the domain error and the pole of a long format.
 */
static void
check_reports(
	const struct zfp_format *format)
{
	struct zfp_bits got;
	struct zfp_bits want;
	unsigned int sign;

	/* A domain error: EDOM, FE_INVALID and the default NaN. */
	zed_reset();
	got = __libm_ld_invalid(format);
	want = make_nan(format, 0U, 1, 0U);
	check_bits(got, want, "invalid, %s", format_name(format));
	check_report(ZED_FE_INVALID, zed_edom, "invalid report, %s", format_name(format));

	/* A pole: ERANGE, FE_DIVBYZERO and the infinity of the sign. */
	for (sign = 0U; sign < 2U; sign++) {
		zed_reset();
		got = __libm_ld_pole(format, sign);
		want = make_infinity(format, sign);
		check_bits(got, want, "pole, %s, sign %u", format_name(format), sign);
		check_report(ZED_FE_DIVBYZERO, zed_erange, "pole report, %s, sign %u", format_name(format), sign);
	}
}

/*
 * Checks one rounding through __libm_ld_finish: the value, the exceptions and
 * errno, which changes only for an overflow or an underflow.
 */
static void
check_finish_value(
	const struct zfp_format *format,
	int mode,
	unsigned int sign,
	int64_t scale,
	const struct zfp_wide *wide,
	int sticky,
	struct zfp_bits want,
	unsigned int status,
	const char *name)
{
	struct zfp_bits got;
	unsigned int want_exceptions;
	int want_errno;

	/* The rounding and what it reports. */
	zed_reset();
	got = __libm_ld_finish(format, mode, sign, scale, wide, sticky);
	want_exceptions = exceptions_of(status);
	want_errno = errno_of(status);
	check_bits(got, want, "finish %s, %s, %s, sign %u", name, format_name(format), mode_name(mode), sign);
	check_report(want_exceptions, want_errno, "finish %s report, %s, %s, sign %u", name, format_name(format), mode_name(mode), sign);
}

/*
 * Checks the range errors of __libm_ld_finish of a long format.
 */
static void
check_finish(
	const struct zfp_format *format)
{
	const struct pack_expected *expected;
	struct zfp_wide wide;
	struct zfp_bits want;
	int64_t emin;
	int64_t emax;
	int64_t precision;
	unsigned int sign;
	int mode;

	/* The ends of the range and the middle, in every direction and sign. */
	emin = format->min_exponent;
	emax = format->max_exponent;
	precision = format->precision;
	for (sign = 0U; sign < 2U; sign++) {
		for (mode = 0; mode < ZFP_MODES; mode++) {
			/* A true overflow is ERANGE. */
			wide_ones(&wide, 1U);
			expected = &row_overflow.expected[sign][mode];
			want = class_value(format, expected->result, sign);
			check_finish_value(format, mode, sign, emax + 1, &wide, 0, want, expected->status, "overflow");

			/* So is an underflow. */
			expected = &row_half_of_minimum.expected[sign][mode];
			want = class_value(format, expected->result, sign);
			check_finish_value(format, mode, sign, emin - precision, &wide, 0, want, expected->status, "underflow");

			/* MAX + 1/2 ulp is a range error only where it gives the infinity. */
			wide_ones(&wide, format->precision + 1U);
			expected = &row_half_above_maximum.expected[sign][mode];
			want = class_value(format, expected->result, sign);
			check_finish_value(format, mode, sign, emax - precision, &wide, 0, want, expected->status, "MAX + 1/2 ulp");

			/* An exact result leaves errno alone. */
			wide_ones(&wide, 1U);
			want = make_integer(format, 1);
			if (sign != 0U)
				want = make_integer(format, -1);
			check_finish_value(format, mode, sign, 0, &wide, 0, want, 0U, "exact one");
		}

		/* 2^P + 1 is only inexact to nearest: errno stays. */
		wide_ones(&wide, 1U);
		wide_set_bit(&wide, format->precision);
		/* The leading bit is in the low half of the x87 format and the high half of binary128. */
		if (format->precision == 64U) {
			want = make_value(format, sign, (int)format->precision, 0U, (uint64_t)1 << 63);
		} else {
			want = make_value(format, sign, (int)format->precision, (uint64_t)1 << 48, 0U);
		}
		check_finish_value(format, ZFP_ROUND_NEAREST, sign, 0, &wide, 0, want, ZFP_INEXACT, "2^P + 1");
	}
}

/*
 * Checks that __libm_ld_finish passes the sticky rest on: with it an exact
 * looking value is inexact, and rounds away from zero in the outward
 * direction.
 */
static void
check_finish_sticky(
	const struct zfp_format *format)
{
	struct zfp_wide wide;
	struct zfp_bits power;
	struct zfp_bits above;
	struct zfp_bits tiny;
	struct zfp_bits want;
	int64_t emin;
	int64_t precision;
	unsigned int sign;
	int outward;
	int mode;

	/* Both signs and the four directions. */
	emin = format->min_exponent;
	precision = format->precision;
	for (sign = 0U; sign < 2U; sign++) {
		/* 2^(P + 1) and the value after it, whose leading bits are in either half. */
		if (format->precision == 64U) {
			power = make_value(format, sign, (int)format->precision + 1, 0U, (uint64_t)1 << 63);
			above = make_value(format, sign, (int)format->precision + 1, 0U, ((uint64_t)1 << 63) | 1U);
		} else {
			power = make_value(format, sign, (int)format->precision + 1, (uint64_t)1 << 48, 0U);
			above = make_value(format, sign, (int)format->precision + 1, (uint64_t)1 << 48, 1U);
		}

		/* Every direction rounds the same two values. */
		for (mode = 0; mode < ZFP_MODES; mode++) {
			/* The direction that moves this sign away from zero. */
			outward = 0;
			if (sign == 0U && mode == ZFP_ROUND_UPWARD) {
				outward = 1;
			} else if (sign != 0U && mode == ZFP_ROUND_DOWNWARD) {
				outward = 1;
			}

			/* 2^(P + 1) and a rest: only inexact, and errno stays. */
			wide_ones(&wide, 0U);
			wide_set_bit(&wide, format->precision + 1U);
			want = power;
			if (outward != 0)
				want = above;

			/* Rounds it with the rest, which must be passed on. */
			check_finish_value(format, mode, sign, 0, &wide, 1, want, ZFP_INEXACT, "2^(P+1) and a rest");

			/* A value far below TRUE_MIN and a rest: an underflow. */
			wide_ones(&wide, 1U);
			tiny = make_zero(format, sign);
			if (outward != 0)
				tiny = make_smallest(format, sign);

			/* Rounds it with the rest, which sets ERANGE. */
			check_finish_value(format, mode, sign, emin - precision - 4, &wide, 1, tiny, STATUS_UNDERFLOW, "far below TRUE_MIN and a rest");
		}
	}
}

/*
 * Checks that a NaN of binary128 keeps the payload of its high half.
 */
static void
check_high_payload(void)
{
	struct zfp_bits operands[1];
	struct zfp_bits quieted;
	uint64_t sign_bit;
	unsigned int sign;

	/* Both signs, with values written by hand. */
	for (sign = 0U; sign < 2U; sign++) {
		sign_bit = (uint64_t)sign << 63;
		quieted = make_bits(sign_bit | 0x7fff800012345678U, 0U);

		/* A signaling NaN is made quiet and keeps the payload. */
		operands[0] = make_bits(sign_bit | 0x7fff000012345678U, 0U);
		check_propagated(&zfp_binary128, operands, 1U, quieted, ZED_FE_INVALID, "signaling, high payload");

		/* A quiet one is returned as it is. */
		operands[0] = quieted;
		check_propagated(&zfp_binary128, operands, 1U, quieted, 0U, "quiet, high payload");
	}
}

/*
 * Checks long-double-support.c with both long formats.
 */
static void
check_support(void)
{
	unsigned int number;

	/* The x87 format and binary128. */
	for (number = 0U; number < 2U; number++) {
		check_propagate(long_formats[number]);
		check_reports(long_formats[number]);
		check_finish(long_formats[number]);
		check_finish_sticky(long_formats[number]);
	}

	/* Only binary128 has a payload in the high half. */
	check_high_payload();
}
