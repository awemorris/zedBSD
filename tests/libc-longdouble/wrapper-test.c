/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The public functions of long-double.c, called as a program calls them.
 *
 * Each call is compared, bit for bit and with the exceptions, errno and the
 * number of times the rounding direction is asked, with the function of the
 * core it must call.  The results of finite canonical operands are also
 * compared with the host's libm, whose long double is the x87 format too.
 * The host runs with its own rounding direction set like the library's, for
 * every direction the library's <fenv.h> defines.
 */

#include <fenv.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "tests/libc-longdouble/testlib.h"
#include "src/libc/math/long-double-core.h"

/* The format of the host's and the library's long double. */
#define FORMAT ZFP_LONG_DOUBLE

/* How many random operands, pairs and triples each direction is given. */
#define RANDOM_UNARY 3000
#define RANDOM_BINARY 3000
#define RANDOM_TERNARY 3000

/* The most special operands the table holds. */
#define SPECIAL_MAXIMUM 48U

/* The byte the unused bytes of a stored long double are filled with. */
#define PADDING_BYTE 0xa5

/*
 * One operand and whether the host's libm may be asked about it: it must be a
 * finite value in its canonical encoding.
 */
struct operand {
	struct zfp_bits bits;
	int finite;
};

/* What one call gave: the results, what it reported, and what it asked. */
struct outcome {
	struct zfp_bits first;
	struct zfp_bits second;
	long long number;
	unsigned int raised;
	int error;
	unsigned int reads;
};

/* A function of one long double, and the core call it must be. */
struct unary_row {
	const char *name;
	long double (*wrapper)(long double);
	struct zfp_bits (*core)(struct zfp_bits);
	long double (*host)(long double);
	unsigned int reads;
};

/* A function of two long doubles, and the core call it must be. */
struct binary_row {
	const char *name;
	long double (*wrapper)(long double, long double);
	struct zfp_bits (*core)(struct zfp_bits, struct zfp_bits);
	long double (*host)(long double, long double);
	unsigned int reads;
	int skip_zero_pair;
};

/* The functions of the library, under the names the build gives them. */
int zed___fpclassifyl(long double value);
int zed___signbitl(long double value);
long double zed_fabsl(long double x);
long double zed_copysignl(long double x, long double y);
long double zed_modfl(long double x, long double *integral);
long double zed_nanl(const char *tag);
long double zed_nextafterl(long double x, long double y);
long double zed_nexttowardl(long double x, long double y);
long double zed_fminl(long double x, long double y);
long double zed_fmaxl(long double x, long double y);
long double zed_fdiml(long double x, long double y);
int zed_ilogbl(long double x);
long double zed_logbl(long double x);
long double zed_frexpl(long double x, int *exponent);
long double zed_scalbnl(long double x, int n);
long double zed_ldexpl(long double x, int n);
long double zed_scalblnl(long double x, long n);
long double zed_truncl(long double x);
long double zed_floorl(long double x);
long double zed_ceill(long double x);
long double zed_roundl(long double x);
long double zed_rintl(long double x);
long double zed_nearbyintl(long double x);
long zed_lrintl(long double x);
long long zed_llrintl(long double x);
long zed_lroundl(long double x);
long long zed_llroundl(long double x);
long double zed_fmodl(long double x, long double y);
long double zed_remainderl(long double x, long double y);
long double zed_remquol(long double x, long double y, int *quotient);
long double zed_fmal(long double x, long double y, long double z);
long double zed_sqrtl(long double x);

static struct zfp_bits core_fabs(struct zfp_bits x);
static struct zfp_bits core_logb(struct zfp_bits x);
static struct zfp_bits core_rint(struct zfp_bits x);
static struct zfp_bits core_nearbyint(struct zfp_bits x);
static struct zfp_bits core_trunc(struct zfp_bits x);
static struct zfp_bits core_floor(struct zfp_bits x);
static struct zfp_bits core_ceil(struct zfp_bits x);
static struct zfp_bits core_round(struct zfp_bits x);
static struct zfp_bits core_sqrt(struct zfp_bits x);
static struct zfp_bits core_copysign(struct zfp_bits x, struct zfp_bits y);
static struct zfp_bits core_next(struct zfp_bits x, struct zfp_bits y);
static struct zfp_bits core_maximum(struct zfp_bits x, struct zfp_bits y);
static struct zfp_bits core_minimum(struct zfp_bits x, struct zfp_bits y);
static struct zfp_bits core_fmod(struct zfp_bits x, struct zfp_bits y);
static struct zfp_bits core_remainder(struct zfp_bits x, struct zfp_bits y);
static struct zfp_bits core_fdim(struct zfp_bits x, struct zfp_bits y);
static void add_operand(struct zfp_bits bits, int finite);
static void add_number(const char *text, unsigned int sign);
static void build_specials(void);
static struct operand random_operand(int kind);
static long double value_of(struct zfp_bits bits);
static struct zfp_bits bits_of(long double value);
static int is_nan_bits(struct zfp_bits bits);
static void begin_call(struct outcome *outcome);
static void end_call(struct outcome *outcome);
static void compare_outcomes(const char *name, const struct outcome *got, const struct outcome *want, unsigned int reads, const struct operand *x);
static void compare_host(const char *name, struct zfp_bits got, long double host, const struct operand *x);
static void check_unary_row(const struct unary_row *row, const struct operand *x);
static void check_binary_row(const struct binary_row *row, const struct operand *x, const struct operand *y);
static void check_integers(const struct operand *x);
static void check_classes(const struct operand *x);
static void check_exponents(const struct operand *x);
static void check_parts(const struct operand *x);
static void check_scale(const struct operand *x, long n);
static void check_scales(const struct operand *x);
static void check_quotient(const struct operand *x, const struct operand *y);
static void check_fused(const struct operand *x, const struct operand *y, const struct operand *z);
static void check_nan_tags(void);
static void check_unary_all(const struct operand *x);
static void check_binary_all(const struct operand *x, const struct operand *y);
static void check_direction(void);
static void check_padding(void);

