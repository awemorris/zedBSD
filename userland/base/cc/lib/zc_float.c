/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Floating-point values in software: decimal and hexadecimal conversion,
 * the four operations, integer conversion, comparison and the object
 * encodings of binary32, binary64, x87 extended and binary128.
 *
 * Every operation computes the exact result in a 256-bit significand with a
 * sticky bit and rounds it once, to nearest with ties to even, in
 * round_to_format.  Decimal conversion is exact: it uses an
 * arbitrary-precision integer for the digits and long division for negative
 * decimal exponents.  Nothing depends on the host's floating-point unit.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"

/* The result of special_result when the operands are ordinary finite nonzero values. */
#define FP_NOT_SPECIAL ((unsigned)0xffffffffUL)

/* The operation codes special_result distinguishes (subtraction is addition of a negated value). */
#define FP_OP_ADD 0
#define FP_OP_MUL 1
#define FP_OP_DIV 2

/* The bit at the top of a 64-bit word. */
#define FP_TOP_BIT ((uint64_t)1 << 63)

/* A binary exponent of a hexadecimal constant beyond this size overflows or rounds to zero in every format. */
#define HEX_EXPONENT_LIMIT ((int64_t)1 << 20)

/* The significant hexadecimal digits kept exactly: 256 bits. */
#define HEX_DIGITS_KEPT 64U

/* The quotient of a long division keeps this many bits, enough for the widest format's rounding. */
#define FP_QUOTIENT_BITS 131

/*
 * An unsigned integer of 256 bits, least significant word first: the exact
 * intermediate significand of one operation.
 */
struct fp_wide {
	uint64_t word[4];
};

/*
 * An arbitrary-precision unsigned integer for decimal conversion, the
 * digits of a constant or a power of ten; freed by big_free.
 */
struct fp_big {
	uint32_t *limb;		/* least significant first; zc_xrealloc'd */
	size_t count;		/* limbs in use; no leading zero limbs */
	size_t capacity;
};

/*
 * The parameters of one floating-point format, a row of a constant table.
 */
struct fp_format_info {
	unsigned precision;	/* p */
	int32_t emin;
	int32_t emax;
	unsigned exponent_bits;
	unsigned fraction_bits;	/* stored fraction bits (p - 1, or 64 for x87) */
	int explicit_integer_bit;	/* x87 */
	unsigned size;		/* object bytes: 4, 8, 10, 16 */
};

/*
 * The parameters of the four formats, indexed by enum zc_fp_format.
 *
 * Values referenced: IEEE Std 754-2008 3.6, Table 3.5 (binary32, binary64,
 * binary128: precision p, emax, emin = 1 - emax, exponent field width, and
 * p - 1 fraction bits); Intel SDM Volume 1 4.2.2, Table 4-3 (x87 double
 * extended: 64-bit significand with an explicit integer bit, 15-bit
 * exponent field, emax 16383); System V x86-64 psABI 3.1.2 (long double is
 * 16 bytes of which 10 are used).  The tables are read-only; they live for
 * the whole run.
 */
static const struct fp_format_info format_table[4] = {
	/* binary32 */
	{ 24, -126, 127, 8, 23, 0, 4 },
	/* binary64 */
	{ 53, -1022, 1023, 11, 52, 0, 8 },
	/* x87 extended: p = 64, the integer bit is stored */
	{ 64, -16382, 16383, 15, 64, 1, 10 },
	/* binary128 */
	{ 113, -16382, 16383, 15, 112, 0, 16 }
};

/*
 * The powers of ten up to 10^9, the largest that fits a 32-bit limb: decimal
 * digits are folded into the big integer nine at a time.
 */
static const uint32_t pow10_table[10] = {
	1UL, 10UL, 100UL, 1000UL, 10000UL, 100000UL, 1000000UL, 10000000UL, 100000000UL, 1000000000UL
};

static const struct fp_format_info *format_info(enum zc_fp_format format);
static unsigned round_to_format(int negative, int32_t exponent, const struct fp_wide *significand, int sticky, enum zc_fp_format format, struct zc_fp *result);
static void wide_from_fp(const struct zc_fp *value, struct fp_wide *wide);
static void wide_shift_right_sticky(struct fp_wide *value, unsigned count, int *sticky);
static void wide_shift_left(struct fp_wide *value, unsigned count);
static int wide_add(struct fp_wide *result, const struct fp_wide *left, const struct fp_wide *right);
static void wide_sub(struct fp_wide *result, const struct fp_wide *left, const struct fp_wide *right);
static int wide_compare(const struct fp_wide *left, const struct fp_wide *right);
static unsigned wide_leading_zeros(const struct fp_wide *value);
static void wide_mul_128(const struct zc_fp *left, const struct zc_fp *right, struct fp_wide *product);
static unsigned special_result(const struct zc_fp *left, const struct zc_fp *right, int op, struct zc_fp *result);
static void big_init(struct fp_big *big);
static void big_free(struct fp_big *big);
static void big_mul_small(struct fp_big *big, uint32_t factor, uint32_t addend);
static void big_mul_pow10(struct fp_big *big, unsigned long power);
static void big_mul_pow2(struct fp_big *big, unsigned long power);
static int big_compare(const struct fp_big *left, const struct fp_big *right);
static void big_sub(struct fp_big *left, const struct fp_big *right);
static unsigned long big_bit_length(const struct fp_big *big);
static int big_is_zero(const struct fp_big *big);
static void big_top_bits(const struct fp_big *big, struct fp_wide *top, int *sticky);
static unsigned parse_decimal_parts(const char *text, size_t length, struct fp_big *digits, long *exponent10, int *any_nonzero);
static void fp_set_zero(struct zc_fp *result, int negative);
static void fp_set_infinite(struct zc_fp *result, int negative);
static void fp_set_nan(struct zc_fp *result);
static unsigned nan_payload_width(enum zc_fp_format format);
static void nan_payload_store(struct zc_fp *value, uint64_t high, uint64_t low, unsigned width);
static void nan_payload_load(const struct zc_fp *value, unsigned width, uint64_t *high, uint64_t *low);
static unsigned word_leading_zeros(uint64_t word);
static void mul_64_to_128(uint64_t left, uint64_t right, uint64_t *high, uint64_t *low);
static int wide_is_zero(const struct fp_wide *value);
static unsigned add_values(const struct zc_fp *left, const struct zc_fp *right, enum zc_fp_format format, struct zc_fp *result);
static void big_reserve(struct fp_big *big, size_t needed);
static void big_trim(struct fp_big *big);
static void big_shift_right_one(struct fp_big *big);
static int big_get_bit(const struct fp_big *big, unsigned long position);
static void big_append_chunk(struct fp_big *big, uint32_t chunk, unsigned length);
static unsigned divide_decimal(const struct fp_big *digits, long exponent10, enum zc_fp_format format, struct zc_fp *value);
static void encode_binary(const struct zc_fp *value, const struct fp_format_info *info, unsigned char bytes[16]);
static void encode_x87(const struct zc_fp *value, unsigned char bytes[16]);
static void decode_binary(const unsigned char bytes[16], const struct fp_format_info *info, struct zc_fp *value);
static void decode_x87(const unsigned char bytes[16], struct zc_fp *value);
static uint64_t read_le(const unsigned char *bytes, unsigned count);
static void write_le(unsigned char *bytes, uint64_t value);
static int hex_float_mantissa(const char *text, size_t length, struct fp_wide *significand, int *sticky, unsigned *significant_digits, unsigned *first_bits, unsigned *fraction_digits, size_t *end);
static int hex_float_exponent(const char *text, size_t length, size_t start, int64_t *exponent);
static int hex_digit_of(int character);

/*
 * Converts a decimal floating constant to the nearest value of format.
 */
unsigned
zc_fp_parse_decimal(
	const char *text,
	size_t length,
	enum zc_fp_format format,
	struct zc_fp *value)
{
	struct fp_big digits;
	struct fp_wide top;
	unsigned error;
	unsigned status;
	long exponent10;
	int any_nonzero;
	int sticky;
	int64_t bit_length;
	int64_t low_estimate;
	int64_t high_estimate;

	/* Reads the digits into a big integer and the decimal exponent beside them. */
	big_init(&digits);
	exponent10 = 0;
	any_nonzero = 0;
	error = parse_decimal_parts(text, length, &digits, &exponent10, &any_nonzero);
	if (error != 0) {
		big_free(&digits);
		fp_set_zero(value, 0);
		return error;
	}

	/* A constant whose digits are all zero is exactly zero. */
	if (!any_nonzero) {
		big_free(&digits);
		fp_set_zero(value, 0);
		return ZC_FP_EXACT;
	}

	/*
	 * Brackets the decimal magnitude by the bit length: the digits N satisfy
	 * 2^(bits-1) <= N < 2^bits, and 30102 / 100000 slightly underestimates and
	 * 30103 / 100000 overestimates log10(2).
	 */
	bit_length = (int64_t)big_bit_length(&digits);
	low_estimate = ((bit_length - 1) * 30102) / 100000;
	high_estimate = (bit_length * 30103) / 100000 + 1;

	/* A value of 10^4933 or more is beyond the largest finite value of every format. */
	if (low_estimate + (int64_t)exponent10 >= 4933) {
		big_free(&digits);
		fp_set_infinite(value, 0);
		return ZC_FP_OVERFLOW | ZC_FP_INEXACT;
	}

	/* A value below 10^-4966 is below half of the smallest subnormal of every format. */
	if (high_estimate + (int64_t)exponent10 <= -4966) {
		big_free(&digits);
		fp_set_zero(value, 0);
		return ZC_FP_UNDERFLOW | ZC_FP_INEXACT;
	}

	/* A negative power of ten divides: the long division produces the bits. */
	if (exponent10 < 0) {
		status = divide_decimal(&digits, exponent10, format, value);
		big_free(&digits);
		return status;
	}

	/* A nonnegative power of ten multiplies: the product is an exact integer. */
	big_mul_pow10(&digits, (unsigned long)exponent10);
	sticky = 0;
	big_top_bits(&digits, &top, &sticky);
	bit_length = (int64_t)big_bit_length(&digits);

	/* Rounds the integer's top 256 bits, its leading bit having weight 2^(bits-1). */
	status = round_to_format(0, (int32_t)(bit_length - 1), &top, sticky, format, value);
	big_free(&digits);

	/* Succeeded: the value and the status of its rounding. */
	return status;
}

/*
 * Converts a hexadecimal floating constant (C99 6.4.4.2) to format.
 *
 * Procedure referenced: [C99] 6.4.4.2 paragraph 3 (the value is the digit
 * sequence read in base 16 times the power of 2 the exponent gives);
 * IEEE Std 754-2008 4.3.1 (rounding to nearest, ties to even, done once by
 * round_to_format).
 *
 * Only the first 64 significant hexadecimal digits (256 bits) are kept; any
 * nonzero digit after them acts as one sticky bit, which is enough for every
 * format.  A binary exponent beyond 2^20 in size is treated as 2^20, which
 * overflows or rounds to zero in every format.
 */
unsigned
zc_fp_parse_hex(
	const char *text,
	size_t length,
	enum zc_fp_format format,
	struct zc_fp *value)
{
	struct fp_wide significand;
	size_t end;
	int64_t written_exponent;
	int64_t exponent;
	unsigned significant_digits;
	unsigned first_bits;
	unsigned fraction_digits;
	unsigned status;
	int sticky;
	int status_code;

	/* Reads the digits of the significand and where they end. */
	sticky = 0;
	significant_digits = 0;
	first_bits = 0;
	fraction_digits = 0;
	status_code = hex_float_mantissa(text, length, &significand, &sticky, &significant_digits, &first_bits, &fraction_digits, &end);
	if (status_code != 0) {
		fp_set_zero(value, 0);
		return ZC_FP_INVALID;
	}

