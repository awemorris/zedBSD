/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fused multiply-add, the square root and the positive difference of long
 * double encodings, each computed exactly in integers and rounded once.
 *
 * A sum is formed from two terms that are both exact: a significand, or the
 * whole product of two significands.  The two are aligned in six limbs, and
 * what falls below them only survives as a sticky rest, so the one rounding of
 * the result sees everything it needs.
 */

#include <float.h>
#include <stdint.h>

#include "src/libc/math/long-double-core.h"

/* Where long double is double, the functions that use this file are not built. */
#if LDBL_MANT_DIG != 53

/*
 * The limbs of a sum, and the bit the leading bit of the heavier term is moved
 * to: the bit above it takes the carry of an addition.
 */
#define LD_SUM_LIMBS 6U
#define LD_SUM_BITS (64U * LD_SUM_LIMBS)
#define LD_SUM_TOP_BIT (LD_SUM_BITS - 2U)

/*
 * One exact term of a sum: the integer limb times 2^scale, with a sign.
 *
 * The integer is not 0 and has at most 2 * P bits (226), which is the product
 * of two significands of binary128.  An instance lives for one call.
 */
struct ld_term {
	uint64_t limb[LD_SUM_LIMBS];
	int64_t scale;
	unsigned int sign;
};

static void ld_value_term(const struct zfp_format *format, const struct zfp_unpacked *value, unsigned int sign, struct ld_term *term);
static void ld_product_term(const struct zfp_format *format, const struct zfp_unpacked *x, const struct zfp_unpacked *y, struct ld_term *term);
static struct zfp_bits ld_round_term(const struct zfp_format *format, int mode, const struct ld_term *term);
static struct zfp_bits ld_zero_sum(const struct zfp_format *format, int mode, unsigned int first_sign, unsigned int second_sign);
static struct zfp_bits ld_add_exact(const struct zfp_format *format, int mode, const struct ld_term *first, const struct ld_term *second);
static int ld_magnitude_rank(enum zfp_kind kind);
static int ld_magnitude_compare(const struct zfp_unpacked *x, const struct zfp_unpacked *y);
static int ld_is_greater(const struct zfp_unpacked *x, const struct zfp_unpacked *y);

/*
 * Returns x * y + z rounded once.
 */
struct zfp_bits
__libm_ld_fma(
	const struct zfp_format *format,
	int mode,
	struct zfp_bits x,
	struct zfp_bits y,
	struct zfp_bits z)
{
	struct zfp_bits operands[3];
	struct zfp_unpacked left;
	struct zfp_unpacked right;
	struct zfp_unpacked addend;
	struct ld_term product;
	struct ld_term term;
	struct zfp_bits result;
	unsigned int sign;
	int handled;

	/* A NaN operand decides the result, whatever the others are. */
	operands[0] = x;
	operands[1] = y;
	operands[2] = z;
	handled = __libm_ld_propagate(format, operands, 3U, &result);
	if (handled != 0)
		return result;

	/* Takes the three operands apart; the product has the signs of its factors. */
	zfp_unpack(format, x, &left);
	zfp_unpack(format, y, &right);
	zfp_unpack(format, z, &addend);
	sign = left.sign ^ right.sign;

	/* An infinite factor gives an infinite product, or no number at all. */
	if (left.kind == ZFP_KIND_INFINITE || right.kind == ZFP_KIND_INFINITE) {
		/* Infinity times zero has no value. */
		if (left.kind == ZFP_KIND_ZERO || right.kind == ZFP_KIND_ZERO) {
			result = __libm_ld_invalid(format);
			return result;
		}

		/* Neither have two infinities of opposite signs added. */
		if (addend.kind == ZFP_KIND_INFINITE && addend.sign != sign) {
			result = __libm_ld_invalid(format);
			return result;
		}

		/* Succeeded: the infinite product. */
		result = zfp_infinity(format, sign);
		return result;
	}

	/* An infinite addend outweighs every finite product. */
	if (addend.kind == ZFP_KIND_INFINITE)
		return z;