/* The functions of one operand that return a long double. */
static const struct unary_row unary_rows[] = {
	{ "fabsl", zed_fabsl, core_fabs, fabsl, 0U },
	{ "logbl", zed_logbl, core_logb, logbl, 0U },
	{ "rintl", zed_rintl, core_rint, rintl, 1U },
	{ "nearbyintl", zed_nearbyintl, core_nearbyint, nearbyintl, 1U },
	{ "truncl", zed_truncl, core_trunc, truncl, 0U },
	{ "floorl", zed_floorl, core_floor, floorl, 0U },
	{ "ceill", zed_ceill, core_ceil, ceill, 0U },
	{ "roundl", zed_roundl, core_round, roundl, 0U },
	{ "sqrtl", zed_sqrtl, core_sqrt, sqrtl, 1U }
};

/* The functions of two operands that return a long double. */
static const struct binary_row binary_rows[] = {
	{ "copysignl", zed_copysignl, core_copysign, copysignl, 0U, 0 },
	{ "nextafterl", zed_nextafterl, core_next, nextafterl, 0U, 0 },
	{ "nexttowardl", zed_nexttowardl, core_next, nexttowardl, 0U, 0 },
	{ "fmaxl", zed_fmaxl, core_maximum, fmaxl, 0U, 1 },
	{ "fminl", zed_fminl, core_minimum, fminl, 0U, 1 },
	{ "fmodl", zed_fmodl, core_fmod, fmodl, 0U, 0 },
	{ "remainderl", zed_remainderl, core_remainder, remainderl, 0U, 0 },
	{ "fdiml", zed_fdiml, core_fdim, fdiml, 1U, 0 }
};

/* The special operands, built before any direction is changed. */
static struct operand specials[SPECIAL_MAXIMUM];
static unsigned int special_count;

/* The direction the core is called with, and that of the library's nearest. */
static int current_mode;
static int nearest_direction;

/*
 * Runs the checks in every direction the library defines, then the padding.
 */
int
main(void)
{
	static const int host_directions[ZFP_MODES] = { FE_TONEAREST, FE_TOWARDZERO, FE_DOWNWARD, FE_UPWARD };
	int library_directions[ZFP_MODES];
	int mode;
	int status;

	/* Prepares the oracle and the operands. */
	test_start("wrapper");
	nearest_direction = zed_direction;
	build_specials();

	/* The values of the directions, -1 for each one the library lacks. */
	library_directions[ZFP_ROUND_NEAREST] = nearest_direction;
	library_directions[ZFP_ROUND_TOWARDZERO] = zed_fe_towardzero;
	library_directions[ZFP_ROUND_DOWNWARD] = zed_fe_downward;
	library_directions[ZFP_ROUND_UPWARD] = zed_fe_upward;

	/* Each direction the library has, with the host set the same way. */
	for (mode = 0; mode < ZFP_MODES; mode++) {
		if (library_directions[mode] == -1) {
			printf("wrapper: the library has no direction %s\n", mode_name(mode));
			continue;
		}
		current_mode = mode;
		zed_direction = library_directions[mode];
		status = fesetround(host_directions[mode]);
		check(status == 0, "fesetround %s", mode_name(mode));
		check_direction();
	}

	/* Back to nearest for the checks of the padding. */
	current_mode = ZFP_ROUND_NEAREST;
	zed_direction = nearest_direction;
	status = fesetround(FE_TONEAREST);
	check(status == 0, "fesetround nearest");
	check_padding();

	/* The counts. */
	status = test_finish();
	return status;
}

/* The core call of fabsl. */
static struct zfp_bits
core_fabs(
	struct zfp_bits x)
{
	struct zfp_bits result;

	/* The sign bit is cleared. */
	result = __libm_ld_fabs(FORMAT, x);
	return result;
}

/* The core call of logbl. */
static struct zfp_bits
core_logb(
	struct zfp_bits x)
{
	struct zfp_bits result;

	/* The exponent as a value. */
	result = __libm_ld_logb(FORMAT, x);
	return result;
}

/* The core call of rintl. */
static struct zfp_bits
core_rint(
	struct zfp_bits x)
{
	struct zfp_bits result;

	/* The direction of the test, raising inexact. */
	result = __libm_ld_round_integral(FORMAT, current_mode, x, 1);
	return result;
}

/* The core call of nearbyintl. */
static struct zfp_bits
core_nearbyint(
	struct zfp_bits x)
{
	struct zfp_bits result;

	/* The direction of the test, without inexact. */
	result = __libm_ld_round_integral(FORMAT, current_mode, x, 0);
	return result;
}