	/* Reads the required binary exponent, which must end the text. */
	status_code = hex_float_exponent(text, length, end, &written_exponent);
	if (status_code != 0) {
		fp_set_zero(value, 0);
		return ZC_FP_INVALID;
	}

	/* A constant whose digits are all zero is exactly zero. */
	if (significant_digits == 0) {
		fp_set_zero(value, 0);
		return ZC_FP_EXACT;
	}

	/*
	 * The weight of the leading bit: the first digit holds first_bits bits,
	 * each later digit is 4 bits further down, and each fraction digit lowers
	 * every weight by 4.
	 */
	exponent = (int64_t)4 * ((int64_t)significant_digits - 1) + (int64_t)first_bits - 1 + written_exponent - (int64_t)4 * (int64_t)fraction_digits;
	if (exponent > HEX_EXPONENT_LIMIT)
		exponent = HEX_EXPONENT_LIMIT;
	if (exponent < -HEX_EXPONENT_LIMIT)
		exponent = -HEX_EXPONENT_LIMIT;

	/* Moves the leading bit of the first digit to the top of the 256 bits. */
	wide_shift_left(&significand, 4 - first_bits);

	/* Rounds once to the format. */
	status = round_to_format(0, (int32_t)exponent, &significand, sticky, format, value);

	/* Succeeded: the value and the status of its rounding. */
	return status;
}

/*
 * Rounds value in place to format, to nearest, ties to even; returns the status bits.
 */
unsigned
zc_fp_round(
	struct zc_fp *value,
	enum zc_fp_format format)
{
	struct fp_wide wide;
	struct zc_fp rounded;
	unsigned status;
	unsigned width;
	uint64_t high;
	uint64_t low;

	/* A NaN keeps the upper bits of its payload that the format holds, and stays signaling. */
	if (value->kind == ZC_FP_NAN) {
		width = nan_payload_width(format);
		nan_payload_load(value, width, &high, &low);
		nan_payload_store(value, high, low, width);
		return ZC_FP_EXACT;
	}

	/* Zero and infinity are representable in every format. */
	if (value->kind != ZC_FP_FINITE)
		return ZC_FP_EXACT;

	/* Rounds the 128-bit significand to the precision and range of the format. */
	wide_from_fp(value, &wide);
	status = round_to_format(value->negative, value->exponent, &wide, 0, format, &rounded);
	*value = rounded;

	/* Succeeded: the status of the rounding. */
	return status;
}

/*
 * Converts value from one format to another; returns the status bits.
 */
unsigned
zc_fp_convert(
	struct zc_fp *value,
	enum zc_fp_format from,
	enum zc_fp_format to)
{
	unsigned status;

	/* A change of format makes a signaling NaN quiet (IEEE 754-2008 6.2). */
	if (value->kind == ZC_FP_NAN && from != to)
		value->exponent = 0;

	/* The value is rounded to the new format. */
	status = zc_fp_round(value, to);

	/* Succeeded: the status of the rounding. */
	return status;
}

/*
 * Makes a NaN of format from a payload given as an integer.
 */
void
zc_fp_make_nan(
	struct zc_fp *value,
	enum zc_fp_format format,
	int negative,
	int signaling,
	uint64_t payload_high,
	uint64_t payload_low)
{
	unsigned width;

	/* The sign, and the exponent field that tells a signaling NaN. */
	memset(value, 0, sizeof(*value));
	value->kind = ZC_FP_NAN;
	value->negative = negative;
	if (signaling != 0)
		value->exponent = 1;

	/* The integer's low bits are the format's payload. */
	width = nan_payload_width(format);
	nan_payload_store(value, payload_high, payload_low, width);
}

/*
 * Adds two values, rounding the exact sum to format; returns the status bits.
 */
unsigned
zc_fp_add(
	const struct zc_fp *left,
	const struct zc_fp *right,
	enum zc_fp_format format,
	struct zc_fp *result)
{
	struct zc_fp sum;
	unsigned status;

	/* Computes into a local so that result may be one of the operands. */
	status = add_values(left, right, format, &sum);
	*result = sum;

	/* Succeeded: the status of the addition. */
	return status;
}

/*
 * Subtracts right from left, rounding to format; returns the status bits.
 */
unsigned
zc_fp_sub(
	const struct zc_fp *left,
	const struct zc_fp *right,
	enum zc_fp_format format,
	struct zc_fp *result)
{
	struct zc_fp negated;
	struct zc_fp difference;
	unsigned status;

	/* Subtraction is the addition of the right operand with its sign flipped. */
	negated = *right;
	if (negated.kind != ZC_FP_NAN) {
		if (negated.negative)
			negated.negative = 0;
		else
			negated.negative = 1;
	}

	/* Computes into a local so that result may be one of the operands. */
	status = add_values(left, &negated, format, &difference);
	*result = difference;

	/* Succeeded: the status of the subtraction. */
	return status;
}

/*
 * Multiplies two values, rounding to format; returns the status bits.
 */
unsigned
zc_fp_mul(
	const struct zc_fp *left,
	const struct zc_fp *right,
	enum zc_fp_format format,
	struct zc_fp *result)
{
	struct zc_fp product_value;
	struct fp_wide product;
	unsigned status;
	unsigned zeros;
	int negative;
	int32_t exponent;

	/* NaN, infinity and zero operands have fixed results. */
	status = special_result(left, right, FP_OP_MUL, &product_value);
	if (status != FP_NOT_SPECIAL) {
		*result = product_value;
		return status;
	}

	/* The exact 256-bit product of the two 128-bit significands. */
	wide_mul_128(left, right, &product);

	/*
	 * Each significand is in [2^127, 2^128), so the product is in
	 * [2^254, 2^256): its top bit is bit 255 or bit 254.  The weight of the
	 * leading bit is the sum of the two exponents, plus 1 when it is bit 255.
	 */
	zeros = wide_leading_zeros(&product);
	exponent = left->exponent + right->exponent + 1 - (int32_t)zeros;
	wide_shift_left(&product, zeros);

	/* The sign of a product is the exclusive or of the signs. */
	negative = 0;
	if (left->negative != right->negative)
		negative = 1;

	/* Rounds the exact product. */
	status = round_to_format(negative, exponent, &product, 0, format, &product_value);
	*result = product_value;

	/* Succeeded: the status of the multiplication. */
	return status;
}

/*
 * Divides left by right, rounding to format; returns the status bits.
 */
unsigned
zc_fp_div(
	const struct zc_fp *left,
	const struct zc_fp *right,
	enum zc_fp_format format,
	struct zc_fp *result)
{
	struct zc_fp quotient_value;
	struct fp_wide remainder;
	struct fp_wide divisor;
	struct fp_wide quotient;
	unsigned status;
	unsigned zeros;
	unsigned step;
	int negative;
	int sticky;
	int order;
	int remainder_zero;
	int32_t exponent;

	/* NaN, infinity and zero operands, and division by zero, have fixed results. */
	status = special_result(left, right, FP_OP_DIV, &quotient_value);
	if (status != FP_NOT_SPECIAL) {
		*result = quotient_value;
		return status;
	}

	/* The dividend and divisor significands, as 128-bit integers in the low words. */
	memset(&remainder, 0, sizeof(remainder));
	memset(&divisor, 0, sizeof(divisor));
	memset(&quotient, 0, sizeof(quotient));
	remainder.word[0] = left->significand_low;
	remainder.word[1] = left->significand_high;
	divisor.word[0] = right->significand_low;
	divisor.word[1] = right->significand_high;

	/*
	 * Long division, one quotient bit per step.  The quotient is
	 * floor(dividend * 2^130 / divisor), which lies in (2^129, 2^131) because
	 * the ratio of two significands in [2^127, 2^128) is in (1/2, 2).
	 */
	for (step = 0; step < FP_QUOTIENT_BITS; step++) {
		/* Makes room for the next quotient bit, and sets it when the divisor goes into the remainder. */
		wide_shift_left(&quotient, 1);
		order = wide_compare(&remainder, &divisor);
		if (order >= 0) {
			wide_sub(&remainder, &remainder, &divisor);
			quotient.word[0] = quotient.word[0] | 1;
		}

		/* Brings down the next (zero) bit of the dividend. */
		wide_shift_left(&remainder, 1);
	}

	/* A remainder left over means the quotient is not exact, and the bits beyond it are not all zero. */
	sticky = 0;
	remainder_zero = wide_is_zero(&remainder);
	if (!remainder_zero)
		sticky = 1;

	/*
	 * The quotient's leading bit sits 255 - zeros bits up, and the quotient
	 * stands for the ratio times 2^130, so the leading bit weighs
	 * (left exponent - right exponent) - 130 + (255 - zeros).
	 */
	zeros = wide_leading_zeros(&quotient);
	exponent = left->exponent - right->exponent + 125 - (int32_t)zeros;
	wide_shift_left(&quotient, zeros);

	/* The sign of a quotient is the exclusive or of the signs. */
	negative = 0;
	if (left->negative != right->negative)
		negative = 1;

	/* Rounds the quotient and its sticky remainder. */
	status = round_to_format(negative, exponent, &quotient, sticky, format, &quotient_value);
	*result = quotient_value;

	/* Succeeded: the status of the division. */
	return status;
}

/*
 * Converts a 64-bit integer (signed or unsigned bits) to format; returns
 * the status bits.
 */
unsigned
zc_fp_from_int(
	uint64_t bits,
	int is_signed,
	enum zc_fp_format format,
	struct zc_fp *result)
{
	struct fp_wide wide;
	struct zc_fp converted;
	uint64_t magnitude;
	unsigned zeros;
	unsigned status;
	int negative;

	/* A signed value with its top bit set is negative; take the magnitude (the smallest value's is 2^63). */
	negative = 0;
	magnitude = bits;
	if (is_signed && (bits & FP_TOP_BIT) != 0) {
		negative = 1;
		magnitude = (uint64_t)0 - bits;
	}

	/* Zero is exactly +0. */
	if (magnitude == 0) {
		fp_set_zero(result, 0);
		return ZC_FP_EXACT;
	}

	/* Puts the magnitude's leading bit at the top of the 256-bit significand. */
	zeros = word_leading_zeros(magnitude);
	memset(&wide, 0, sizeof(wide));
	wide.word[3] = magnitude << zeros;

	/* The leading bit has weight 2^(63 - zeros); rounds to the format's precision. */
	status = round_to_format(negative, 63 - (int32_t)zeros, &wide, 0, format, &converted);
	*result = converted;

	/* Succeeded: the status of the conversion. */
	return status;
}

/*
 * Converts value to an integer of width bits, truncating toward zero.
 */
