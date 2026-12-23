/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Rounding and packing of the binary floating-point formats.
 *
 * Everything is integer arithmetic on 64-bit limbs, without a 128-bit type of
 * the compiler.  Exceptions are raised only by zfp_round_pack, through
 * feraiseexcept, so the code reaches the environment in the same way whether
 * the environment is kept in software or in the processor.
 */

#include <fenv.h>
#include <stdint.h>

#include "src/libc/fpformat.h"

/*
 * binary32: 24 bits of precision, 8 exponent bits, exponents -126 to 127.
 *
 * Values referenced: IEEE 754-2019 table 3.5.
 */
const struct zfp_format zfp_binary32 = { 24U, 8U, -126, 127, 0 };

/*
 * binary64: 53 bits of precision, 11 exponent bits, exponents -1022 to 1023.
 *
 * Values referenced: IEEE 754-2019 table 3.5.
 */
const struct zfp_format zfp_binary64 = { 53U, 11U, -1022, 1023, 0 };

/*
 * The x87 double extended format: 64 bits of precision with the leading bit
 * stored, 15 exponent bits, exponents -16382 to 16383.
 *
 * Values referenced: Intel SDM volume 1, 4.2.2, table 4-3.
 */
const struct zfp_format zfp_x87_extended = { 64U, 15U, -16382, 16383, 1 };

/*
 * binary128: 113 bits of precision, 15 exponent bits, exponents -16382 to
 * 16383.
 *
 * Values referenced: IEEE 754-2019 table 3.5.
 */
const struct zfp_format zfp_binary128 = { 113U, 15U, -16382, 16383, 0 };

static enum zfp_kind zfp_explicit_kind(uint64_t field, uint64_t field_mask, unsigned int leading, int fraction_zero);
static enum zfp_kind zfp_implicit_kind(uint64_t field, uint64_t field_mask, int fraction_zero);
static struct zfp_bits zfp_encode(const struct zfp_format *format, unsigned int sign, unsigned int field, const uint64_t *significand);
static unsigned int zfp_field_mask(const struct zfp_format *format);

/*
 * Decides whether a rounding adds one to the magnitude it keeps.
 */
int
zfp_round_increment(
	int mode,
	unsigned int sign,
	int rest,
	int last_odd)
{
	/* Every direction has its own rule; an unknown one is taken as nearest. */
	switch (mode) {
	case ZFP_ROUND_TOWARDZERO:
		/* The rest is always dropped. */
		return 0;
	case ZFP_ROUND_DOWNWARD:
		/* An inexact negative value moves away from zero. */
		if (rest != ZFP_REST_ZERO && sign != 0U)
			return 1;

		/* Every other value is cut. */
		return 0;
	case ZFP_ROUND_UPWARD:
		/* An inexact positive value moves away from zero. */
		if (rest != ZFP_REST_ZERO && sign == 0U)
			return 1;

		/* Every other value is cut. */
		return 0;
	case ZFP_ROUND_NEAREST_AWAY:
		/* A tie goes away from zero, whatever the last digit is. */
		if (rest == ZFP_REST_HALF)
			return 1;
		if (rest == ZFP_REST_ABOVE_HALF)
			return 1;

		/* Below one half is cut. */
		return 0;
	default:
		break;
	}

	/* Nearest: above one half is always nearer to the next value. */
	if (rest == ZFP_REST_ABOVE_HALF)
		return 1;

	/* A tie goes to the neighbor whose last digit is even. */
	if (rest == ZFP_REST_HALF && last_odd != 0)
		return 1;

	/* Everything else is cut. */
	return 0;
}

/*
 * Reads the rounding direction of the environment as a ZFP_ROUND_ value.
 */