/* The core call of truncl. */
static struct zfp_bits
core_trunc(
	struct zfp_bits x)
{
	struct zfp_bits result;

	/* Towards zero in every direction. */
	result = __libm_ld_round_integral(FORMAT, ZFP_ROUND_TOWARDZERO, x, 0);
	return result;
}

/* The core call of floorl. */
static struct zfp_bits
core_floor(
	struct zfp_bits x)
{
	struct zfp_bits result;

	/* Downwards in every direction. */
	result = __libm_ld_round_integral(FORMAT, ZFP_ROUND_DOWNWARD, x, 0);
	return result;
}

/* The core call of ceill. */
static struct zfp_bits
core_ceil(
	struct zfp_bits x)
{
	struct zfp_bits result;

	/* Upwards in every direction. */
	result = __libm_ld_round_integral(FORMAT, ZFP_ROUND_UPWARD, x, 0);
	return result;
}

/* The core call of roundl. */
static struct zfp_bits
core_round(
	struct zfp_bits x)
{
	struct zfp_bits result;

	/* Ties away from zero in every direction. */
	result = __libm_ld_round_integral(FORMAT, ZFP_ROUND_NEAREST_AWAY, x, 0);
	return result;
}

/* The core call of sqrtl. */
static struct zfp_bits
core_sqrt(
	struct zfp_bits x)
{
	struct zfp_bits result;

	/* The direction of the test. */
	result = __libm_ld_sqrt(FORMAT, current_mode, x);
	return result;
}

/* The core call of copysignl. */
static struct zfp_bits
core_copysign(
	struct zfp_bits x,
	struct zfp_bits y)
{
	struct zfp_bits result;

	/* The sign of y on x. */
	result = __libm_ld_copysign(FORMAT, x, y);
	return result;
}

/* The core call of nextafterl and nexttowardl. */
static struct zfp_bits
core_next(
	struct zfp_bits x,
	struct zfp_bits y)
{
	struct zfp_bits result;

	/* The neighbour of x towards y. */
	result = __libm_ld_next(FORMAT, x, y);
	return result;
}

/* The core call of fmaxl. */
static struct zfp_bits
core_maximum(
	struct zfp_bits x,
	struct zfp_bits y)
{
	struct zfp_bits result;

	/* The larger operand. */
	result = __libm_ld_maximum(FORMAT, x, y);
	return result;
}

/* The core call of fminl. */
static struct zfp_bits
core_minimum(
	struct zfp_bits x,
	struct zfp_bits y)
{
	struct zfp_bits result;

	/* The smaller operand. */
	result = __libm_ld_minimum(FORMAT, x, y);
	return result;
}

/* The core call of fmodl. */
static struct zfp_bits
core_fmod(
	struct zfp_bits x,
	struct zfp_bits y)
{
	struct zfp_bits result;

	/* The remainder of the truncated quotient. */
	result = __libm_ld_fmod(FORMAT, x, y);
	return result;
}

/* The core call of remainderl. */
static struct zfp_bits
core_remainder(
	struct zfp_bits x,
	struct zfp_bits y)
{
	struct zfp_bits result;
	int quotient;

	/* The remainder of the nearest quotient, which remainderl does not give. */
	result = __libm_ld_remquo(FORMAT, x, y, &quotient);
	return result;
}

/* The core call of fdiml. */
static struct zfp_bits
core_fdim(
	struct zfp_bits x,
	struct zfp_bits y)
{
	struct zfp_bits result;

	/* The positive difference in the direction of the test. */
	result = __libm_ld_fdim(FORMAT, current_mode, x, y);
	return result;
}

/* Adds one operand to the table. */
static void
add_operand(
	struct zfp_bits bits,
	int finite)
{
	/* A table that is too small is an error of the test. */
	if (special_count >= SPECIAL_MAXIMUM)
		abort();

	/* The new row. */
	specials[special_count].bits = bits;
	specials[special_count].finite = finite;
	special_count++;
}

/* Adds a number written as text, with a sign. */
static void
add_number(
	const char *text,
	unsigned int sign)
{
	struct oracle_value value;
	struct zfp_bits bits;

	/* The magnitude is exact in the format. */
	value = oracle_text(FORMAT, ZFP_ROUND_NEAREST, text);
	bits = value.bits;

	/* The sign bit of the x87 format. */
	if (sign != 0U)
		bits.high |= (uint64_t)1 << 15;

	/* A number is a finite canonical operand. */
	add_operand(bits, 1);
}

/*
 * Builds the special operands.
 *
 * Values referenced: Intel SDM volume 1, table 8-3 (the encodings of the
 * double extended format).
 */