unsigned
zc_fp_to_int(
	const struct zc_fp *value,
	unsigned width,
	int is_signed,
	uint64_t *bits)
{
	uint64_t magnitude;
	uint64_t limit;
	unsigned shift;
	unsigned status;
	int fraction_dropped;

	/* A width outside 1 to 64 bits is a caller's bug. */
	if (width < 1 || width > 64)
		zc_internal_error(__FILE__, __LINE__, "integer width out of range");

	/* NaN and infinity have no integer value. */
	*bits = 0;
	if (value->kind == ZC_FP_NAN || value->kind == ZC_FP_INFINITE)
		return ZC_FP_INVALID;

	/* Zero converts exactly. */
	if (value->kind == ZC_FP_ZERO)
		return ZC_FP_EXACT;

	/* A magnitude below 1 truncates to 0, dropping a fraction. */
	if (value->exponent < 0)
		return ZC_FP_INEXACT;

	/* A magnitude of 2^64 or more is out of every width. */
	if (value->exponent > 63)
		return ZC_FP_INVALID;

	/* The integer part: the 64-bit significand shifted so that the bit of weight 1 is bit 0. */
	shift = (unsigned)(63 - value->exponent);
	magnitude = value->significand_high >> shift;

	/* Anything left below the integer part is a dropped fraction. */
	fraction_dropped = 0;
	if (value->significand_low != 0)
		fraction_dropped = 1;
	if (shift > 0 && (value->significand_high & (((uint64_t)1 << shift) - 1)) != 0)
		fraction_dropped = 1;

	/* The largest magnitude the width holds. */
	if (is_signed) {
		limit = (uint64_t)1 << (width - 1);
		if (!value->negative)
			limit = limit - 1;
	} else if (width == 64) {
		limit = ~(uint64_t)0;
	} else {
		limit = ((uint64_t)1 << width) - 1;
	}

	/* A negative value that does not truncate to zero has no unsigned integer value. */
	if (!is_signed && value->negative)
		return ZC_FP_INVALID;

	/* A magnitude above the limit is out of range. */
	if (magnitude > limit)
		return ZC_FP_INVALID;

	/* Stores the integer, negated and sign-extended when negative. */
	if (value->negative)
		*bits = zc_int_wrap((uint64_t)0 - magnitude, width, 1);
	else
		*bits = magnitude;

	/* Reports a dropped fraction. */
	status = ZC_FP_EXACT;
	if (fraction_dropped)
		status = ZC_FP_INEXACT;

	/* Succeeded: the integer and whether it is exact. */
	return status;
}

/*
 * Converts a 128-bit integer (signed or unsigned bits) to format; returns
 * the status bits.
 */
unsigned
zc_fp_from_int128(
	struct zc_int128 value,
	int is_signed,
	enum zc_fp_format format,
	struct zc_fp *result)
{
	struct fp_wide wide;
	struct zc_fp converted;
	struct zc_int128 magnitude;
	struct zc_int128 shifted;
	struct zc_int128 zero;
	struct zc_int128 count;
	unsigned zeros;
	unsigned status;
	int negative;

	/* A signed value with its top bit set is negative; take the magnitude (the smallest value's is 2^127). */
	negative = 0;
	magnitude = value;
	if (is_signed && (value.high & FP_TOP_BIT) != 0) {
		negative = 1;
		zero.low = 0;
		zero.high = 0;
		zc_int128_binary(ZC_INT_SUB, zero, value, 128, 0, &magnitude);
	}

	/* Zero is exactly +0. */
	if (magnitude.high == 0 && magnitude.low == 0) {
		fp_set_zero(result, 0);
		return ZC_FP_EXACT;
	}

	/* Counts the zeros above the leading bit, across both halves. */
	if (magnitude.high != 0)
		zeros = word_leading_zeros(magnitude.high);
	else
		zeros = 64 + word_leading_zeros(magnitude.low);

	/* Puts the magnitude's leading bit at the top of the 256-bit significand. */
	count.low = zeros;
	count.high = 0;
	zc_int128_binary(ZC_INT_SHL, magnitude, count, 128, 0, &shifted);
	memset(&wide, 0, sizeof(wide));
	wide.word[3] = shifted.high;
	wide.word[2] = shifted.low;

	/* The leading bit has weight 2^(127 - zeros); rounds to the format's precision. */
	status = round_to_format(negative, 127 - (int32_t)zeros, &wide, 0, format, &converted);
	*result = converted;

	/* Succeeded: the status of the conversion. */
	return status;
}

/*
 * Converts value to an integer of width bits (1 to 128), truncating toward
 * zero.
 */
unsigned
zc_fp_to_int128(
	const struct zc_fp *value,
	unsigned width,
	int is_signed,
	struct zc_int128 *result)
{
	struct zc_int128 significand;
	struct zc_int128 magnitude;
	struct zc_int128 limit;
	struct zc_int128 count;
	struct zc_int128 one;
	struct zc_int128 zero;
	struct zc_int128 restored;
	uint64_t narrow;
	unsigned shift;
	unsigned status;
	int fraction_dropped;

	/* A width outside 1 to 128 bits is a caller's bug. */
	if (width < 1 || width > 128)
		zc_internal_error(__FILE__, __LINE__, "integer width out of range");

	/* A width of 64 bits or less is the 64-bit conversion, extended. */
	if (width <= 64) {
		status = zc_fp_to_int(value, width, is_signed, &narrow);
		result->low = narrow;
		result->high = 0;
		if (is_signed && (narrow & FP_TOP_BIT) != 0)
			result->high = ~(uint64_t)0;
		return status;
	}

	/* NaN and infinity have no integer value. */
	zero.low = 0;
	zero.high = 0;
	one.low = 1;
	one.high = 0;
	*result = zero;
	if (value->kind == ZC_FP_NAN || value->kind == ZC_FP_INFINITE)
		return ZC_FP_INVALID;

	/* Zero converts exactly. */
	if (value->kind == ZC_FP_ZERO)
		return ZC_FP_EXACT;

	/* A magnitude below 1 truncates to 0, dropping a fraction. */
	if (value->exponent < 0)
		return ZC_FP_INEXACT;

	/* A magnitude of 2^128 or more is out of every width. */
	if (value->exponent > 127)
		return ZC_FP_INVALID;

	/* The integer part: the 128-bit significand shifted so that the bit of weight 1 is bit 0. */
	shift = (unsigned)(127 - value->exponent);
	significand.low = value->significand_low;
	significand.high = value->significand_high;
	count.low = shift;
	count.high = 0;
	zc_int128_binary(ZC_INT_SHR, significand, count, 128, 0, &magnitude);

	/* Anything left below the integer part is a dropped fraction. */
	zc_int128_binary(ZC_INT_SHL, magnitude, count, 128, 0, &restored);
	fraction_dropped = 0;
	if (restored.low != significand.low || restored.high != significand.high)
		fraction_dropped = 1;

	/* The largest magnitude the width holds. */
	if (is_signed) {
		count.low = width - 1;
		zc_int128_binary(ZC_INT_SHL, one, count, 128, 0, &limit);
		if (!value->negative)
			zc_int128_binary(ZC_INT_SUB, limit, one, 128, 0, &limit);
	} else if (width == 128) {
		limit.low = ~(uint64_t)0;
		limit.high = ~(uint64_t)0;
	} else {
		count.low = width;
		zc_int128_binary(ZC_INT_SHL, one, count, 128, 0, &limit);
		zc_int128_binary(ZC_INT_SUB, limit, one, 128, 0, &limit);
	}

	/* A negative value that does not truncate to zero has no unsigned integer value. */
	if (!is_signed && value->negative)
		return ZC_FP_INVALID;

	/* A magnitude above the limit is out of range. */
	if (zc_int128_compare(magnitude, limit, 0) > 0)
		return ZC_FP_INVALID;

	/* Stores the integer, negated and sign-extended when negative. */
	if (value->negative) {
		zc_int128_binary(ZC_INT_SUB, zero, magnitude, 128, 0, result);
		zc_int128_wrap(result, width, 1);
	} else {
		*result = magnitude;
	}

	/* Reports a dropped fraction. */
	status = ZC_FP_EXACT;
	if (fraction_dropped)
		status = ZC_FP_INEXACT;

	/* Succeeded: the integer and whether it is exact. */
	return status;
}

/*
 * Compares two values: -1, 0 or 1, or 2 when unordered (a NaN).
 */
int
zc_fp_compare(
	const struct zc_fp *left,
	const struct zc_fp *right)
{
	int left_sign;
	int right_sign;
	int magnitude_order;

	/* A NaN is unordered with everything. */
	if (left->kind == ZC_FP_NAN || right->kind == ZC_FP_NAN)
		return 2;

	/* The sign class of each: zero (of either sign) is neither negative nor positive. */
	left_sign = 1;
	if (left->kind == ZC_FP_ZERO)
		left_sign = 0;
	else if (left->negative)
		left_sign = -1;
	right_sign = 1;
	if (right->kind == ZC_FP_ZERO)
		right_sign = 0;
	else if (right->negative)
		right_sign = -1;

	/* Different sign classes order by class: negative, zero, positive. */
	if (left_sign < right_sign)
		return -1;
	if (left_sign > right_sign)
		return 1;

	/* Two zeros are equal. */
	if (left_sign == 0)
		return 0;

	/* Orders the magnitudes: infinity above any finite value, then by exponent and significand. */
	magnitude_order = 0;
	if (left->kind == ZC_FP_INFINITE && right->kind == ZC_FP_INFINITE) {
		magnitude_order = 0;
	} else if (left->kind == ZC_FP_INFINITE) {
		magnitude_order = 1;
	} else if (right->kind == ZC_FP_INFINITE) {
		magnitude_order = -1;
	} else if (left->exponent != right->exponent) {
		if (left->exponent < right->exponent)
			magnitude_order = -1;
		else
			magnitude_order = 1;
	} else if (left->significand_high != right->significand_high) {
		if (left->significand_high < right->significand_high)
			magnitude_order = -1;
		else
			magnitude_order = 1;
	} else if (left->significand_low != right->significand_low) {
		if (left->significand_low < right->significand_low)
			magnitude_order = -1;
		else
			magnitude_order = 1;
	}

	/* Among negative values the larger magnitude is the smaller value. */
	if (left_sign < 0)
		magnitude_order = -magnitude_order;

	/* Succeeded: the order of the values. */
	return magnitude_order;
}

/*
 * Writes the little-endian object bytes of value in format.
 */
void
zc_fp_encode(
	const struct zc_fp *value,
	enum zc_fp_format format,
	unsigned char bytes[16])
{
	const struct fp_format_info *info;
	struct zc_fp rounded;

	/* A value the format cannot hold exactly is rounded first (the status is dropped). */
	info = format_info(format);
	rounded = *value;
	zc_fp_round(&rounded, format);

	/* Every byte past the format's own bytes is zero. */
	memset(bytes, 0, 16);

	/* The x87 format stores its integer bit; the others hide it. */
	if (info->explicit_integer_bit)
		encode_x87(&rounded, bytes);
	else
		encode_binary(&rounded, info, bytes);
}

/*
 * Reads the object bytes of a value in format.
 */
void
zc_fp_decode(
	const unsigned char bytes[16],
	enum zc_fp_format format,
	struct zc_fp *value)
{
	const struct fp_format_info *info;

	/* The x87 format stores its integer bit; the others hide it. */
	info = format_info(format);
	if (info->explicit_integer_bit)
		decode_x87(bytes, value);
	else
		decode_binary(bytes, info, value);
}

/*
 * Returns the object size of format in bytes: 4, 8, 10 or 16.
 */
unsigned
zc_fp_format_size(
	enum zc_fp_format format)
{
	const struct fp_format_info *info;

	/* The size is a column of the format table. */
	info = format_info(format);

	/* Succeeded: the object size. */
	return info->size;
}

/* Returns the parameters of format. */
static const struct fp_format_info *
format_info(
	enum zc_fp_format format)
{
	/* A format outside the enumeration is a caller's bug. */
	if ((unsigned)format >= ZC_COUNTOF(format_table))
		zc_internal_error(__FILE__, __LINE__, "unknown floating-point format");

	/* Succeeded: the row of the table. */
	return &format_table[(unsigned)format];
}

/*
 * Rounds an exact value to the format, to nearest with ties to even, and
 * reports what the rounding did.
 *
 * The exact value is significand * 2^(exponent - 255) (the significand is 256
 * bits with its top bit set, so exponent is the weight of the leading bit),
 * plus a fraction of the last bit when sticky is nonzero.
 */