int
zfp_current_round(void)
{
	int direction;
	int mode;

	/* Asks the environment once for its direction. */
	direction = fegetround();

	/*
	 * Translates the directions that <fenv.h> defines on this target; any
	 * other value stays nearest.
	 */
	mode = ZFP_ROUND_NEAREST;
	switch (direction) {
	case FE_TONEAREST:
		mode = ZFP_ROUND_NEAREST;
		break;
#ifdef FE_TOWARDZERO
	case FE_TOWARDZERO:
		mode = ZFP_ROUND_TOWARDZERO;
		break;
#endif
#ifdef FE_DOWNWARD
	case FE_DOWNWARD:
		mode = ZFP_ROUND_DOWNWARD;
		break;
#endif
#ifdef FE_UPWARD
	case FE_UPWARD:
		mode = ZFP_ROUND_UPWARD;
		break;
#endif
	default:
		break;
	}

	/* Succeeded: the direction as a ZFP_ROUND_ value. */
	return mode;
}

/*
 * Takes an encoding apart into kind, sign, exponent and significand.
 */
void
zfp_unpack(
	const struct zfp_format *format,
	struct zfp_bits bits,
	struct zfp_unpacked *unpacked)
{
	uint64_t word[ZFP_SIGNIFICAND_LIMBS];
	uint64_t fraction[ZFP_SIGNIFICAND_LIMBS];
	uint64_t field_mask;
	uint64_t field;
	uint64_t quiet_word;
	unsigned int position;
	unsigned int quiet_bit;
	unsigned int sign;
	unsigned int leading;
	unsigned int length;
	unsigned int distance;
	enum zfp_kind kind;
	int fraction_zero;

	/* The leading bit of the significand is bit P - 1. */
	position = format->precision - 1U;
	field_mask = zfp_field_mask(format);

	/* Reads the sign, the exponent field and a stored leading bit. */
	leading = 0U;
	if (format->explicit_integer_bit) {
		sign = (unsigned int)(bits.high >> 15) & 1U;
		field = bits.high & field_mask;
		leading = (unsigned int)(bits.low >> 63);
	} else {
		word[0] = bits.low;
		word[1] = bits.high;

		/* Moves the field to the bottom, with the sign right above it. */
		(void)zfp_limbs_shift_right(word, ZFP_SIGNIFICAND_LIMBS, position);
		field = word[0] & field_mask;
		sign = (unsigned int)(word[0] >> format->exponent_bits) & 1U;
	}

	/* The fraction is the P - 1 bits below the leading bit. */
	fraction[0] = bits.low;
	fraction[1] = bits.high;
	if (position >= 64U) {
		fraction[1] &= ((uint64_t)1 << (position - 64U)) - 1U;
	} else {
		fraction[0] &= ((uint64_t)1 << position) - 1U;
		fraction[1] = 0U;
	}

	/* A fraction of 0 separates an infinity from a NaN, and a zero from a subnormal. */
	fraction_zero = 0;
	if (fraction[0] == 0U && fraction[1] == 0U)
		fraction_zero = 1;

	/* Names the kind by the rules of the format. */
	if (format->explicit_integer_bit)
		kind = zfp_explicit_kind(field, field_mask, leading, fraction_zero);
	else
		kind = zfp_implicit_kind(field, field_mask, fraction_zero);

	/* Every kind reports its sign; only a number has an exponent and a significand. */
	unpacked->kind = kind;
	unpacked->sign = sign;
	unpacked->quiet = 0;
	unpacked->exponent = 0;
	unpacked->significand[0] = 0U;
	unpacked->significand[1] = 0U;

	/* The top bit of the fraction tells a quiet NaN from a signaling one. */
	if (kind == ZFP_KIND_NAN) {
		quiet_bit = position - 1U;
		quiet_word = fraction[quiet_bit / 64U];
		unpacked->quiet = (int)((quiet_word >> (quiet_bit % 64U)) & 1U);
		return;
	}

	/* A zero, an infinity and an invalid encoding have nothing more. */
	if (kind != ZFP_KIND_NORMAL && kind != ZFP_KIND_SUBNORMAL)
		return;

	/* A number starts from its fraction. */
	unpacked->significand[0] = fraction[0];
	unpacked->significand[1] = fraction[1];