static void
build_specials(void)
{
	unsigned int sign;

	/* The zeros, the ends of the range and the infinities, of both signs. */
	for (sign = 0U; sign < 2U; sign++) {
		add_operand(make_zero(FORMAT, sign), 1);
		add_operand(make_maximum(FORMAT, sign), 1);
		add_operand(make_smallest_normal(FORMAT, sign), 1);
		add_operand(make_smallest(FORMAT, sign), 1);
		add_operand(make_infinity(FORMAT, sign), 0);
	}

	/* The largest subnormal value. */
	add_operand(make_bits(0x0000U, 0x7fffffffffffffffULL), 1);

	/* A pseudo-denormal, unnormals, a pseudo-infinity and a pseudo-NaN. */
	add_operand(make_bits(0x0000U, 0x8000000000000001ULL), 0);
	add_operand(make_bits(0x3fffU, 0x4000000000000000ULL), 0);
	add_operand(make_bits(0x3fffU, 0x0000000000000000ULL), 0);
	add_operand(make_bits(0x7fffU, 0x0000000000000000ULL), 0);
	add_operand(make_bits(0x7fffU, 0x0000000000000001ULL), 0);

	/* Quiet and signaling NaNs with payloads. */
	add_operand(make_bits(0x7fffU, 0xc000000000000005ULL), 0);
	add_operand(make_bits(0xffffU, 0xc000000000000009ULL), 0);
	add_operand(make_bits(0x7fffU, 0x8000000000000005ULL), 0);

	/* Numbers around the integers and the ends of int64_t. */
	add_number("0.5", 0U);
	add_number("0.5", 1U);
	add_number("1", 0U);
	add_number("1.5", 0U);
	add_number("2.5", 0U);
	add_number("2.5", 1U);
	add_number("3", 0U);
	add_number("100.75", 1U);
	add_number("0x1.0000000000000001p62", 0U);
	add_number("0x1p63", 0U);
	add_number("0x1p63", 1U);
	add_number("0xffffffffffffffffp-1", 0U);
	add_number("1e4000", 0U);
}

/*
 * Returns a random operand: kind 0 over the whole range, kind 1 near the
 * small integers, where the rounding to integers has something to do.
 */
static struct operand
random_operand(
	int kind)
{
	struct operand operand;

	/* Every random value is finite and canonical. */
	operand.finite = 1;
	if (kind == 0)
		operand.bits = random_any(FORMAT);
	else
		operand.bits = random_value(FORMAT, -3, 70);

	/* Succeeded: the operand. */
	return operand;
}

/* The long double of an encoding. */
static long double
value_of(
	struct zfp_bits bits)
{
	long double value;

	/* The same storage, read as a number. */
	value = zfp_to_long_double(bits);
	return value;
}

/* The encoding of a long double. */
static struct zfp_bits
bits_of(
	long double value)
{
	struct zfp_bits bits;

	/* The same storage, read as bits. */
	bits = zfp_from_long_double(value);
	return bits;
}

/* Reports whether an encoding of the x87 format is a NaN with its leading bit. */
static int
is_nan_bits(
	struct zfp_bits bits)
{
	/* The exponent field of an infinity and a NaN, with a fraction. */
	if ((bits.high & 0x7fffU) != 0x7fffU)
		return 0;
	if ((bits.low & 0x7fffffffffffffffULL) == 0U)
		return 0;

	/* A NaN. */
	return 1;
}

/* Clears what a call may report before it. */
static void
begin_call(
	struct outcome *outcome)
{
	/* An empty outcome, the counters of the stub and errno at its mark. */
	memset(outcome, 0, sizeof(*outcome));
	zed_reset();
}

/* Keeps what a call has reported. */
static void
end_call(
	struct outcome *outcome)
{
	/* The exceptions, errno and the questions about the direction. */
	outcome->raised = zed_raised;
	outcome->error = zed_errno;
	outcome->reads = zed_direction_reads;
}

/* Checks a call of the public function against that of the core. */
static void
compare_outcomes(
	const char *name,
	const struct outcome *got,
	const struct outcome *want,
	unsigned int reads,
	const struct operand *x)
{
	int same;

	/* Every part of the outcome but the questions about the direction. */
	same = 1;
	if (got->first.high != want->first.high || got->first.low != want->first.low)
		same = 0;
	if (got->second.high != want->second.high || got->second.low != want->second.low)
		same = 0;
	if (got->number != want->number)
		same = 0;
	if (got->raised != want->raised || got->error != want->error)
		same = 0;
	check(same, "%s %s x=%04llx %016llx: got %04llx %016llx / %04llx %016llx n=%lld raised %x errno %d, core %04llx %016llx / %04llx %016llx n=%lld raised %x errno %d",
	    name, mode_name(current_mode), (unsigned long long)x->bits.high, (unsigned long long)x->bits.low,
	    (unsigned long long)got->first.high, (unsigned long long)got->first.low,
	    (unsigned long long)got->second.high, (unsigned long long)got->second.low, got->number, got->raised, got->error,
	    (unsigned long long)want->first.high, (unsigned long long)want->first.low,
	    (unsigned long long)want->second.high, (unsigned long long)want->second.low, want->number, want->raised, want->error);

	/* The public function asks as often as the table says, the core never. */
	check(got->reads == reads && want->reads == 0U, "%s %s: %u questions about the direction, want %u (core %u)",
	    name, mode_name(current_mode), got->reads, reads, want->reads);
}

/* Checks a result against the host's; two NaNs of any sign and payload agree. */
static void
compare_host(
	const char *name,
	struct zfp_bits got,
	long double host,
	const struct operand *x)
{
	struct zfp_bits want;
	int got_nan;
	int want_nan;

	/* Takes both apart. */
	want = bits_of(host);
	got_nan = is_nan_bits(got);
	want_nan = is_nan_bits(want);

	/* A NaN only has to be a NaN. */
	if (got_nan != 0 && want_nan != 0) {
		check(1, "%s: NaN", name);
		return;
	}

	/* Everything else is the same bits. */
	check(got.high == want.high && got.low == want.low, "%s %s host x=%04llx %016llx: got %04llx %016llx, host %04llx %016llx",
	    name, mode_name(current_mode), (unsigned long long)x->bits.high, (unsigned long long)x->bits.low,
	    (unsigned long long)got.high, (unsigned long long)got.low,
	    (unsigned long long)want.high, (unsigned long long)want.low);
}