static unsigned
round_to_format(
	int negative,
	int32_t exponent,
	const struct fp_wide *significand,
	int sticky,
	enum zc_fp_format format,
	struct zc_fp *result)
{
	const struct fp_format_info *info;
	struct fp_wide work;
	int64_t kept_bits;
	int64_t bit_length;
	unsigned status;
	unsigned drop;
	int round_bit;
	int lower_sticky;
	int ignored_sticky;
	int round_up;
	int inexact;
	int significand_zero;
	int lower_zero;
	int32_t result_exponent;

	info = format_info(format);
	status = ZC_FP_EXACT;

	/* An exact zero has nothing to round. */
	significand_zero = wide_is_zero(significand);
	if (significand_zero) {
		fp_set_zero(result, negative);
		return ZC_FP_EXACT;
	}

	/* A leading bit above the largest exponent is beyond the largest finite value even before rounding. */
	if (exponent > info->emax) {
		fp_set_infinite(result, negative);
		return ZC_FP_OVERFLOW | ZC_FP_INEXACT;
	}

	/*
	 * How many leading bits survive.  A normal value keeps the precision; a
	 * subnormal value (exponent below emin) has fixed spacing 2^(emin - p + 1),
	 * so each step below emin costs one bit.
	 */
	if (exponent >= info->emin)
		kept_bits = (int64_t)info->precision;
	else
		kept_bits = (int64_t)info->precision - ((int64_t)info->emin - (int64_t)exponent);

	/* Less than half of the smallest subnormal remains: the value rounds to zero. */
	if (kept_bits < 0) {
		fp_set_zero(result, negative);
		return ZC_FP_INEXACT | ZC_FP_UNDERFLOW;
	}

	/*
	 * No bit survives and the leading bit is the rounding bit: the value is
	 * in [half, 1) of the smallest subnormal.  More than half rounds up to the
	 * smallest subnormal; exactly half is a tie, and the even neighbor is zero.
	 */
	if (kept_bits == 0) {
		work = *significand;
		work.word[3] = work.word[3] & ~FP_TOP_BIT;
		lower_zero = wide_is_zero(&work);
		if (!lower_zero || sticky) {
			result->kind = ZC_FP_FINITE;
			result->negative = negative;
			result->exponent = info->emin - (int32_t)info->precision + 1;
			result->significand_high = FP_TOP_BIT;
			result->significand_low = 0;
		} else {
			fp_set_zero(result, negative);
		}
		return ZC_FP_INEXACT | ZC_FP_UNDERFLOW;
	}

	/*
	 * Separates the kept bits, the rounding bit (the first dropped bit) and
	 * the sticky remainder: shifting right by all but one dropped bit leaves
	 * the rounding bit as bit 0.
	 */
	work = *significand;
	drop = (unsigned)(256 - kept_bits);
	lower_sticky = 0;
	if (sticky)
		lower_sticky = 1;
	wide_shift_right_sticky(&work, drop - 1, &lower_sticky);
	round_bit = (int)(work.word[0] & 1);
	ignored_sticky = 0;
	wide_shift_right_sticky(&work, 1, &ignored_sticky);

	/* Ties go to the even neighbor: round up when past half, or at half with an odd last kept bit. */
	round_up = 0;
	if (round_bit) {
		if (lower_sticky)
			round_up = 1;
		else if ((work.word[0] & 1) != 0)
			round_up = 1;
	}

	/* Anything dropped makes the result inexact. */
	inexact = 0;
	if (round_bit || lower_sticky)
		inexact = 1;

	/* Rounds up by adding one to the kept bits, which may carry into a new leading bit. */
	result_exponent = exponent;
	if (round_up) {
		work.word[0] = work.word[0] + 1;
		if (work.word[0] == 0)
			work.word[1] = work.word[1] + 1;

		/* The kept bits were all ones: the value is now 2^kept_bits, one bit longer; renormalize one place up. */
		bit_length = 256 - (int64_t)wide_leading_zeros(&work);
		if (bit_length > kept_bits) {
			wide_shift_right_sticky(&work, 1, &ignored_sticky);
			result_exponent = result_exponent + 1;
		}
	}

	/* A rounded-up value past the largest exponent overflows. */
	if (result_exponent > info->emax) {
		fp_set_infinite(result, negative);
		return ZC_FP_OVERFLOW | ZC_FP_INEXACT;
	}

	/* Reports a lost bit, and a lost bit below the normal range as underflow. */
	if (inexact) {
		status = status | ZC_FP_INEXACT;
		if (exponent < info->emin)
			status = status | ZC_FP_UNDERFLOW;
	}

	/* Puts the kept bits at the top of the 128-bit significand. */
	wide_shift_left(&work, (unsigned)(128 - kept_bits));
	result->kind = ZC_FP_FINITE;
	result->negative = negative;
	result->exponent = result_exponent;
	result->significand_high = work.word[1];
	result->significand_low = work.word[0];

	/* Succeeded: the rounded value and the status. */
	return status;
}

/* Puts the 128-bit significand of value into the top of 256 bits. */
static void
wide_from_fp(
	const struct zc_fp *value,
	struct fp_wide *wide)
{
	/* The low 128 bits are empty; the significand fills the high 128. */
	wide->word[0] = 0;
	wide->word[1] = 0;
	wide->word[2] = value->significand_low;
	wide->word[3] = value->significand_high;
}

/* Shifts right by count bits, or'ing every bit that falls off into *sticky. */
static void
wide_shift_right_sticky(
	struct fp_wide *value,
	unsigned count,
	int *sticky)
{
	unsigned word_shift;
	unsigned bit_shift;
	unsigned index;
	unsigned source;
	uint64_t low_part;
	uint64_t high_part;
	int all_zero;

	/* Nothing moves. */
	if (count == 0)
		return;

	/* Shifting out every bit leaves zero and a sticky bit if anything was set. */
	if (count >= 256) {
		all_zero = wide_is_zero(value);
		if (!all_zero)
			*sticky = 1;
		memset(value, 0, sizeof(*value));
		return;
	}

	/* Whole words that fall off entirely. */
	word_shift = count / 64;
	bit_shift = count % 64;
	for (index = 0; index < word_shift; index++) {
		if (value->word[index] != 0)
			*sticky = 1;
	}

	/* The low bits of the first surviving word that fall off. */
	if (bit_shift != 0 && (value->word[word_shift] & (((uint64_t)1 << bit_shift) - 1)) != 0)
		*sticky = 1;

	/* Moves the words down, combining the two source words of each destination word. */
	for (index = 0; index < 4; index++) {
		source = index + word_shift;
		low_part = 0;
		high_part = 0;
		if (source < 4)
			low_part = value->word[source];
		if (source + 1 < 4)
			high_part = value->word[source + 1];
		if (bit_shift == 0)
			value->word[index] = low_part;
		else
			value->word[index] = (low_part >> bit_shift) | (high_part << (64 - bit_shift));
	}
}

/* Shifts left by count bits (zero when count is 256 or more). */
static void
wide_shift_left(
	struct fp_wide *value,
	unsigned count)
{
	unsigned word_shift;
	unsigned bit_shift;
	int index;
	int source;
	uint64_t high_part;
	uint64_t low_part;

	/* Nothing moves. */
	if (count == 0)
		return;

	/* Shifting out every bit leaves zero. */
	if (count >= 256) {
		memset(value, 0, sizeof(*value));
		return;
	}

	/* Moves the words up from the top, combining the two source words of each destination word. */
	word_shift = count / 64;
	bit_shift = count % 64;
	for (index = 3; index >= 0; index--) {
		source = index - (int)word_shift;
		high_part = 0;
		low_part = 0;
		if (source >= 0)
			high_part = value->word[source];
		if (source - 1 >= 0)
			low_part = value->word[source - 1];
		if (bit_shift == 0)
			value->word[index] = high_part;
		else
			value->word[index] = (high_part << bit_shift) | (low_part >> (64 - bit_shift));
	}
}

/* Adds two 256-bit values and returns the carry out. */
static int
wide_add(
	struct fp_wide *result,
	const struct fp_wide *left,
	const struct fp_wide *right)
{
	unsigned index;
	uint64_t partial;
	uint64_t sum;
	int carry;
	int carry_in;

	/* Adds word by word from the least significant, carrying. */
	carry = 0;
	for (index = 0; index < 4; index++) {
		carry_in = carry;
		partial = left->word[index] + (uint64_t)carry_in;
		carry = 0;
		if (partial < left->word[index])
			carry = 1;
		sum = partial + right->word[index];
		if (sum < partial)
			carry = 1;
		result->word[index] = sum;
	}

	/* Succeeded: the carry out of the top word. */
	return carry;
}

/* Subtracts right from left (left >= right) into result. */
static void
wide_sub(
	struct fp_wide *result,
	const struct fp_wide *left,
	const struct fp_wide *right)
{
	unsigned index;
	uint64_t partial;
	uint64_t difference;
	int borrow;
	int borrow_in;

	/* Subtracts word by word from the least significant, borrowing. */
	borrow = 0;
	for (index = 0; index < 4; index++) {
		borrow_in = borrow;
		partial = left->word[index] - (uint64_t)borrow_in;
		borrow = 0;
		if (left->word[index] < (uint64_t)borrow_in)
			borrow = 1;
		difference = partial - right->word[index];
		if (partial < right->word[index])
			borrow = 1;
		result->word[index] = difference;
	}
}

/* Compares two 256-bit values: -1, 0 or 1. */
static int
wide_compare(
	const struct fp_wide *left,
	const struct fp_wide *right)
{
	int index;

	/* Compares from the most significant word down; the first difference decides. */
	for (index = 3; index >= 0; index--) {
		if (left->word[index] < right->word[index])
			return -1;
		if (left->word[index] > right->word[index])
			return 1;
	}

	/* Succeeded: the values are equal. */
	return 0;
}

/* Counts the zero bits above the leading one (256 for zero). */
static unsigned
wide_leading_zeros(
	const struct fp_wide *value)
{
	int index;
	unsigned count;

	/* Counts the empty top words, then the zeros of the first nonempty one. */
	count = 0;
	for (index = 3; index >= 0; index--) {
		if (value->word[index] != 0)
			return count + word_leading_zeros(value->word[index]);
		count = count + 64;
	}

	/* Succeeded: no bit is set. */
	return count;
}

/* Multiplies the 128-bit significands of two values into a 256-bit product. */
static void
wide_mul_128(
	const struct zc_fp *left,
	const struct zc_fp *right,
	struct fp_wide *product)
{
	struct fp_wide partial;
	uint64_t high;
	uint64_t low;

	/* The low-low product fills the low 128 bits. */
	memset(product, 0, sizeof(*product));
	mul_64_to_128(left->significand_low, right->significand_low, &high, &low);
	product->word[0] = low;
	product->word[1] = high;

	/* The two cross products are worth 2^64. */
	memset(&partial, 0, sizeof(partial));
	mul_64_to_128(left->significand_low, right->significand_high, &high, &low);
	partial.word[1] = low;
	partial.word[2] = high;
	wide_add(product, product, &partial);
	memset(&partial, 0, sizeof(partial));
	mul_64_to_128(left->significand_high, right->significand_low, &high, &low);
	partial.word[1] = low;
	partial.word[2] = high;
	wide_add(product, product, &partial);

	/* The high-high product is worth 2^128. */
	memset(&partial, 0, sizeof(partial));
	mul_64_to_128(left->significand_high, right->significand_high, &high, &low);
	partial.word[2] = low;
	partial.word[3] = high;
	wide_add(product, product, &partial);
}