	/* A normal value has its leading bit at P - 1. */
	if (kind == ZFP_KIND_NORMAL) {
		unpacked->significand[position / 64U] |= (uint64_t)1 << (position % 64U);

		/*
		 * The pseudo-denormal of the x87 format has field 0 and weighs
		 * the same as field 1.
		 */
		if (field == 0U)
			field = 1U;
		unpacked->exponent = (int)field - 1 + format->min_exponent;
		return;
	}

	/* A subnormal value is shifted up until its leading bit is at P - 1. */
	length = zfp_limbs_bit_length(unpacked->significand, ZFP_SIGNIFICAND_LIMBS);
	distance = format->precision - length;
	zfp_limbs_shift_left(unpacked->significand, ZFP_SIGNIFICAND_LIMBS, distance);
	unpacked->exponent = format->min_exponent - (int)distance;
}

/*
 * Rounds an exact value once and encodes the result.
 */
struct zfp_bits
zfp_round_pack(
	const struct zfp_format *format,
	int mode,
	unsigned int sign,
	int64_t scale,
	const struct zfp_wide *wide,
	int sticky,
	unsigned int *status)
{
	struct zfp_bits result;

	/* Not written yet: nothing calls this function. */
	(void)format;
	(void)mode;
	(void)sign;
	(void)scale;
	(void)wide;
	(void)sticky;
	(void)status;

	/* A placeholder encoding. */
	result.high = 0U;
	result.low = 0U;
	return result;
}

/*
 * Builds the zero of a sign.
 */
struct zfp_bits
zfp_zero(
	const struct zfp_format *format,
	unsigned int sign)
{
	uint64_t significand[ZFP_SIGNIFICAND_LIMBS];
	struct zfp_bits result;

	/* Field 0 and no significand. */
	zfp_limbs_clear(significand, ZFP_SIGNIFICAND_LIMBS);
	result = zfp_encode(format, sign, 0U, significand);

	/* Succeeded: the zero. */
	return result;
}

/*
 * Builds the infinity of a sign.
 */
struct zfp_bits
zfp_infinity(
	const struct zfp_format *format,
	unsigned int sign)
{
	uint64_t significand[ZFP_SIGNIFICAND_LIMBS];
	struct zfp_bits result;
	unsigned int position;
	unsigned int field;

	/* The field of all ones with only the leading bit, which x87 stores. */
	position = format->precision - 1U;
	field = zfp_field_mask(format);
	zfp_limbs_clear(significand, ZFP_SIGNIFICAND_LIMBS);
	significand[position / 64U] |= (uint64_t)1 << (position % 64U);
	result = zfp_encode(format, sign, field, significand);

	/* Succeeded: the infinity. */
	return result;
}

/*
 * Builds the largest finite value of a sign.
 */
struct zfp_bits
zfp_maximum(
	const struct zfp_format *format,
	unsigned int sign)
{
	uint64_t significand[ZFP_SIGNIFICAND_LIMBS];
	struct zfp_bits result;
	unsigned int field;

	/* P ones: all bits of the limbs, less the ones above P. */
	significand[0] = UINT64_MAX;
	significand[1] = UINT64_MAX;
	(void)zfp_limbs_shift_right(significand, ZFP_SIGNIFICAND_LIMBS, 64U * ZFP_SIGNIFICAND_LIMBS - format->precision);

	/* The field below the one of the infinities. */
	field = zfp_field_mask(format);
	field--;
	result = zfp_encode(format, sign, field, significand);

	/* Succeeded: the largest value. */
	return result;
}

/*
 * Builds the smallest subnormal value of a sign.
 */
struct zfp_bits
zfp_smallest(
	const struct zfp_format *format,
	unsigned int sign)
{
	uint64_t significand[ZFP_SIGNIFICAND_LIMBS];
	struct zfp_bits result;

	/* Field 0 and only the last bit. */
	significand[0] = 1U;
	significand[1] = 0U;
	result = zfp_encode(format, sign, 0U, significand);

	/* Succeeded: the smallest value. */
	return result;
}

/*
 * Builds the default quiet NaN of a sign.
 */