/* Checks one function of one operand against its core and the host. */
static void
check_unary_row(
	const struct unary_row *row,
	const struct operand *x)
{
	struct outcome got;
	struct outcome want;
	long double argument;
	long double result;

	/* The public function. */
	argument = value_of(x->bits);
	begin_call(&got);
	result = row->wrapper(argument);
	end_call(&got);
	got.first = bits_of(result);

	/* The core call it stands for. */
	begin_call(&want);
	want.first = row->core(x->bits);
	end_call(&want);
	compare_outcomes(row->name, &got, &want, row->reads, x);

	/* The host, for a finite canonical operand. */
	if (x->finite != 0) {
		result = row->host(argument);
		compare_host(row->name, got.first, result, x);
	}
}

/* Checks one function of two operands against its core and the host. */
static void
check_binary_row(
	const struct binary_row *row,
	const struct operand *x,
	const struct operand *y)
{
	struct outcome got;
	struct outcome want;
	long double first;
	long double second;
	long double result;
	int zero_pair;

	/* The public function. */
	first = value_of(x->bits);
	second = value_of(y->bits);
	begin_call(&got);
	result = row->wrapper(first, second);
	end_call(&got);
	got.first = bits_of(result);

	/* The core call it stands for. */
	begin_call(&want);
	want.first = row->core(x->bits, y->bits);
	end_call(&want);
	compare_outcomes(row->name, &got, &want, row->reads, x);

	/* Only two finite canonical operands may be given to the host. */
	if (x->finite == 0 || y->finite == 0)
		return;

	/* The larger and the smaller of two zeros of opposite signs are the core's choice. */
	zero_pair = 0;
	if (first == 0.0L && second == 0.0L && x->bits.high != y->bits.high)
		zero_pair = 1;
	if (row->skip_zero_pair != 0 && zero_pair != 0)
		return;

	/* The host's answer. */
	result = row->host(first, second);
	compare_host(row->name, got.first, result, x);
}

/* Checks the four conversions to an integer. */
static void
check_integers(
	const struct operand *x)
{
	struct outcome got;
	struct outcome want;
	long double argument;
	long long host;
	int in_range;

	/* A value the host's conversions are defined for, well inside int64_t. */
	argument = value_of(x->bits);
	in_range = 0;
	if (x->finite != 0 && argument > -0x1p63L && argument < 0x1p63L - 2.0L)
		in_range = 1;

	/* lrintl raises inexact and asks for the direction. */
	begin_call(&got);
	got.number = zed_lrintl(argument);
	end_call(&got);
	begin_call(&want);
	want.number = __libm_ld_to_int64(FORMAT, current_mode, x->bits, 1);
	end_call(&want);
	compare_outcomes("lrintl", &got, &want, 1U, x);
	if (in_range != 0) {
		host = lrintl(argument);
		check(got.number == host, "lrintl %s host x=%04llx %016llx: %lld, host %lld", mode_name(current_mode),
		    (unsigned long long)x->bits.high, (unsigned long long)x->bits.low, got.number, host);
	}

	/* llrintl is the same function with the other type. */
	begin_call(&got);
	got.number = zed_llrintl(argument);
	end_call(&got);
	begin_call(&want);
	want.number = __libm_ld_to_int64(FORMAT, current_mode, x->bits, 1);
	end_call(&want);
	compare_outcomes("llrintl", &got, &want, 1U, x);
	if (in_range != 0) {
		host = llrintl(argument);
		check(got.number == host, "llrintl %s host: %lld, host %lld", mode_name(current_mode), got.number, host);
	}

	/* lroundl takes ties away from zero and raises no inexact. */
	begin_call(&got);
	got.number = zed_lroundl(argument);
	end_call(&got);
	begin_call(&want);
	want.number = __libm_ld_to_int64(FORMAT, ZFP_ROUND_NEAREST_AWAY, x->bits, 0);
	end_call(&want);
	compare_outcomes("lroundl", &got, &want, 0U, x);
	if (in_range != 0) {
		host = lroundl(argument);
		check(got.number == host, "lroundl %s host x=%04llx %016llx: %lld, host %lld", mode_name(current_mode),
		    (unsigned long long)x->bits.high, (unsigned long long)x->bits.low, got.number, host);
	}

	/* llroundl likewise. */
	begin_call(&got);
	got.number = zed_llroundl(argument);
	end_call(&got);
	begin_call(&want);
	want.number = __libm_ld_to_int64(FORMAT, ZFP_ROUND_NEAREST_AWAY, x->bits, 0);
	end_call(&want);
	compare_outcomes("llroundl", &got, &want, 0U, x);
	if (in_range != 0) {
		host = llroundl(argument);
		check(got.number == host, "llroundl %s host: %lld, host %lld", mode_name(current_mode), got.number, host);
	}
}