/*
 * Decides the result of an operation with a NaN, an infinity or a zero among
 * its operands; returns the status, or FP_NOT_SPECIAL when both operands are
 * finite and nonzero (and, for division, the divisor is not zero).
 *
 * Addition of a zero and a finite value stores the finite value unrounded;
 * the caller rounds a finite result.
 */
static unsigned
special_result(
	const struct zc_fp *left,
	const struct zc_fp *right,
	int op,
	struct zc_fp *result)
{
	int negative;
	int both_negative;

	/* The first NaN operand is the result, quiet, without raising invalid. */
	if (left->kind == ZC_FP_NAN || right->kind == ZC_FP_NAN) {
		if (left->kind == ZC_FP_NAN)
			*result = *left;
		else
			*result = *right;

		result->exponent = 0;
		return ZC_FP_EXACT;
	}

	/* The sign of a product or quotient is the exclusive or of the signs. */
	negative = 0;
	if (left->negative != right->negative)
		negative = 1;

	/* Addition: infinities, zeros. */
	if (op == FP_OP_ADD) {
		if (left->kind == ZC_FP_INFINITE && right->kind == ZC_FP_INFINITE) {
			/* Infinities of opposite sign have no sum. */
			if (left->negative != right->negative) {
				fp_set_nan(result);
				return ZC_FP_INVALID;
			}
			fp_set_infinite(result, left->negative);
			return ZC_FP_EXACT;
		}
		if (left->kind == ZC_FP_INFINITE) {
			fp_set_infinite(result, left->negative);
			return ZC_FP_EXACT;
		}
		if (right->kind == ZC_FP_INFINITE) {
			fp_set_infinite(result, right->negative);
			return ZC_FP_EXACT;
		}
		if (left->kind == ZC_FP_ZERO && right->kind == ZC_FP_ZERO) {
			/* Round to nearest: the sum of two zeros is negative only when both are. */
			both_negative = 0;
			if (left->negative && right->negative)
				both_negative = 1;
			fp_set_zero(result, both_negative);
			return ZC_FP_EXACT;
		}
		if (left->kind == ZC_FP_ZERO) {
			*result = *right;
			return ZC_FP_EXACT;
		}
		if (right->kind == ZC_FP_ZERO) {
			*result = *left;
			return ZC_FP_EXACT;
		}
		return FP_NOT_SPECIAL;
	}

	/* Multiplication: an infinity times a zero has no product. */
	if (op == FP_OP_MUL) {
		if (left->kind == ZC_FP_INFINITE && right->kind == ZC_FP_ZERO) {
			fp_set_nan(result);
			return ZC_FP_INVALID;
		}
		if (left->kind == ZC_FP_ZERO && right->kind == ZC_FP_INFINITE) {
			fp_set_nan(result);
			return ZC_FP_INVALID;
		}
		if (left->kind == ZC_FP_INFINITE || right->kind == ZC_FP_INFINITE) {
			fp_set_infinite(result, negative);
			return ZC_FP_EXACT;
		}
		if (left->kind == ZC_FP_ZERO || right->kind == ZC_FP_ZERO) {
			fp_set_zero(result, negative);
			return ZC_FP_EXACT;
		}
		return FP_NOT_SPECIAL;
	}

	/* Division: an infinity over an infinity and a zero over a zero have no quotient. */
	if (left->kind == ZC_FP_INFINITE && right->kind == ZC_FP_INFINITE) {
		fp_set_nan(result);
		return ZC_FP_INVALID;
	}
	if (left->kind == ZC_FP_ZERO && right->kind == ZC_FP_ZERO) {
		fp_set_nan(result);
		return ZC_FP_INVALID;
	}

	/* An infinity over anything else stays infinite. */
	if (left->kind == ZC_FP_INFINITE) {
		fp_set_infinite(result, negative);
		return ZC_FP_EXACT;
	}

	/* Anything over an infinity, and a zero over anything, is zero. */
	if (right->kind == ZC_FP_INFINITE || left->kind == ZC_FP_ZERO) {
		fp_set_zero(result, negative);
		return ZC_FP_EXACT;
	}

	/* A finite nonzero value over zero is a signed infinity, reported as OVERFLOW. */
	if (right->kind == ZC_FP_ZERO) {
		fp_set_infinite(result, negative);
		return ZC_FP_OVERFLOW;
	}

	/* Succeeded: ordinary operands. */
	return FP_NOT_SPECIAL;
}

/* Makes an empty big integer (zero). */
static void
big_init(
	struct fp_big *big)
{
	/* No storage until the first limb is needed. */
	big->limb = NULL;
	big->count = 0;
	big->capacity = 0;
}

/* Releases the storage of a big integer. */
static void
big_free(
	struct fp_big *big)
{
	/* Frees the limbs and leaves the value zero. */
	free(big->limb);
	big->limb = NULL;
	big->count = 0;
	big->capacity = 0;
}

/* Replaces big by big * factor + addend. */
static void
big_mul_small(
	struct fp_big *big,
	uint32_t factor,
	uint32_t addend)
{
	size_t index;
	uint64_t carry;
	uint64_t product;

	/* Multiplies limb by limb, carrying into the next. */
	carry = (uint64_t)addend;
	for (index = 0; index < big->count; index++) {
		product = (uint64_t)big->limb[index] * (uint64_t)factor + carry;
		big->limb[index] = (uint32_t)(product & 0xffffffffUL);
		carry = product >> 32;
	}

	/* A carry out of the top limb makes one more limb. */
	if (carry != 0) {
		big_reserve(big, big->count + 1);
		big->limb[big->count] = (uint32_t)carry;
		big->count = big->count + 1;
	}

	/* A zero factor can leave empty top limbs. */
	big_trim(big);
}

/* Replaces big by big * 10^power. */
static void
big_mul_pow10(
	struct fp_big *big,
	unsigned long power)
{
	/* Multiplies by 10^9, the largest power that fits a limb, while the power allows. */
	while (power >= 9) {
		big_mul_small(big, pow10_table[9], 0);
		power = power - 9;
	}

	/* Multiplies by the last 10^power with power below 9. */
	if (power > 0)
		big_mul_small(big, pow10_table[power], 0);
}

/* Replaces big by big * 2^power. */
static void
big_mul_pow2(
	struct fp_big *big,
	unsigned long power)
{
	size_t word_shift;
	unsigned bit_shift;
	size_t new_count;
	size_t index;
	size_t source;
	uint32_t high_part;
	uint32_t low_part;

	/* Zero stays zero, and a shift by nothing changes nothing. */
	if (big->count == 0 || power == 0)
		return;

	/* The shift moves whole limbs and then bits within limbs, growing the number. */
	word_shift = (size_t)(power / 32);
	bit_shift = (unsigned)(power % 32);
	new_count = big->count + word_shift + 1;
	big_reserve(big, new_count);

	/* Fills each destination limb from the top, combining the two source limbs that land in it. */
	for (index = new_count; index > 0; index--) {
		source = index - 1;
		high_part = 0;
		low_part = 0;
		if (source >= word_shift && source - word_shift < big->count)
			high_part = big->limb[source - word_shift];
		if (source >= word_shift + 1 && source - word_shift - 1 < big->count)
			low_part = big->limb[source - word_shift - 1];
		if (bit_shift == 0)
			big->limb[source] = high_part;
		else
			big->limb[source] = (uint32_t)(((uint64_t)high_part << bit_shift) | ((uint64_t)low_part >> (32 - bit_shift))) & 0xffffffffUL;
	}

	/* The number now occupies the new count of limbs, the top of which may be empty. */
	big->count = new_count;
	big_trim(big);
}

/* Compares two big integers: -1, 0 or 1. */
static int
big_compare(
	const struct fp_big *left,
	const struct fp_big *right)
{
	size_t index;

	/* The number with more limbs is larger (there are no leading zero limbs). */
	if (left->count < right->count)
		return -1;
	if (left->count > right->count)
		return 1;

	/* Same length: the first differing limb from the top decides. */
	for (index = left->count; index > 0; index--) {
		if (left->limb[index - 1] < right->limb[index - 1])
			return -1;
		if (left->limb[index - 1] > right->limb[index - 1])
			return 1;
	}

	/* Succeeded: equal. */
	return 0;
}

/* Replaces left by left - right (left >= right). */
static void
big_sub(
	struct fp_big *left,
	const struct fp_big *right)
{
	size_t index;
	uint64_t subtrahend;
	uint64_t minuend;
	uint64_t borrow;
	uint64_t difference;

	/* Subtracts limb by limb, borrowing from the next. */
	borrow = 0;
	for (index = 0; index < left->count; index++) {
		minuend = (uint64_t)left->limb[index];
		subtrahend = borrow;
		if (index < right->count)
			subtrahend = subtrahend + (uint64_t)right->limb[index];
		borrow = 0;
		if (minuend < subtrahend) {
			minuend = minuend + ((uint64_t)1 << 32);
			borrow = 1;
		}
		difference = minuend - subtrahend;
		left->limb[index] = (uint32_t)difference;
	}

	/* The top limbs may have cancelled. */
	big_trim(left);
}

/* Returns the number of bits of the value (0 for zero). */
static unsigned long
big_bit_length(
	const struct fp_big *big)
{
	unsigned long bits;
	uint32_t top;

	/* Zero has no bits. */
	if (big->count == 0)
		return 0;

	/* The full limbs below the top, and the significant bits of the top one. */
	bits = (unsigned long)(big->count - 1) * 32;
	top = big->limb[big->count - 1];
	while (top != 0) {
		bits = bits + 1;
		top = top >> 1;
	}

	/* Succeeded: the length in bits. */
	return bits;
}

/* Tells whether the value is zero. */
static int
big_is_zero(
	const struct fp_big *big)
{
	/* No limb in use means zero. */
	if (big->count == 0)
		return 1;

	/* Succeeded: a nonzero value has a top limb. */
	return 0;
}

/* Extracts the highest 256 bits of the value (left-aligned) and a sticky bit for the rest. */
static void
big_top_bits(
	const struct fp_big *big,
	struct fp_wide *top,
	int *sticky)
{
	unsigned long bit_length;
	unsigned long dropped;
	unsigned long position;
	unsigned long limb_index;
	unsigned index;
	unsigned bit_in_limb;
	unsigned bit_in_word;
	int bit_set;

	/* Starts with empty bits and no remainder. */
	memset(top, 0, sizeof(*top));
	*sticky = 0;
	bit_length = big_bit_length(big);
	if (bit_length == 0)
		return;

	/* Copies the leading 256 bits (fewer if the value is shorter), leading bit to bit 255. */
	for (index = 0; index < 256; index++) {
		if (bit_length < (unsigned long)index + 1)
			break;
		position = bit_length - 1 - (unsigned long)index;
		bit_set = big_get_bit(big, position);
		if (bit_set) {
			bit_in_word = 255 - index;
			top->word[bit_in_word / 64] = top->word[bit_in_word / 64] | ((uint64_t)1 << (bit_in_word % 64));
		}
	}

	/* Bits below the 256 that were copied are summarized by the sticky bit. */
	if (bit_length > 256) {
		dropped = bit_length - 256;
		for (limb_index = 0; limb_index < dropped / 32; limb_index++) {
			if (big->limb[limb_index] != 0)
				*sticky = 1;
		}
		bit_in_limb = (unsigned)(dropped % 32);
		if (bit_in_limb != 0 && (big->limb[dropped / 32] & (((uint32_t)1 << bit_in_limb) - 1)) != 0)
			*sticky = 1;
	}
}

/*
 * Reads the digits of a decimal floating constant into a big integer.
 *
 * text is digits, an optional '.', digits and an optional signed exponent.
 * The first ZC_FP_MAX_DIGITS significant digits go into digits exactly;
 * later digits only count (and a nonzero later digit becomes one final
 * digit 1 so the rounding sees "more than the digits shown").  exponent10
 * is set so that the value is digits * 10^exponent10.
 */