struct zfp_bits
zfp_quiet_nan(
	const struct zfp_format *format,
	unsigned int sign)
{
	uint64_t significand[ZFP_SIGNIFICAND_LIMBS];
	struct zfp_bits result;
	unsigned int position;
	unsigned int field;

	/* The leading bit, and below it the quiet bit of the fraction. */
	position = format->precision - 1U;
	zfp_limbs_clear(significand, ZFP_SIGNIFICAND_LIMBS);
	significand[position / 64U] |= (uint64_t)1 << (position % 64U);
	position--;
	significand[position / 64U] |= (uint64_t)1 << (position % 64U);

	/* The field of all ones. */
	field = zfp_field_mask(format);
	result = zfp_encode(format, sign, field, significand);

	/* Succeeded: the quiet NaN. */
	return result;
}

/*
 * Sets an integer to 0.
 */
void
zfp_limbs_clear(
	uint64_t *limbs,
	unsigned int count)
{
	unsigned int index;

	/* Clears every limb. */
	for (index = 0U; index < count; index++)
		limbs[index] = 0U;
}

/*
 * Counts the bits of an integer up to its highest one that is set.
 */
unsigned int
zfp_limbs_bit_length(
	const uint64_t *limbs,
	unsigned int count)
{
	uint64_t word;
	unsigned int index;
	unsigned int length;

	/* Finds the highest limb that is not 0, and counts its bits. */
	for (index = count; index != 0U; index--) {
		word = limbs[index - 1U];
		if (word != 0U) {
			/* The limbs below it count in full. */
			length = (index - 1U) * 64U;

			/* Counts the bits of the highest limb. */
			while (word != 0U) {
				word >>= 1;
				length++;
			}

			/* Succeeded: the length. */
			return length;
		}
	}

	/* The value 0 has no bits. */
	return 0U;
}

/*
 * Orders two integers.
 */
int
zfp_limbs_compare(
	const uint64_t *left,
	const uint64_t *right,
	unsigned int count)
{
	unsigned int index;

	/* The highest limb that differs decides. */
	for (index = count; index != 0U; index--) {
		if (left[index - 1U] > right[index - 1U])
			return 1;
		if (left[index - 1U] < right[index - 1U])
			return -1;
	}

	/* Equal in every limb. */
	return 0;
}

/*
 * Adds one integer to another and reports the carry.
 */
unsigned int
zfp_limbs_add(
	uint64_t *sum,
	const uint64_t *addend,
	unsigned int count)
{
	uint64_t first;
	uint64_t second;
	uint64_t total;
	unsigned int carry;
	unsigned int next_carry;
	unsigned int index;

	/* Adds limb by limb; both are read first, as the two may be one array. */
	carry = 0U;
	for (index = 0U; index < count; index++) {
		first = sum[index];
		second = addend[index];

		/* Either of the two additions can wrap, and then carries. */
		total = first + second;
		next_carry = 0U;
		if (total < first)
			next_carry = 1U;
		total += carry;
		if (total < carry)
			next_carry = 1U;
		sum[index] = total;
		carry = next_carry;
	}

	/* The carry out of the top limb. */
	return carry;
}

/*
 * Subtracts one integer from another and reports the borrow.
 */
unsigned int
zfp_limbs_subtract(
	uint64_t *difference,
	const uint64_t *subtrahend,
	unsigned int count)
{
	uint64_t first;
	uint64_t second;
	uint64_t rest;
	unsigned int borrow;
	unsigned int next_borrow;
	unsigned int index;

	/* Subtracts limb by limb; both are read first, as the two may be one array. */
	borrow = 0U;
	for (index = 0U; index < count; index++) {
		first = difference[index];
		second = subtrahend[index];

		/* Either of the two subtractions can wrap, and then borrows. */
		rest = first - second;
		next_borrow = 0U;
		if (first < second)
			next_borrow = 1U;
		if (rest < borrow)
			next_borrow = 1U;
		difference[index] = rest - borrow;
		borrow = next_borrow;
	}

	/* The borrow out of the top limb. */
	return borrow;
}

/*
 * Shifts an integer left.
 */