/* Checks __fpclassifyl and __signbitl. */
static void
check_classes(
	const struct operand *x)
{
	struct outcome got;
	struct outcome want;
	long double argument;
	int host_class;
	int expected;
	int negative;

	/* The class. */
	argument = value_of(x->bits);
	begin_call(&got);
	got.number = zed___fpclassifyl(argument);
	end_call(&got);
	begin_call(&want);
	want.number = __libm_ld_fpclassify(FORMAT, x->bits);
	end_call(&want);
	compare_outcomes("__fpclassifyl", &got, &want, 0U, x);
	if (x->finite != 0) {
		/* The host's class in the library's numbers. */
		host_class = fpclassify(argument);
		expected = zed_fp_normal;
		if (host_class == FP_ZERO)
			expected = zed_fp_zero;
		else if (host_class == FP_SUBNORMAL)
			expected = zed_fp_subnormal;

		/* A finite value is zero, subnormal or normal. */
		check(got.number == expected, "__fpclassifyl host x=%04llx %016llx: %lld, want %d",
		    (unsigned long long)x->bits.high, (unsigned long long)x->bits.low, got.number, expected);
	}

	/* The sign bit, as 0 or 1. */
	begin_call(&got);
	got.number = zed___signbitl(argument);
	end_call(&got);
	begin_call(&want);
	want.number = (long long)__libm_ld_signbit(FORMAT, x->bits);
	end_call(&want);
	compare_outcomes("__signbitl", &got, &want, 0U, x);
	negative = 0;
	if ((x->bits.high & 0x8000U) != 0U)
		negative = 1;

	/* The sign bit of the encoding, whatever its kind. */
	check(got.number == negative, "__signbitl x=%04llx: %lld", (unsigned long long)x->bits.high, got.number);
}

/* Checks ilogbl. */
static void
check_exponents(
	const struct operand *x)
{
	struct outcome got;
	struct outcome want;
	long double argument;
	int host;

	/* The exponent as an int. */
	argument = value_of(x->bits);
	begin_call(&got);
	got.number = zed_ilogbl(argument);
	end_call(&got);
	begin_call(&want);
	want.number = __libm_ld_ilogb(FORMAT, x->bits);
	end_call(&want);
	compare_outcomes("ilogbl", &got, &want, 0U, x);

	/* The host's values for 0 are not the library's. */
	if (x->finite != 0 && argument != 0.0L) {
		host = ilogbl(argument);
		check(got.number == host, "ilogbl host x=%04llx %016llx: %lld, host %d",
		    (unsigned long long)x->bits.high, (unsigned long long)x->bits.low, got.number, host);
	}
}

/* Checks frexpl and modfl, which also store a result. */
static void
check_parts(
	const struct operand *x)
{
	struct outcome got;
	struct outcome want;
	struct zfp_bits whole_bits;
	long double argument;
	long double result;
	long double whole;
	long double host_whole;
	int exponent;
	int host_exponent;

	/* frexpl, with a mark in the exponent to see that it is stored. */
	argument = value_of(x->bits);
	exponent = 12345;
	begin_call(&got);
	result = zed_frexpl(argument, &exponent);
	end_call(&got);
	got.first = bits_of(result);
	got.number = exponent;
	exponent = 54321;
	begin_call(&want);
	want.first = __libm_ld_frexp(FORMAT, x->bits, &exponent);
	end_call(&want);
	want.number = exponent;
	compare_outcomes("frexpl", &got, &want, 0U, x);
	if (x->finite != 0) {
		result = frexpl(argument, &host_exponent);
		compare_host("frexpl", got.first, result, x);
		check(got.number == host_exponent, "frexpl host exponent %lld, host %d", got.number, host_exponent);
	}

	/* modfl, whose integral part must be written over the padding byte. */
	memset(&whole, PADDING_BYTE, sizeof(whole));
	begin_call(&got);
	result = zed_modfl(argument, &whole);
	end_call(&got);
	got.first = bits_of(result);
	got.second = bits_of(whole);
	begin_call(&want);
	want.first = __libm_ld_modf(FORMAT, x->bits, &whole_bits);
	end_call(&want);
	want.second = whole_bits;
	compare_outcomes("modfl", &got, &want, 0U, x);
	if (x->finite != 0) {
		result = modfl(argument, &host_whole);
		compare_host("modfl fraction", got.first, result, x);
		compare_host("modfl integral", got.second, host_whole, x);
	}
}

/* Checks ldexpl, scalbnl and scalblnl with one power. */
static void
check_scale(
	const struct operand *x,
	long n)
{
	struct outcome got;
	struct outcome want;
	long double argument;
	long double result;
	int small;

	/* scalblnl takes the whole long. */
	argument = value_of(x->bits);
	begin_call(&got);
	result = zed_scalblnl(argument, n);
	end_call(&got);
	got.first = bits_of(result);
	begin_call(&want);
	want.first = __libm_ld_scale(FORMAT, current_mode, x->bits, n);
	end_call(&want);
	compare_outcomes("scalblnl", &got, &want, 1U, x);
	if (x->finite != 0) {
		result = scalblnl(argument, n);
		compare_host("scalblnl", got.first, result, x);
	}

	/* The two others take an int. */
	if (n < INT_MIN || n > INT_MAX)
		return;

	/* scalbnl with the power as an int. */
	small = (int)n;
	begin_call(&got);
	result = zed_scalbnl(argument, small);
	end_call(&got);
	got.first = bits_of(result);
	begin_call(&want);
	want.first = __libm_ld_scale(FORMAT, current_mode, x->bits, small);
	end_call(&want);
	compare_outcomes("scalbnl", &got, &want, 1U, x);
	if (x->finite != 0) {
		result = scalbnl(argument, small);
		compare_host("scalbnl", got.first, result, x);
	}

	/* ldexpl likewise. */
	begin_call(&got);
	result = zed_ldexpl(argument, small);
	end_call(&got);
	got.first = bits_of(result);
	begin_call(&want);
	want.first = __libm_ld_scale(FORMAT, current_mode, x->bits, small);
	end_call(&want);
	compare_outcomes("ldexpl", &got, &want, 1U, x);
	if (x->finite != 0) {
		result = ldexpl(argument, small);
		compare_host("ldexpl", got.first, result, x);
	}
}