	/* A zero factor makes the product an exact zero of the product's sign. */
	if (left.kind == ZFP_KIND_ZERO || right.kind == ZFP_KIND_ZERO) {
		/* Two zeros are added by the sign rule of an exact zero sum. */
		if (addend.kind == ZFP_KIND_ZERO) {
			result = ld_zero_sum(format, mode, sign, addend.sign);
			return result;
		}

		/* The addend is the sum, encoded anew so that it is canonical. */
		ld_value_term(format, &addend, addend.sign, &term);
		result = ld_round_term(format, mode, &term);
		return result;
	}

	/* Forms the exact product of the two significands. */
	ld_product_term(format, &left, &right, &product);

	/* A zero addend adds nothing, and a product that rounds to 0 keeps its sign. */
	if (addend.kind == ZFP_KIND_ZERO) {
		result = ld_round_term(format, mode, &product);
		return result;
	}

	/* Adds the addend to the product and rounds the sum once. */
	ld_value_term(format, &addend, addend.sign, &term);
	result = ld_add_exact(format, mode, &product, &term);

	/* Succeeded: the fused multiply-add. */
	return result;
}

/*
 * Returns the square root of a value, correctly rounded.
 */
struct zfp_bits
__libm_ld_sqrt(
	const struct zfp_format *format,
	int mode,
	struct zfp_bits x)
{
	struct zfp_unpacked value;
	uint64_t radicand[ZFP_WIDE_LIMBS];
	uint64_t remainder[ZFP_WIDE_LIMBS];
	uint64_t trial[ZFP_WIDE_LIMBS];
	uint64_t one[ZFP_WIDE_LIMBS];
	struct zfp_wide root;
	struct zfp_bits result;
	unsigned int shift;
	unsigned int step;
	unsigned int position;
	unsigned int length;
	int scale;
	int handled;
	int order;
	int sticky;

	/* A NaN operand is the result. */
	handled = __libm_ld_propagate(format, &x, 1U, &result);
	if (handled != 0)
		return result;

	/* A zero is its own root, -0 included. */
	zfp_unpack(format, x, &value);
	if (value.kind == ZFP_KIND_ZERO)
		return x;

	/* No other negative value has a root. */
	if (value.sign != 0U) {
		result = __libm_ld_invalid(format);
		return result;
	}

	/* Infinity is its own root. */
	if (value.kind == ZFP_KIND_INFINITE)
		return x;

	/*
	 * Moves the significand up far enough for a root of P + 2 bits, and by
	 * one bit less when that is what makes the exponent left over even.
	 */
	shift = format->precision + 4U;
	scale = value.exponent - (int)(format->precision - 1U) - (int)shift;
	if (scale % 2 != 0) {
		shift--;
		scale++;
	}

	/* The integer whose root is taken. */
	zfp_limbs_clear(radicand, ZFP_WIDE_LIMBS);
	radicand[0] = value.significand[0];
	radicand[1] = value.significand[1];
	zfp_limbs_shift_left(radicand, ZFP_WIDE_LIMBS, shift);

	/* Finds the root one bit at a time, the highest first, from two bits of the radicand each. */
	zfp_limbs_clear(remainder, ZFP_WIDE_LIMBS);
	zfp_limbs_clear(root.limb, ZFP_WIDE_LIMBS);
	zfp_limbs_clear(one, ZFP_WIDE_LIMBS);
	one[0] = 1U;
	for (step = format->precision + 2U; step != 0U; step--) {
		/* Brings the next two bits down; an even position never splits a limb. */
		position = 2U * (step - 1U);
		zfp_limbs_shift_left(remainder, ZFP_WIDE_LIMBS, 2U);
		remainder[0] |= (radicand[position / 64U] >> (position % 64U)) & 3U;

		/* What the remainder must hold for the next bit of the root to be 1. */
		zfp_limbs_clear(trial, ZFP_WIDE_LIMBS);
		(void)zfp_limbs_add(trial, root.limb, ZFP_WIDE_LIMBS);
		zfp_limbs_shift_left(trial, ZFP_WIDE_LIMBS, 2U);
		(void)zfp_limbs_add(trial, one, ZFP_WIDE_LIMBS);

		/* Makes room for that bit and sets it when the remainder holds enough. */
		zfp_limbs_shift_left(root.limb, ZFP_WIDE_LIMBS, 1U);
		order = zfp_limbs_compare(remainder, trial, ZFP_WIDE_LIMBS);
		if (order >= 0) {
			(void)zfp_limbs_subtract(remainder, trial, ZFP_WIDE_LIMBS);
			root.limb[0] |= 1U;
		}
	}