static unsigned
parse_decimal_parts(
	const char *text,
	size_t length,
	struct fp_big *digits,
	long *exponent10,
	int *any_nonzero)
{
	size_t index;
	size_t significant_count;
	size_t dropped_count;
	unsigned long fraction_digits;
	unsigned long exponent_value;
	uint32_t chunk;
	unsigned chunk_length;
	int dropped_nonzero;
	int in_fraction;
	int seen_digit;
	int exponent_negative;
	int seen_exponent_digit;
	long signed_exponent;
	char character;

	/* Nothing read yet. */
	significant_count = 0;
	dropped_count = 0;
	fraction_digits = 0;
	chunk = 0;
	chunk_length = 0;
	dropped_nonzero = 0;
	in_fraction = 0;
	seen_digit = 0;
	*any_nonzero = 0;
	index = 0;

	/* Reads the mantissa: digits with at most one point, up to an exponent letter. */
	while (index < length) {
		character = text[index];
		if (character == 'e' || character == 'E')
			break;
		if (character == '.') {
			if (in_fraction)
				return ZC_FP_INVALID;
			in_fraction = 1;
			index++;
			continue;
		}
		if (character < '0' || character > '9')
			return ZC_FP_INVALID;

		/* A digit; digits after the point shift the exponent. */
		seen_digit = 1;
		if (in_fraction)
			fraction_digits++;
		index++;

		/* Leading zeros add nothing to the integer. */
		if (significant_count == 0 && character == '0')
			continue;

		/* Past the exact digit limit, digits are only counted and checked for nonzero. */
		if (significant_count >= ZC_FP_MAX_DIGITS) {
			dropped_count++;
			if (character != '0')
				dropped_nonzero = 1;
			continue;
		}

		/* Folds the digit into a chunk of up to nine, and the chunk into the big integer when full. */
		chunk = chunk * 10 + (uint32_t)(character - '0');
		chunk_length++;
		significant_count++;
		if (character != '0')
			*any_nonzero = 1;
		if (chunk_length == 9) {
			big_append_chunk(digits, chunk, chunk_length);
			chunk = 0;
			chunk_length = 0;
		}
	}

	/* A constant needs at least one digit in its mantissa. */
	if (!seen_digit)
		return ZC_FP_INVALID;

	/* Folds the last partial chunk in. */
	if (chunk_length > 0)
		big_append_chunk(digits, chunk, chunk_length);

	/* The optional exponent: a letter, an optional sign and at least one digit, saturating at 10^9. */
	signed_exponent = 0;
	if (index < length) {
		index++;
		exponent_negative = 0;
		if (index < length && (text[index] == '+' || text[index] == '-')) {
			if (text[index] == '-')
				exponent_negative = 1;
			index++;
		}
		seen_exponent_digit = 0;
		exponent_value = 0;
		while (index < length) {
			character = text[index];
			if (character < '0' || character > '9')
				return ZC_FP_INVALID;
			seen_exponent_digit = 1;
			if (exponent_value >= 100000000UL)
				exponent_value = 1000000000UL;
			else
				exponent_value = exponent_value * 10 + (unsigned long)(character - '0');
			index++;
		}
		if (!seen_exponent_digit)
			return ZC_FP_INVALID;
		signed_exponent = (long)exponent_value;
		if (exponent_negative)
			signed_exponent = -signed_exponent;
	}

	/*
	 * Combines the exponent: the digits after the point divide by ten each,
	 * the digits dropped from the end multiply by ten each, and a dropped
	 * nonzero tail becomes one extra digit 1 (which takes one factor of ten
	 * back).
	 */
	*exponent10 = signed_exponent - (long)fraction_digits + (long)dropped_count;
	if (dropped_nonzero) {
		big_mul_small(digits, 10, 1);
		*exponent10 = *exponent10 - 1;
	}

	/* Succeeded: well-formed text. */
	return 0;
}

/* Makes result a zero of the given sign. */
static void
fp_set_zero(
	struct zc_fp *result,
	int negative)
{
	/* A zero carries only its sign. */
	memset(result, 0, sizeof(*result));
	result->kind = ZC_FP_ZERO;
	result->negative = negative;
}

/* Makes result an infinity of the given sign. */
static void
fp_set_infinite(
	struct zc_fp *result,
	int negative)
{
	/* An infinity carries only its sign. */
	memset(result, 0, sizeof(*result));
	result->kind = ZC_FP_INFINITE;
	result->negative = negative;
}

/* Makes result the quiet NaN. */
static void
fp_set_nan(
	struct zc_fp *result)
{
	/* A NaN carries nothing, not even a sign. */
	memset(result, 0, sizeof(*result));
	result->kind = ZC_FP_NAN;
}

/* Returns the number of payload bits below the quiet bit of a NaN of format. */
static unsigned
nan_payload_width(
	enum zc_fp_format format)
{
	const struct fp_format_info *info;

	/* The x87 format stores its integer bit, which leaves 62 bits below the quiet bit. */
	info = format_info(format);
	if (info->explicit_integer_bit != 0)
		return info->fraction_bits - 2;

	/* The other formats have the quiet bit at the top of the fraction. */
	return info->fraction_bits - 1;
}

/* Stores a right-aligned payload of width bits as the NaN's left-aligned one; bits above the width are dropped. */
static void
nan_payload_store(
	struct zc_fp *value,
	uint64_t high,
	uint64_t low,
	unsigned width)
{
	struct fp_wide wide;

	/* Shifts the payload's top bit to bit 127; anything above it moves into the upper words. */
	memset(&wide, 0, sizeof(wide));
	wide.word[0] = low;
	wide.word[1] = high;
	wide_shift_left(&wide, 128 - width);
	value->significand_high = wide.word[1];
	value->significand_low = wide.word[0];
}

/* Returns the upper width bits of a NaN's left-aligned payload, right-aligned. */
static void
nan_payload_load(
	const struct zc_fp *value,
	unsigned width,
	uint64_t *high,
	uint64_t *low)
{
	struct fp_wide wide;
	int ignored_sticky;

	/* Shifts the bits that the width holds down to bit 0. */
	memset(&wide, 0, sizeof(wide));
	wide.word[0] = value->significand_low;
	wide.word[1] = value->significand_high;
	ignored_sticky = 0;
	wide_shift_right_sticky(&wide, 128 - width, &ignored_sticky);
	*high = wide.word[1];
	*low = wide.word[0];
}

/* Counts the zero bits above the leading one of a 64-bit word (64 for zero). */
static unsigned
word_leading_zeros(
	uint64_t word)
{
	unsigned count;

	/* Shifts the word up until its top bit is set. */
	count = 0;
	while (count < 64 && (word & FP_TOP_BIT) == 0) {
		word = word << 1;
		count++;
	}

	/* Succeeded: the number of shifts. */
	return count;
}

/* Multiplies two 64-bit values into a 128-bit product by 32-bit halves. */
static void
mul_64_to_128(
	uint64_t left,
	uint64_t right,
	uint64_t *high,
	uint64_t *low)
{
	uint64_t left_low;
	uint64_t left_high;
	uint64_t right_low;
	uint64_t right_high;
	uint64_t low_low;
	uint64_t low_high;
	uint64_t high_low;
	uint64_t high_high;
	uint64_t middle;

	/* Splits both factors into 32-bit halves. */
	left_low = left & 0xffffffffUL;
	left_high = left >> 32;
	right_low = right & 0xffffffffUL;
	right_high = right >> 32;

	/* The four partial products, each below 2^64. */
	low_low = left_low * right_low;
	low_high = left_low * right_high;
	high_low = left_high * right_low;
	high_high = left_high * right_high;

	/* The column at bit 32 sums three terms below 2^32. */
	middle = (low_low >> 32) + (low_high & 0xffffffffUL) + (high_low & 0xffffffffUL);

	/* Assembles the two halves of the product. */
	*low = (low_low & 0xffffffffUL) | (middle << 32);
	*high = high_high + (low_high >> 32) + (high_low >> 32) + (middle >> 32);
}

/* Tells whether a 256-bit value is zero. */
static int
wide_is_zero(
	const struct fp_wide *value)
{
	unsigned index;

	/* Any nonzero word makes the value nonzero. */
	for (index = 0; index < 4; index++) {
		if (value->word[index] != 0)
			return 0;
	}

	/* Succeeded: every word is zero. */
	return 1;
}

/* Adds two values (not rounded beforehand) and rounds the exact sum to format. */
static unsigned
add_values(
	const struct zc_fp *left,
	const struct zc_fp *right,
	enum zc_fp_format format,
	struct zc_fp *result)
{
	struct fp_wide larger;
	struct fp_wide smaller;
	struct fp_wide sum;
	struct fp_wide one;
	int64_t difference;
	unsigned status;
	unsigned zeros;
	int larger_negative;
	int smaller_negative;
	int32_t larger_exponent;
	int32_t smaller_exponent;
	int result_negative;
	int sticky;
	int ignored_sticky;
	int order;
	int sum_zero;

	/* NaN, infinity and zero operands have fixed results (a finite plus a zero is the finite value, rounded below). */
	status = special_result(left, right, FP_OP_ADD, result);
	if (status != FP_NOT_SPECIAL) {
		if (result->kind == ZC_FP_FINITE)
			status = status | zc_fp_round(result, format);
		return status;
	}

	/* Puts the operand with the larger exponent first (either order when equal). */
	wide_from_fp(left, &larger);
	wide_from_fp(right, &smaller);
	larger_negative = left->negative;
	smaller_negative = right->negative;
	larger_exponent = left->exponent;
	smaller_exponent = right->exponent;
	if (left->exponent < right->exponent) {
		wide_from_fp(right, &larger);
		wide_from_fp(left, &smaller);
		larger_negative = right->negative;
		smaller_negative = left->negative;
		larger_exponent = right->exponent;
		smaller_exponent = left->exponent;
	}

	/* Shifts both down one bit (nothing is lost: the low 128 bits are empty) so bit 255 can take a carry. */
	ignored_sticky = 0;
	wide_shift_right_sticky(&larger, 1, &ignored_sticky);
	wide_shift_right_sticky(&smaller, 1, &ignored_sticky);

	/* Aligns the smaller operand to the larger, collecting the bits that fall off into the sticky bit. */
	difference = (int64_t)larger_exponent - (int64_t)smaller_exponent;
	if (difference > 256)
		difference = 256;
	sticky = 0;
	wide_shift_right_sticky(&smaller, (unsigned)difference, &sticky);

	/* Operands of one sign add. */
	result_negative = larger_negative;
	order = wide_compare(&larger, &smaller);
	if (larger_negative == smaller_negative) {
		wide_add(&sum, &larger, &smaller);
	} else if (order >= 0) {
		/*
		 * Operands of different signs subtract the smaller magnitude.  When
		 * bits fell off, the smaller operand is a little larger than its
		 * shifted value, so one unit of the last place more is taken away and
		 * the sticky bit stands for the remaining fraction of it.
		 */
		wide_sub(&sum, &larger, &smaller);
		if (sticky) {
			memset(&one, 0, sizeof(one));
			one.word[0] = 1;
			wide_sub(&sum, &sum, &one);
		}
	} else {
		/* Only equal exponents reach here: the second operand is the larger magnitude, no bits fell off. */
		wide_sub(&sum, &smaller, &larger);
		result_negative = smaller_negative;
	}

	/* A difference that cancels completely is +0 when rounding to nearest. */
	sum_zero = wide_is_zero(&sum);
	if (sum_zero && !sticky) {
		fp_set_zero(result, 0);
		return ZC_FP_EXACT;
	}