/* Checks the powers around the ends of the format and of int and long. */
static void
check_scales(
	const struct operand *x)
{
	static const long powers[] = { 0L, 1L, -1L, 2L, -2L, 64L, -64L, 16383L, -16383L, 16384L, -16445L, -16446L, 100000L, -100000L, INT_MAX, INT_MIN, 0x100000000L, -0x100000000L, LONG_MAX, LONG_MIN };
	unsigned int index;

	/* Every power of the list. */
	for (index = 0U; index < sizeof(powers) / sizeof(powers[0]); index++)
		check_scale(x, powers[index]);
}

/* Checks remquol. */
static void
check_quotient(
	const struct operand *x,
	const struct operand *y)
{
	struct outcome got;
	struct outcome want;
	long double first;
	long double second;
	long double result;
	int quotient;
	int host_quotient;
	int host_low;
	int low;
	int same_sign;

	/* The remainder and the quotient, with a mark to see that it is stored. */
	first = value_of(x->bits);
	second = value_of(y->bits);
	quotient = 12345;
	begin_call(&got);
	result = zed_remquol(first, second, &quotient);
	end_call(&got);
	got.first = bits_of(result);
	got.number = quotient;
	quotient = 54321;
	begin_call(&want);
	want.first = __libm_ld_remquo(FORMAT, x->bits, y->bits, &quotient);
	end_call(&want);
	want.number = quotient;
	compare_outcomes("remquol", &got, &want, 0U, x);

	/* The host, when the division is defined. */
	if (x->finite == 0 || y->finite == 0 || second == 0.0L)
		return;

	/* The remainders are the same bits. */
	result = remquol(first, second, &host_quotient);
	compare_host("remquol", got.first, result, x);

	/* The host keeps at least the low three bits, and no sign for a zero. */
	low = (int)got.number & 7;
	host_low = host_quotient & 7;
	same_sign = 1;
	if (host_quotient > 0 && got.number < 0)
		same_sign = 0;
	if (host_quotient < 0 && got.number > 0)
		same_sign = 0;

	/* The low bits of the two quotients, and their signs. */
	check(low == host_low && same_sign, "remquol host quotient %lld, host %d", got.number, host_quotient);
}

/* Checks fmal. */
static void
check_fused(
	const struct operand *x,
	const struct operand *y,
	const struct operand *z)
{
	struct outcome got;
	struct outcome want;
	long double first;
	long double second;
	long double third;
	long double result;

	/* The product and the sum rounded once. */
	first = value_of(x->bits);
	second = value_of(y->bits);
	third = value_of(z->bits);
	begin_call(&got);
	result = zed_fmal(first, second, third);
	end_call(&got);
	got.first = bits_of(result);
	begin_call(&want);
	want.first = __libm_ld_fma(FORMAT, current_mode, x->bits, y->bits, z->bits);
	end_call(&want);
	compare_outcomes("fmal", &got, &want, 1U, x);
	if (x->finite != 0 && y->finite != 0 && z->finite != 0) {
		result = fmal(first, second, third);
		compare_host("fmal", got.first, result, x);
	}
}

/* Checks that nanl does not read its tag. */
static void
check_nan_tags(void)
{
	static const char *const tags[] = { "", "0x1234", "abc", NULL };
	struct outcome got;
	struct zfp_bits bits;
	struct zfp_bits want;
	long double result;
	unsigned int index;

	/* The default quiet NaN of the x87 format: the quiet bit and J only. */
	want = make_bits(0x7fffU, 0xc000000000000000ULL);
	for (index = 0U; index < sizeof(tags) / sizeof(tags[0]); index++) {
		begin_call(&got);
		result = zed_nanl(tags[index]);
		end_call(&got);
		bits = bits_of(result);
		check_bits(bits, want, "nanl tag %u", index);
		check(got.raised == 0U && got.error == -77 && got.reads == 0U, "nanl tag %u reports", index);
	}
}

/* Checks every function of one operand. */
static void
check_unary_all(
	const struct operand *x)
{
	unsigned int index;

	/* The table, then the functions with other shapes. */
	for (index = 0U; index < sizeof(unary_rows) / sizeof(unary_rows[0]); index++)
		check_unary_row(&unary_rows[index], x);
	check_integers(x);
	check_classes(x);
	check_exponents(x);
	check_parts(x);
}

/* Checks every function of two operands. */
static void
check_binary_all(
	const struct operand *x,
	const struct operand *y)
{
	unsigned int index;

	/* The table, then remquol. */
	for (index = 0U; index < sizeof(binary_rows) / sizeof(binary_rows[0]); index++)
		check_binary_row(&binary_rows[index], x, y);
	check_quotient(x, y);
}