void
zfp_limbs_shift_left(
	uint64_t *limbs,
	unsigned int count,
	unsigned int distance)
{
	uint64_t value;
	unsigned int whole;
	unsigned int part;
	unsigned int index;

	/* Splits the distance into limbs and bits. */
	whole = distance / 64U;
	part = distance % 64U;

	/* Fills from the top, so that the limbs below are still the old ones. */
	for (index = count; index != 0U; index--) {
		value = 0U;

		/* A limb gets something only when the one "whole" below it exists. */
		if (index - 1U >= whole) {
			value = limbs[index - 1U - whole] << part;

			/* The bits that cross from the limb below; none when part is 0. */
			if (part != 0U && index - 1U > whole)
				value |= limbs[index - 2U - whole] >> (64U - part);
		}
		limbs[index - 1U] = value;
	}
}

/*
 * Shifts an integer right and reports whether a set bit was lost.
 */
int
zfp_limbs_shift_right(
	uint64_t *limbs,
	unsigned int count,
	unsigned int distance)
{
	uint64_t value;
	uint64_t mask;
	unsigned int whole;
	unsigned int part;
	unsigned int index;
	int lost;

	/* Splits the distance into limbs and bits. */
	whole = distance / 64U;
	part = distance % 64U;

	/* Looks for set bits in the limbs that leave as a whole. */
	lost = 0;
	for (index = 0U; index < count && index < whole; index++) {
		if (limbs[index] != 0U)
			lost = 1;
	}

	/* And in the low bits of the limb that leaves in part. */
	if (whole < count && part != 0U) {
		mask = ((uint64_t)1 << part) - 1U;
		if ((limbs[whole] & mask) != 0U)
			lost = 1;
	}

	/* Fills from the bottom, so that the limbs above are still the old ones. */
	for (index = 0U; index < count; index++) {
		value = 0U;

		/* A limb gets something only when the one "whole" above it exists. */
		if (whole < count - index) {
			value = limbs[index + whole] >> part;

			/* The bits that cross from the limb above; none when part is 0. */
			if (part != 0U && whole + 1U < count - index)
				value |= limbs[index + whole + 1U] << (64U - part);
		}
		limbs[index] = value;
	}

	/* Succeeded: whether anything was lost. */
	return lost;
}

/*
 * Multiplies two integers exactly.
 */
void
zfp_limbs_multiply(
	uint64_t *product,
	const uint64_t *left,
	const uint64_t *right,
	unsigned int count)
{
	uint32_t left_half[2U * ZFP_WIDE_LIMBS];
	uint32_t right_half[2U * ZFP_WIDE_LIMBS];
	uint32_t total_half[4U * ZFP_WIDE_LIMBS];
	uint64_t total;
	uint64_t carry;
	unsigned int halves;
	unsigned int row;
	unsigned int column;
	unsigned int index;

	/* Splits both factors into 32-bit digits, the low one first. */
	halves = 2U * count;
	for (index = 0U; index < count; index++) {
		left_half[2U * index] = (uint32_t)left[index];
		left_half[2U * index + 1U] = (uint32_t)(left[index] >> 32);
		right_half[2U * index] = (uint32_t)right[index];
		right_half[2U * index + 1U] = (uint32_t)(right[index] >> 32);
	}

	/* Starts the product at 0. */
	for (index = 0U; index < 2U * halves; index++)
		total_half[index] = 0U;

	/* Adds the digit products row by row, as on paper. */
	for (row = 0U; row < halves; row++) {
		carry = 0U;
		for (column = 0U; column < halves; column++) {
			/* (2^32 - 1)^2 + 2 * (2^32 - 1) still fits in 64 bits. */
			total = (uint64_t)left_half[row] * right_half[column];
			total += total_half[row + column];
			total += carry;
			total_half[row + column] = (uint32_t)total;
			carry = total >> 32;
		}

		/* The carry of the row is the next digit, which no earlier row reached. */
		total_half[row + halves] = (uint32_t)carry;
	}

	/* Joins the digits back into limbs. */
	for (index = 0U; index < 2U * count; index++)
		product[index] = (uint64_t)total_half[2U * index] | ((uint64_t)total_half[2U * index + 1U] << 32);
}