	/*
	 * Normalizes the sum.  Both operands were shifted down one bit, so the
	 * larger operand's leading bit was bit 254; a carry makes the sum's
	 * leading bit bit 255, and cancellation moves it lower.
	 */
	zeros = wide_leading_zeros(&sum);
	wide_shift_left(&sum, zeros);

	/* Rounds the exact sum; its leading bit weighs larger_exponent + 1 - zeros. */
	status = round_to_format(result_negative, larger_exponent + 1 - (int32_t)zeros, &sum, sticky, format, result);

	/* Succeeded: the rounded sum and its status. */
	return status;
}

/* Makes room for at least needed limbs. */
static void
big_reserve(
	struct fp_big *big,
	size_t needed)
{
	size_t new_capacity;

	/* Enough room already. */
	if (needed <= big->capacity)
		return;

	/* Grows by doubling so that repeated appends stay cheap. */
	new_capacity = big->capacity * 2;
	if (new_capacity < needed)
		new_capacity = needed;
	if (new_capacity < 8)
		new_capacity = 8;
	big->limb = zc_xrealloc(big->limb, new_capacity, sizeof(uint32_t));
	big->capacity = new_capacity;
}

/* Drops empty limbs at the top. */
static void
big_trim(
	struct fp_big *big)
{
	/* A number has no leading zero limbs. */
	while (big->count > 0 && big->limb[big->count - 1] == 0)
		big->count = big->count - 1;
}

/* Replaces big by big / 2 (dropping the low bit). */
static void
big_shift_right_one(
	struct fp_big *big)
{
	size_t index;
	uint32_t carry;
	uint32_t next_carry;

	/* Shifts from the top, carrying each limb's low bit down into the limb below. */
	carry = 0;
	for (index = big->count; index > 0; index--) {
		next_carry = big->limb[index - 1] & 1;
		big->limb[index - 1] = (big->limb[index - 1] >> 1) | (carry << 31);
		carry = next_carry;
	}

	/* The top limb may have become empty. */
	big_trim(big);
}

/* Returns bit position of the value (0 is the least significant). */
static int
big_get_bit(
	const struct fp_big *big,
	unsigned long position)
{
	size_t limb_index;

	/* A bit above the top limb is zero. */
	limb_index = (size_t)(position / 32);
	if (limb_index >= big->count)
		return 0;

	/* Succeeded: the bit within its limb. */
	return (int)((big->limb[limb_index] >> (position % 32)) & 1);
}

/* Replaces big by big * 10^length + chunk, appending length decimal digits worth chunk. */
static void
big_append_chunk(
	struct fp_big *big,
	uint32_t chunk,
	unsigned length)
{
	/* Shifts the digits so far up by length places and adds the new ones. */
	big_mul_small(big, pow10_table[length], chunk);
}

/*
 * Converts digits * 10^exponent10 (exponent10 negative) by long division of
 * the digits by a power of ten, and rounds the quotient.
 */
static unsigned
divide_decimal(
	const struct fp_big *digits,
	long exponent10,
	enum zc_fp_format format,
	struct zc_fp *value)
{
	struct fp_big numerator;
	struct fp_big denominator;
	struct fp_big scaled;
	struct fp_wide quotient;
	unsigned long numerator_bits;
	unsigned long denominator_bits;
	unsigned long step;
	unsigned quotient_zeros;
	unsigned status;
	long scale;
	int sticky;
	int order;
	int numerator_zero;
	int32_t exponent;

	/* The numerator is the digits; the denominator is 10^(-exponent10). */
	big_init(&numerator);
	big_init(&denominator);
	big_init(&scaled);
	big_reserve(&numerator, digits->count);
	memcpy(numerator.limb, digits->limb, digits->count * sizeof(uint32_t));
	numerator.count = digits->count;
	big_mul_small(&denominator, 1, 1);
	big_mul_pow10(&denominator, (unsigned long)(-exponent10));

	/*
	 * Scales so that numerator / denominator, a ratio between 2^129 and 2^131,
	 * has 130 or 131 bits: the numerator is multiplied by 2^scale when scale
	 * is positive, the denominator by 2^(-scale) when it is negative.
	 */
	numerator_bits = big_bit_length(&numerator);
	denominator_bits = big_bit_length(&denominator);
	scale = (long)denominator_bits - (long)numerator_bits + 130;
	if (scale > 0)
		big_mul_pow2(&numerator, (unsigned long)scale);
	else if (scale < 0)
		big_mul_pow2(&denominator, (unsigned long)(-scale));

	/* A copy of the denominator times 2^130: the largest multiple the quotient's top bit can take. */
	big_reserve(&scaled, denominator.count);
	memcpy(scaled.limb, denominator.limb, denominator.count * sizeof(uint32_t));
	scaled.count = denominator.count;
	big_mul_pow2(&scaled, 130);

	/* Long division, one quotient bit per step, from bit 130 down to bit 0. */
	memset(&quotient, 0, sizeof(quotient));
	for (step = 0; step < FP_QUOTIENT_BITS; step++) {
		wide_shift_left(&quotient, 1);
		order = big_compare(&numerator, &scaled);
		if (order >= 0) {
			big_sub(&numerator, &scaled);
			quotient.word[0] = quotient.word[0] | 1;
		}
		big_shift_right_one(&scaled);
	}

	/* A nonzero remainder means the bits beyond the quotient are not all zero. */
	sticky = 0;
	numerator_zero = big_is_zero(&numerator);
	if (!numerator_zero)
		sticky = 1;

	/*
	 * The quotient stands for the value times 2^scale.  Its leading bit is
	 * bit (255 - zeros) of the 256-bit holder, so it weighs 255 - zeros -
	 * scale.
	 */
	quotient_zeros = wide_leading_zeros(&quotient);
	exponent = (int32_t)(255 - (long)quotient_zeros - scale);
	wide_shift_left(&quotient, quotient_zeros);

	/* Rounds the quotient. */
	status = round_to_format(0, exponent, &quotient, sticky, format, value);

	/* Releases the working integers. */
	big_free(&numerator);
	big_free(&denominator);
	big_free(&scaled);

	/* Succeeded: the rounded value and the status. */
	return status;
}

/* Writes the object bytes of a binary32, binary64 or binary128 value (already rounded to the format). */
static void
encode_binary(
	const struct zc_fp *value,
	const struct fp_format_info *info,
	unsigned char bytes[16])
{
	struct fp_wide wide;
	uint64_t fraction_low;
	uint64_t fraction_high;
	uint64_t biased;
	uint64_t all_ones;
	uint64_t low;
	uint64_t high;
	uint64_t quiet_bit;
	unsigned fraction_bits;
	unsigned shift;
	int ignored_sticky;
	int sign;

	/* The field widths, the all-ones exponent field of infinity and NaN, and the sign. */
	fraction_bits = info->fraction_bits;
	all_ones = ((uint64_t)1 << info->exponent_bits) - 1;
	sign = 0;
	if (value->negative)
		sign = 1;
	fraction_low = 0;
	fraction_high = 0;
	biased = 0;

	/* Infinity has an all-ones exponent and a zero fraction; NaN preserves its payload and quiet/signaling bit. */
	if (value->kind == ZC_FP_INFINITE) {
		biased = all_ones;
	} else if (value->kind == ZC_FP_NAN) {
		biased = all_ones;
		nan_payload_load(value, fraction_bits - 1, &fraction_high, &fraction_low);
		if (fraction_bits >= 64) {
			quiet_bit = (uint64_t)1 << (fraction_bits - 1 - 64);
			if (value->exponent == 0) {
				fraction_high = fraction_high | quiet_bit;
			} else if (fraction_low == 0 && fraction_high == 0) {
				fraction_high = (uint64_t)1 << (fraction_bits - 2 - 64);
			}
		} else {
			quiet_bit = (uint64_t)1 << (fraction_bits - 1);
			if (value->exponent == 0) {
				fraction_low = fraction_low | quiet_bit;
			} else if (fraction_low == 0) {
				fraction_low = (uint64_t)1 << (fraction_bits - 2);
			}
		}
	} else if (value->kind == ZC_FP_FINITE) {
		/*
		 * The fraction is the significand bits below the leading one for a
		 * normal value; a subnormal value is stored without the leading one,
		 * scaled by the extra exponent below the minimum.
		 */
		shift = 127 - fraction_bits;
		if (value->exponent < info->emin)
			shift = shift + (unsigned)(info->emin - value->exponent);
		wide_from_fp(value, &wide);
		ignored_sticky = 0;
		wide_shift_right_sticky(&wide, 128 + shift, &ignored_sticky);
		fraction_low = wide.word[0];
		fraction_high = wide.word[1];

		/* A normal value's leading bit is the hidden bit, and its exponent field is biased. */
		if (value->exponent >= info->emin) {
			if (fraction_bits >= 64)
				fraction_high = fraction_high & ~((uint64_t)1 << (fraction_bits - 64));
			else
				fraction_low = fraction_low & ~((uint64_t)1 << fraction_bits);
			biased = (uint64_t)((int64_t)value->exponent + (int64_t)info->emax);
		}
	}

	/* The widest format fills a second word; the others fit in one. */
	if (fraction_bits >= 64) {
		low = fraction_low;
		high = fraction_high | (biased << (fraction_bits - 64)) | ((uint64_t)sign << 63);
	} else {
		low = fraction_low | (biased << fraction_bits) | ((uint64_t)sign << (fraction_bits + info->exponent_bits));
		high = 0;
	}

	/* Writes the two words little endian; bytes past the format's size are zero. */
	write_le(bytes, low);
	write_le(bytes + 8, high);
}

/* Writes the 10 object bytes of an x87 extended value (already rounded to the format). */
static void
encode_x87(
	const struct zc_fp *value,
	unsigned char bytes[16])
{
	uint64_t mantissa;
	uint64_t exponent_field;
	uint64_t quiet_bit;
	uint64_t payload_high;
	unsigned below;

	/* The sign is bit 15 of the 16-bit sign-and-exponent word. */
	mantissa = 0;
	exponent_field = 0;

	/* Infinity has the integer bit set and a zero fraction; NaN preserves its payload and quiet/signaling bit. */
	if (value->kind == ZC_FP_INFINITE) {
		exponent_field = 0x7fff;
		mantissa = FP_TOP_BIT;
	} else if (value->kind == ZC_FP_NAN) {
		exponent_field = 0x7fff;
		quiet_bit = (uint64_t)1 << 62;
		nan_payload_load(value, 62, &payload_high, &mantissa);
		if (value->exponent == 0) {
			mantissa = mantissa | FP_TOP_BIT | quiet_bit;
		} else {
			if (mantissa == 0)
				mantissa = (uint64_t)1 << 61;

			mantissa = mantissa | FP_TOP_BIT;
		}
	} else if (value->kind == ZC_FP_FINITE) {
		/* A normal value stores its leading bit as the integer bit; a subnormal one is shifted right with exponent field 0. */
		if (value->exponent >= format_table[ZC_FP_X87_80].emin) {
			exponent_field = (uint64_t)((int64_t)value->exponent + 16383);
			mantissa = value->significand_high;
		} else {
			below = (unsigned)(format_table[ZC_FP_X87_80].emin - value->exponent);
			exponent_field = 0;
			mantissa = 0;
			if (below < 64)
				mantissa = value->significand_high >> below;
		}
	}
	if (value->negative)
		exponent_field = exponent_field | 0x8000;

	/* The mantissa fills bytes 0 to 7 and the sign-and-exponent word bytes 8 and 9. */
	write_le(bytes, mantissa);
	bytes[8] = (unsigned char)(exponent_field & 0xff);
	bytes[9] = (unsigned char)((exponent_field >> 8) & 0xff);
}