/* Runs every group of checks in the current direction. */
static void
check_direction(void)
{
	struct operand x;
	struct operand y;
	struct operand z;
	unsigned int first;
	unsigned int second;
	unsigned int third;
	unsigned int round;

	/* nanl takes no operand. */
	check_nan_tags();

	/* The special operands alone and in pairs. */
	for (first = 0U; first < special_count; first++) {
		check_unary_all(&specials[first]);
		check_scales(&specials[first]);
		for (second = 0U; second < special_count; second++)
			check_binary_all(&specials[first], &specials[second]);
	}

	/* The special operands in triples, every third one in each place. */
	for (first = 0U; first < special_count; first += 2U) {
		for (second = 0U; second < special_count; second += 2U) {
			for (third = 0U; third < special_count; third += 3U)
				check_fused(&specials[first], &specials[second], &specials[third]);
		}
	}

	/* Random operands, half of them near the integers. */
	for (round = 0U; round < RANDOM_UNARY; round++) {
		x = random_operand((int)(round & 1U));
		check_unary_all(&x);
		check_scale(&x, (long)random_below(40000U) - 20000L);
	}

	/* Random pairs, some of them of the same operand. */
	for (round = 0U; round < RANDOM_BINARY; round++) {
		x = random_operand((int)(round & 1U));
		y = random_operand((int)((round >> 1) & 1U));
		if (round % 16U == 0U)
			y = x;
		check_binary_all(&x, &y);
	}

	/* Random triples. */
	for (round = 0U; round < RANDOM_TERNARY; round++) {
		x = random_operand((int)(round & 1U));
		y = random_operand((int)((round >> 1) & 1U));
		z = random_operand((int)((round >> 2) & 1U));
		check_fused(&x, &y, &z);
	}
}

/*
 * Checks that the six bytes of padding of an argument do not change a result.
 *
 * The long doubles are stored in objects filled with a byte first, and passed
 * from those objects.
 */
static void
check_padding(void)
{
	static long double padded[3];
	struct outcome got;
	struct outcome want;
	struct operand x;
	struct operand y;
	struct operand z;
	long double result;
	unsigned int round;
	int exponent;
	int quotient;

	/* The same operands clean and with the padding filled. */
	for (round = 0U; round < 2000U; round++) {
		x = random_operand((int)(round & 1U));
		y = random_operand((int)((round >> 1) & 1U));
		z = random_operand((int)((round >> 2) & 1U));
		memset(padded, PADDING_BYTE, sizeof(padded));
		memcpy(&padded[0], &x.bits.low, 8U);
		memcpy((unsigned char *)&padded[0] + 8, &x.bits.high, 2U);
		memcpy(&padded[1], &y.bits.low, 8U);
		memcpy((unsigned char *)&padded[1] + 8, &y.bits.high, 2U);
		memcpy(&padded[2], &z.bits.low, 8U);
		memcpy((unsigned char *)&padded[2] + 8, &z.bits.high, 2U);

		/* One function of each number of operands, and those that store a result. */
		begin_call(&got);
		result = zed_fmal(padded[0], padded[1], padded[2]);
		end_call(&got);
		got.first = bits_of(result);
		begin_call(&want);
		want.first = __libm_ld_fma(FORMAT, current_mode, x.bits, y.bits, z.bits);
		end_call(&want);
		compare_outcomes("fmal padded", &got, &want, 1U, &x);
		begin_call(&got);
		result = zed_fmodl(padded[0], padded[1]);
		end_call(&got);
		got.first = bits_of(result);
		begin_call(&want);
		want.first = __libm_ld_fmod(FORMAT, x.bits, y.bits);
		end_call(&want);
		compare_outcomes("fmodl padded", &got, &want, 0U, &x);
		begin_call(&got);
		result = zed_remquol(padded[0], padded[1], &quotient);
		end_call(&got);
		got.first = bits_of(result);
		got.number = quotient;
		begin_call(&want);
		want.first = __libm_ld_remquo(FORMAT, x.bits, y.bits, &quotient);
		end_call(&want);
		want.number = quotient;
		compare_outcomes("remquol padded", &got, &want, 0U, &x);
		begin_call(&got);
		result = zed_frexpl(padded[0], &exponent);
		end_call(&got);
		got.first = bits_of(result);
		got.number = exponent;
		begin_call(&want);
		want.first = __libm_ld_frexp(FORMAT, x.bits, &exponent);
		end_call(&want);
		want.number = exponent;
		compare_outcomes("frexpl padded", &got, &want, 0U, &x);
		begin_call(&got);
		result = zed_fabsl(padded[0]);
		end_call(&got);
		got.first = bits_of(result);
		begin_call(&want);
		want.first = __libm_ld_fabs(FORMAT, x.bits);
		end_call(&want);
		compare_outcomes("fabsl padded", &got, &want, 0U, &x);
		begin_call(&got);
		got.number = zed_llroundl(padded[0]);
		end_call(&got);
		begin_call(&want);
		want.number = __libm_ld_to_int64(FORMAT, ZFP_ROUND_NEAREST_AWAY, x.bits, 0);
		end_call(&want);
		compare_outcomes("llroundl padded", &got, &want, 0U, &x);
	}
}