	/* A remainder means that the root goes on below its last bit. */
	sticky = 0;
	length = zfp_limbs_bit_length(remainder, ZFP_WIDE_LIMBS);
	if (length != 0U)
		sticky = 1;

	/* Rounds the root once; the exponent left over was even, so halving it is exact. */
	result = __libm_ld_finish(format, mode, 0U, (int64_t)(scale / 2), &root, sticky);

	/* Succeeded: the square root. */
	return result;
}

/*
 * Returns the positive difference of two values, rounded once.
 */
struct zfp_bits
__libm_ld_fdim(
	const struct zfp_format *format,
	int mode,
	struct zfp_bits x,
	struct zfp_bits y)
{
	struct zfp_bits operands[2];
	struct zfp_unpacked left;
	struct zfp_unpacked right;
	struct ld_term minuend;
	struct ld_term subtrahend;
	struct zfp_bits result;
	int handled;
	int greater;

	/* A NaN operand decides the result. */
	operands[0] = x;
	operands[1] = y;
	handled = __libm_ld_propagate(format, operands, 2U, &result);
	if (handled != 0)
		return result;

	/* There is a difference only when x is the larger one. */
	zfp_unpack(format, x, &left);
	zfp_unpack(format, y, &right);
	greater = ld_is_greater(&left, &right);
	if (greater == 0) {
		result = zfp_zero(format, 0U);
		return result;
	}

	/* An infinity above the other value leaves an infinite difference. */
	if (left.kind == ZFP_KIND_INFINITE || right.kind == ZFP_KIND_INFINITE) {
		result = zfp_infinity(format, 0U);
		return result;
	}

	/* With x = 0 the difference is -y. */
	if (left.kind == ZFP_KIND_ZERO) {
		ld_value_term(format, &right, right.sign ^ 1U, &subtrahend);
		result = ld_round_term(format, mode, &subtrahend);
		return result;
	}

	/* With y = 0 it is x. */
	ld_value_term(format, &left, left.sign, &minuend);
	if (right.kind == ZFP_KIND_ZERO) {
		result = ld_round_term(format, mode, &minuend);
		return result;
	}

	/* Adds -y to x and rounds the sum once. */
	ld_value_term(format, &right, right.sign ^ 1U, &subtrahend);
	result = ld_add_exact(format, mode, &minuend, &subtrahend);

	/* Succeeded: the positive difference. */
	return result;
}

/* Makes the term of one finite value that is not 0, with the given sign. */
static void
ld_value_term(
	const struct zfp_format *format,
	const struct zfp_unpacked *value,
	unsigned int sign,
	struct ld_term *term)
{
	/* The significand is an integer whose last bit weighs P - 1 below its first. */
	zfp_limbs_clear(term->limb, LD_SUM_LIMBS);
	term->limb[0] = value->significand[0];
	term->limb[1] = value->significand[1];
	term->scale = (int64_t)value->exponent - (int64_t)(format->precision - 1U);
	term->sign = sign;
}

/* Makes the term of the exact product of two finite values that are not 0. */
static void
ld_product_term(
	const struct zfp_format *format,
	const struct zfp_unpacked *x,
	const struct zfp_unpacked *y,
	struct ld_term *term)
{
	int64_t x_scale;
	int64_t y_scale;

	/* Two significands of two limbs give a product of at most four. */
	zfp_limbs_clear(term->limb, LD_SUM_LIMBS);
	zfp_limbs_multiply(term->limb, x->significand, y->significand, ZFP_SIGNIFICAND_LIMBS);

	/* The weights of the last bits of the two multiply. */
	x_scale = (int64_t)x->exponent - (int64_t)(format->precision - 1U);
	y_scale = (int64_t)y->exponent - (int64_t)(format->precision - 1U);
	term->scale = x_scale + y_scale;
	term->sign = x->sign ^ y->sign;
}