/*
 * Returns the exponent field of all ones, which infinities and NaNs have.
 */
static unsigned int
zfp_field_mask(
	const struct zfp_format *format)
{
	/* The field has at most 15 bits. */
	return (1U << format->exponent_bits) - 1U;
}

/*
 * Names the kind of an x87 encoding.
 *
 * Values referenced: Intel SDM volume 1, 4.2.2 and table 8-3.
 */
static enum zfp_kind
zfp_explicit_kind(
	uint64_t field,
	uint64_t field_mask,
	unsigned int leading,
	int fraction_zero)
{
	/* The field of all ones is an infinity or a NaN, and refused without J. */
	if (field == field_mask) {
		if (leading == 0U)
			return ZFP_KIND_INVALID;
		if (fraction_zero)
			return ZFP_KIND_INFINITE;

		/* A fraction is left: a NaN. */
		return ZFP_KIND_NAN;
	}

	/* Field 0: a pseudo-denormal with J, else a zero or a subnormal value. */
	if (field == 0U) {
		if (leading != 0U)
			return ZFP_KIND_NORMAL;
		if (fraction_zero)
			return ZFP_KIND_ZERO;

		/* A fraction without a leading bit. */
		return ZFP_KIND_SUBNORMAL;
	}

	/* The other fields need J. */
	if (leading == 0U)
		return ZFP_KIND_INVALID;

	/* An ordinary number. */
	return ZFP_KIND_NORMAL;
}

/*
 * Names the kind of an encoding whose leading bit is not stored.
 *
 * Values referenced: IEEE 754-2019 3.4.
 */
static enum zfp_kind
zfp_implicit_kind(
	uint64_t field,
	uint64_t field_mask,
	int fraction_zero)
{
	/* The field of all ones is an infinity or a NaN. */
	if (field == field_mask) {
		if (fraction_zero)
			return ZFP_KIND_INFINITE;

		/* A fraction is left: a NaN. */
		return ZFP_KIND_NAN;
	}

	/* Field 0 is a zero or a subnormal value. */
	if (field == 0U) {
		if (fraction_zero)
			return ZFP_KIND_ZERO;

		/* A fraction without a leading bit. */
		return ZFP_KIND_SUBNORMAL;
	}

	/* An ordinary number. */
	return ZFP_KIND_NORMAL;
}

/*
 * Encodes a sign, an exponent field and a significand.
 *
 * Bit P - 1 of the significand is its leading bit; a significand without it
 * goes with field 0.  Only the x87 format stores that bit.
 *
 * Values referenced: IEEE 754-2019 3.4; Intel SDM volume 1, 4.2.2.
 */
static struct zfp_bits
zfp_encode(
	const struct zfp_format *format,
	unsigned int sign,
	unsigned int field,
	const uint64_t *significand)
{
	struct zfp_bits bits;
	uint64_t word[ZFP_SIGNIFICAND_LIMBS];
	uint64_t part[ZFP_SIGNIFICAND_LIMBS];
	unsigned int position;

	/* The x87 format keeps the sign and the field in the high half. */
	if (format->explicit_integer_bit) {
		bits.low = significand[0];
		bits.high = ((uint64_t)sign << 15) | field;
		return bits;
	}

	/* Drops the leading bit, which the format leaves out. */
	position = format->precision - 1U;
	word[0] = significand[0];
	word[1] = significand[1];
	word[position / 64U] &= ~((uint64_t)1 << (position % 64U));

	/* Places the exponent field above the fraction. */
	part[0] = field;
	part[1] = 0U;
	zfp_limbs_shift_left(part, ZFP_SIGNIFICAND_LIMBS, position);
	word[0] |= part[0];
	word[1] |= part[1];

	/* Places the sign above the field. */
	part[0] = sign;
	part[1] = 0U;
	zfp_limbs_shift_left(part, ZFP_SIGNIFICAND_LIMBS, position + format->exponent_bits);
	word[0] |= part[0];
	word[1] |= part[1];

	/* Succeeded: the encoding. */
	bits.low = word[0];
	bits.high = word[1];
	return bits;
}