/* Reads the object bytes of a binary32, binary64 or binary128 value. */
static void
decode_binary(
	const unsigned char bytes[16],
	const struct fp_format_info *info,
	struct zc_fp *value)
{
	struct fp_wide wide;
	uint64_t low;
	uint64_t high;
	uint64_t fraction_low;
	uint64_t fraction_high;
	uint64_t biased;
	uint64_t all_ones;
	uint64_t quiet_bit;
	unsigned fraction_bits;
	unsigned zeros;
	int sign;
	int32_t exponent;

	/* The object's two words (the narrow formats use only the first). */
	fraction_bits = info->fraction_bits;
	all_ones = ((uint64_t)1 << info->exponent_bits) - 1;
	if (info->size > 8) {
		low = read_le(bytes, 8);
		high = read_le(bytes + 8, 8);
	} else {
		low = read_le(bytes, info->size);
		high = 0;
	}

	/* Splits sign, exponent field and fraction. */
	if (fraction_bits >= 64) {
		sign = (int)(high >> 63);
		biased = (high >> (fraction_bits - 64)) & all_ones;
		fraction_high = high & (((uint64_t)1 << (fraction_bits - 64)) - 1);
		fraction_low = low;
	} else {
		sign = (int)((low >> (fraction_bits + info->exponent_bits)) & 1);
		biased = (low >> fraction_bits) & all_ones;
		fraction_high = 0;
		fraction_low = low & (((uint64_t)1 << fraction_bits) - 1);
	}

	/* An all-ones exponent field is an infinity (zero fraction) or a NaN (sign, quiet bit and payload preserved). */
	if (biased == all_ones) {
		if (fraction_low == 0 && fraction_high == 0) {
			fp_set_infinite(value, sign);
		} else {
			value->kind = ZC_FP_NAN;
			value->negative = sign;
			if (fraction_bits >= 64) {
				quiet_bit = (uint64_t)1 << (fraction_bits - 1 - 64);
				value->exponent = 0;
				if ((fraction_high & quiet_bit) == 0)
					value->exponent = 1;

				nan_payload_store(value, fraction_high & (quiet_bit - 1), fraction_low, fraction_bits - 1);
			} else {
				quiet_bit = (uint64_t)1 << (fraction_bits - 1);
				value->exponent = 0;
				if ((fraction_low & quiet_bit) == 0)
					value->exponent = 1;

				nan_payload_store(value, 0, fraction_low & (quiet_bit - 1), fraction_bits - 1);
			}
		}

		return;
	}

	/* An exponent field of 0 with a zero fraction is a signed zero. */
	if (biased == 0 && fraction_low == 0 && fraction_high == 0) {
		fp_set_zero(value, sign);
		return;
	}

	/* A normal value has the hidden leading one above its fraction. */
	memset(&wide, 0, sizeof(wide));
	wide.word[0] = fraction_low;
	wide.word[1] = fraction_high;
	if (biased != 0) {
		if (fraction_bits >= 64)
			wide.word[1] = wide.word[1] | ((uint64_t)1 << (fraction_bits - 64));
		else
			wide.word[0] = wide.word[0] | ((uint64_t)1 << fraction_bits);
	}

	/* Locates the leading bit; a normal value's weight is the unbiased exponent, a subnormal's follows from the leading bit's place. */
	zeros = wide_leading_zeros(&wide);
	if (biased != 0)
		exponent = (int32_t)((int64_t)biased - (int64_t)info->emax);
	else
		exponent = info->emin - (int32_t)fraction_bits + (int32_t)(255 - zeros);

	/* Moves the leading bit to bit 127 of the 128-bit significand. */
	wide_shift_left(&wide, zeros - 128);
	value->kind = ZC_FP_FINITE;
	value->negative = sign;
	value->exponent = exponent;
	value->significand_high = wide.word[1];
	value->significand_low = wide.word[0];
}

/* Reads the 10 object bytes of an x87 extended value. */
static void
decode_x87(
	const unsigned char bytes[16],
	struct zc_fp *value)
{
	uint64_t mantissa;
	uint64_t sign_and_exponent;
	uint64_t exponent_field;
	uint64_t quiet_bit;
	unsigned zeros;
	int sign;

	/* The 64-bit mantissa and the 16-bit sign-and-exponent word. */
	mantissa = read_le(bytes, 8);
	sign_and_exponent = read_le(bytes + 8, 2);
	sign = (int)((sign_and_exponent >> 15) & 1);
	exponent_field = sign_and_exponent & 0x7fff;

	/* An all-ones exponent field is an infinity (integer bit alone) or a NaN, which includes the unsupported forms. */
	if (exponent_field == 0x7fff) {
		if (mantissa == FP_TOP_BIT) {
			fp_set_infinite(value, sign);
		} else if ((mantissa & FP_TOP_BIT) != 0) {
			quiet_bit = (uint64_t)1 << 62;
			value->kind = ZC_FP_NAN;
			value->negative = sign;
			value->exponent = 0;
			if ((mantissa & quiet_bit) == 0)
				value->exponent = 1;

			nan_payload_store(value, 0, mantissa & (quiet_bit - 1), 62);
		} else {
			fp_set_nan(value);
		}

		return;
	}

	/* An exponent field of 0 and a zero mantissa is a signed zero. */
	if (exponent_field == 0 && mantissa == 0) {
		fp_set_zero(value, sign);
		return;
	}

	/* A nonzero exponent field needs the integer bit set: without it the form is unsupported and read as a NaN. */
	if (exponent_field != 0 && (mantissa & FP_TOP_BIT) == 0) {
		fp_set_nan(value);
		return;
	}

	/*
	 * A normal value's leading bit is the integer bit.  A subnormal value
	 * (exponent field 0) is the mantissa times 2^(emin - 63), normalized.
	 */
	zeros = word_leading_zeros(mantissa);
	value->kind = ZC_FP_FINITE;
	value->negative = sign;
	value->significand_high = mantissa << zeros;
	value->significand_low = 0;
	if (exponent_field != 0)
		value->exponent = (int32_t)((int64_t)exponent_field - 16383);
	else
		value->exponent = format_table[ZC_FP_X87_80].emin - (int32_t)zeros;
}

/* Reads count (at most 8) bytes as a little-endian integer. */
static uint64_t
read_le(
	const unsigned char *bytes,
	unsigned count)
{
	uint64_t value;
	unsigned index;

	/* Builds the value from the most significant byte down. */
	value = 0;
	for (index = count; index > 0; index--)
		value = (value << 8) | (uint64_t)bytes[index - 1];

	/* Succeeded: the integer. */
	return value;
}

/* Writes a 64-bit integer as eight little-endian bytes. */
static void
write_le(
	unsigned char *bytes,
	uint64_t value)
{
	unsigned index;

	/* Stores the least significant byte first. */
	for (index = 0; index < 8; index++)
		bytes[index] = (unsigned char)((value >> (8 * index)) & 0xff);
}

/*
 * Reads the hexadecimal digits and the optional point of a hexadecimal floating constant.
 *
 * The first 64 digits after the leading zeros go into the top of significand,
 * four bits each, and any nonzero digit past them sets *sticky.
 * *significant_digits counts every digit from the first nonzero one, kept or
 * not; *first_bits is the bit length of that first digit; *fraction_digits
 * counts the digits after the point, zeros included.  *end is the index of
 * the first character that is not a digit or the point.  Returns 0, or -1
 * when there is no digit or there are two points.
 */
static int
hex_float_mantissa(
	const char *text,
	size_t length,
	struct fp_wide *significand,
	int *sticky,
	unsigned *significant_digits,
	unsigned *first_bits,
	unsigned *fraction_digits,
	size_t *end)
{
	size_t index;
	unsigned placed;
	unsigned word_index;
	unsigned shift;
	unsigned digit_count;
	int character;
	int digit;
	int seen_point;

	/* Starts with no digit placed, and the exponent expected at the start until the digits say where they end. */
	memset(significand, 0, sizeof(*significand));
	*end = 0;
	placed = 0;
	digit_count = 0;
	seen_point = 0;

	/* Walks the digits and the point, stopping at the first other character. */
	for (index = 0; index < length; index++) {
		character = (unsigned char)text[index];
		if (character == '.') {
			/* A second point cannot belong to the constant. */
			if (seen_point != 0)
				return -1;

			seen_point = 1;
			continue;
		}

		digit = hex_digit_of(character);
		if (digit < 0)
			break;

		digit_count++;
		if (seen_point != 0)
			(*fraction_digits)++;

		/* Zeros before the first nonzero digit change no weight but the fraction count. */
		if (*significant_digits == 0 && digit == 0)
			continue;

		/* The first nonzero digit fixes where the leading bit is. */
		if (*significant_digits == 0) {
			*first_bits = 1;
			if (digit >= 2)
				*first_bits = 2;
			if (digit >= 4)
				*first_bits = 3;
			if (digit >= 8)
				*first_bits = 4;
		}

		(*significant_digits)++;

		/* Keeps the digit when there is room, otherwise only remembers that something nonzero was dropped. */
		if (placed < HEX_DIGITS_KEPT) {
			word_index = 3 - placed / 16;
			shift = 60 - 4 * (placed % 16);
			significand->word[word_index] = significand->word[word_index] | ((uint64_t)digit << shift);
			placed++;
		} else if (digit != 0) {
			*sticky = 1;
		}
	}

	/* A constant needs at least one digit. */
	if (digit_count == 0)
		return -1;

	/* Succeeded: the digits are read. */
	*end = index;
	return 0;
}

/*
 * Reads the binary exponent that ends a hexadecimal floating constant: 'p' or 'P', an optional sign and decimal digits to the end of the text.
 *
 * The value saturates at the limit in either direction.  Returns 0, or -1
 * when the exponent is missing, has no digit or is followed by anything.
 */
static int
hex_float_exponent(
	const char *text,
	size_t length,
	size_t start,
	int64_t *exponent)
{
	size_t index;
	int64_t magnitude;
	int character;
	int negative;
	unsigned digit_count;

	index = start;

	/* The exponent letter is required. */
	if (index >= length)
		return -1;

	character = (unsigned char)text[index];
	if (character != 'p' && character != 'P')
		return -1;

	index++;

	/* An optional sign. */
	negative = 0;
	if (index < length && (text[index] == '+' || text[index] == '-')) {
		if (text[index] == '-')
			negative = 1;

		index++;
	}

	/* Reads the decimal digits, holding the value at the limit once it gets there. */
	magnitude = 0;
	digit_count = 0;
	while (index < length && text[index] >= '0' && text[index] <= '9') {
		if (magnitude < HEX_EXPONENT_LIMIT)
			magnitude = magnitude * 10 + (text[index] - '0');

		if (magnitude > HEX_EXPONENT_LIMIT)
			magnitude = HEX_EXPONENT_LIMIT;

		digit_count++;
		index++;
	}

	/* An exponent needs a digit and nothing may follow it. */
	if (digit_count == 0)
		return -1;

	if (index != length)
		return -1;

	/* Succeeded: the signed exponent. */
	*exponent = magnitude;
	if (negative != 0)
		*exponent = -magnitude;

	return 0;
}

/* Returns the value of a hexadecimal digit, or -1 for any other character. */
static int
hex_digit_of(
	int character)
{
	/* The digits 0 to 9, a to f and A to F. */
	if (character >= '0' && character <= '9')
		return character - '0';
	if (character >= 'a' && character <= 'f')
		return character - 'a' + 10;
	if (character >= 'A' && character <= 'F')
		return character - 'A' + 10;

	/* Any other character is not a digit. */
	return -1;
}