/* Rounds one exact term, which is the whole result, into the format. */
static struct zfp_bits
ld_round_term(
	const struct zfp_format *format,
	int mode,
	const struct ld_term *term)
{
	struct zfp_wide wide;
	struct zfp_bits result;
	unsigned int index;

	/* A term has at most 226 bits, so the four low limbs hold all of it. */
	for (index = 0U; index < ZFP_WIDE_LIMBS; index++)
		wide.limb[index] = term->limb[index];

	/* Succeeded: the rounded term. */
	result = __libm_ld_finish(format, mode, term->sign, term->scale, &wide, 0);
	return result;
}

/*
 * Gives the zero of a sum that is exactly 0: the sign of the two terms when
 * they agree, and otherwise -0 only in the direction DOWNWARD.
 */
static struct zfp_bits
ld_zero_sum(
	const struct zfp_format *format,
	int mode,
	unsigned int first_sign,
	unsigned int second_sign)
{
	struct zfp_bits result;
	unsigned int sign;

	/* IEEE 754-2019 6.3. */
	sign = 0U;
	if (first_sign == second_sign) {
		sign = first_sign;
	} else if (mode == ZFP_ROUND_DOWNWARD) {
		sign = 1U;
	}

	/* Succeeded: the zero. */
	result = zfp_zero(format, sign);
	return result;
}

/*
 * Adds two exact terms and rounds the sum once.
 */
static struct zfp_bits
ld_add_exact(
	const struct zfp_format *format,
	int mode,
	const struct ld_term *first,
	const struct ld_term *second)
{
	const struct ld_term *heavier;
	const struct ld_term *lighter;
	uint64_t sum[LD_SUM_LIMBS];
	uint64_t other[LD_SUM_LIMBS];
	uint64_t one[LD_SUM_LIMBS];
	struct zfp_wide wide;
	struct zfp_bits result;
	unsigned int first_length;
	unsigned int second_length;
	unsigned int heavier_length;
	unsigned int length;
	unsigned int raise;
	unsigned int excess;
	unsigned int sign;
	unsigned int index;
	int64_t first_top;
	int64_t second_top;
	int64_t scale;
	int64_t distance;
	int sticky;
	int lost;
	int order;

	/* The heavier term is the one whose leading bit weighs more. */
	first_length = zfp_limbs_bit_length(first->limb, LD_SUM_LIMBS);
	second_length = zfp_limbs_bit_length(second->limb, LD_SUM_LIMBS);
	first_top = first->scale + (int64_t)first_length;
	second_top = second->scale + (int64_t)second_length;
	if (first_top >= second_top) {
		heavier = first;
		lighter = second;
		heavier_length = first_length;
	} else {
		heavier = second;
		lighter = first;
		heavier_length = second_length;
	}

	/* Copies the two, as they are moved. */
	for (index = 0U; index < LD_SUM_LIMBS; index++) {
		sum[index] = heavier->limb[index];
		other[index] = lighter->limb[index];
	}

	/* Moves the heavier one to the top, which leaves the most room below it. */
	raise = LD_SUM_TOP_BIT + 1U - heavier_length;
	zfp_limbs_shift_left(sum, LD_SUM_LIMBS, raise);
	scale = heavier->scale - (int64_t)raise;

	/* Aligns the lighter one; what falls off the bottom is kept as the sticky rest. */
	sticky = 0;
	distance = scale - lighter->scale;
	if (distance > 0) {
		/* Past the width nothing more can fall off. */
		if (distance > (int64_t)LD_SUM_BITS)
			distance = (int64_t)LD_SUM_BITS;
		sticky = zfp_limbs_shift_right(other, LD_SUM_LIMBS, (unsigned int)distance);
	} else {
		zfp_limbs_shift_left(other, LD_SUM_LIMBS, (unsigned int)-distance);
	}

	/* Adds two terms of one sign, and takes the smaller magnitude from the larger otherwise. */
	sign = heavier->sign;
	order = zfp_limbs_compare(sum, other, LD_SUM_LIMBS);
	if (heavier->sign == lighter->sign) {
		(void)zfp_limbs_add(sum, other, LD_SUM_LIMBS);
	} else if (order >= 0) {
		(void)zfp_limbs_subtract(sum, other, LD_SUM_LIMBS);

		/*
		 * A sticky rest belongs to what is taken away, so one unit more
		 * goes and the rest that is left over is above 0 again.
		 */
		if (sticky != 0) {
			zfp_limbs_clear(one, LD_SUM_LIMBS);
			one[0] = 1U;
			(void)zfp_limbs_subtract(sum, one, LD_SUM_LIMBS);
		}
	} else {
		/*
		 * The lighter term has the larger magnitude.  Nothing of it has
		 * fallen off, as a term that loses bits is far below the other.
		 */
		(void)zfp_limbs_subtract(other, sum, LD_SUM_LIMBS);
		for (index = 0U; index < LD_SUM_LIMBS; index++)
			sum[index] = other[index];
		sign = lighter->sign;
	}

	/* Terms that cancel exactly leave a zero, whose sign has its own rule. */
	length = zfp_limbs_bit_length(sum, LD_SUM_LIMBS);
	if (length == 0U && sticky == 0) {
		result = ld_zero_sum(format, mode, first->sign, second->sign);
		return result;
	}

	/* Cuts the sum to the four limbs of the rounding; what is cut stays as the sticky rest. */
	if (length > 64U * ZFP_WIDE_LIMBS) {
		excess = length - 64U * ZFP_WIDE_LIMBS;
		lost = zfp_limbs_shift_right(sum, LD_SUM_LIMBS, excess);
		if (lost != 0)
			sticky = 1;
		scale += (int64_t)excess;
	}

	/* Rounds the sum once. */
	for (index = 0U; index < ZFP_WIDE_LIMBS; index++)
		wide.limb[index] = sum[index];
	result = __libm_ld_finish(format, mode, sign, scale, &wide, sticky);

	/* Succeeded: the rounded sum. */
	return result;
}

/* Orders the classes of magnitudes: zero, then finite, then infinite. */
static int
ld_magnitude_rank(
	enum zfp_kind kind)
{
	/* The two ends; a NaN has been handled before. */
	if (kind == ZFP_KIND_ZERO)
		return 0;
	if (kind == ZFP_KIND_INFINITE)
		return 2;

	/* A normal or a subnormal value. */
	return 1;
}

/* Compares two magnitudes that are not NaN: -1, 0 or 1. */
static int
ld_magnitude_compare(
	const struct zfp_unpacked *x,
	const struct zfp_unpacked *y)
{
	int x_rank;
	int y_rank;
	int order;

	/* Different classes decide at once. */
	x_rank = ld_magnitude_rank(x->kind);
	y_rank = ld_magnitude_rank(y->kind);
	if (x_rank < y_rank)
		return -1;
	if (x_rank > y_rank)
		return 1;

	/* Two zeros and two infinities are equal. */
	if (x_rank != 1)
		return 0;

	/* Finite values have one shape, so the exponent decides first. */
	if (x->exponent < y->exponent)
		return -1;
	if (x->exponent > y->exponent)
		return 1;

	/* Then the significand. */
	order = zfp_limbs_compare(x->significand, y->significand, ZFP_SIGNIFICAND_LIMBS);
	return order;
}

/* Reports whether x > y for two values that are not NaN. */
static int
ld_is_greater(
	const struct zfp_unpacked *x,
	const struct zfp_unpacked *y)
{
	int order;

	/* The two zeros are equal, whatever their signs. */
	if (x->kind == ZFP_KIND_ZERO && y->kind == ZFP_KIND_ZERO)
		return 0;

	/* With different signs the positive one is the larger. */
	if (x->sign != y->sign) {
		if (x->sign == 0U)
			return 1;

		/* x is the negative one. */
		return 0;
	}

	/* With one sign the magnitudes decide, the other way round below 0. */
	order = ld_magnitude_compare(x, y);
	if (x->sign != 0U)
		order = -order;
	if (order > 0)
		return 1;

	/* Equal or smaller. */
	return 0;
}

#endif
