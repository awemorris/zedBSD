/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Fixed-width two's-complement integer arithmetic for constant folding.
 *
 * Values are held in uint64_t and wrapped to the operation's width.  Signed
 * overflow, division by zero and bad shift counts are reported as statuses
 * (they are undefined in C), with a wrapped result so the front end can
 * diagnose and continue.  No implementation-defined conversion of the host
 * is relied on: signed values are reinterpreted explicitly.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"

/* The sign bit of a 64-bit value: every signed operand is held sign-extended to 64 bits. */
#define NUM_SIGN_BIT ((uint64_t)1 << 63)

/* The low 32 bits of a 64-bit value, for the multiplication by halves. */
#define NUM_LOW_HALF ((uint64_t)0xffffffffUL)

static int64_t to_signed(uint64_t value);
static uint64_t width_mask(unsigned width);
static int signed_add_overflows(uint64_t left, uint64_t right, unsigned width);
static int signed_sub_overflows(uint64_t left, uint64_t right, unsigned width);
static int signed_mul_overflows(uint64_t left, uint64_t right, unsigned width);
static void unsigned_mul_128(uint64_t left, uint64_t right, uint64_t *high, uint64_t *low);
static int digit_value(int character);
static uint64_t magnitude(uint64_t value);
static enum zc_int_status int_divide(enum zc_int_op op, uint64_t left, uint64_t right, unsigned width, int is_signed, uint64_t *value);
static enum zc_int_status int_shift(enum zc_int_op op, uint64_t left, uint64_t right, unsigned width, int is_signed, uint64_t *value);
static struct zc_int128 wide_make(uint64_t high, uint64_t low);
static struct zc_int128 wide_extend(uint64_t low, int is_signed);
static int wide_is_zero(struct zc_int128 value);
static int wide_is_negative(struct zc_int128 value);
static int wide_compare_unsigned(struct zc_int128 left, struct zc_int128 right);
static struct zc_int128 wide_add(struct zc_int128 left, struct zc_int128 right);
static struct zc_int128 wide_sub(struct zc_int128 left, struct zc_int128 right);
static struct zc_int128 wide_negate(struct zc_int128 value);
static struct zc_int128 wide_magnitude(struct zc_int128 value);
static struct zc_int128 wide_shift_left(struct zc_int128 value, unsigned count);
static struct zc_int128 wide_shift_right(struct zc_int128 value, unsigned count);
static void wide_multiply(struct zc_int128 left, struct zc_int128 right, struct zc_int128 *product_high, struct zc_int128 *product_low);
static void wide_divide_unsigned(struct zc_int128 left, struct zc_int128 right, struct zc_int128 *quotient, struct zc_int128 *remainder);
static struct zc_int128 wide_limit(unsigned width, int negative);
static int wide_signed_add_overflows(struct zc_int128 left, struct zc_int128 right, unsigned width);
static int wide_signed_sub_overflows(struct zc_int128 left, struct zc_int128 right, unsigned width);
static int wide_signed_mul_overflows(struct zc_int128 left, struct zc_int128 right, unsigned width);
static enum zc_int_status wide_divide(enum zc_int_op op, struct zc_int128 left, struct zc_int128 right, unsigned width, int is_signed, struct zc_int128 *value);
static enum zc_int_status wide_shift(enum zc_int_op op, struct zc_int128 left, struct zc_int128 right, unsigned width, int is_signed, struct zc_int128 *value);

/*
 * Truncates value to width bits, then sign- or zero-extends it to 64.
 */
uint64_t
zc_int_wrap(
	uint64_t value,
	unsigned width,
	int is_signed)
{
	uint64_t mask;
	uint64_t top_bit;
	uint64_t wrapped;

	/* A width outside 1 to 64 bits is a caller's bug, not an input error. */
	if (width < 1 || width > 64)
		zc_internal_error(__FILE__, __LINE__, "integer width out of range");

	/* Keeps the low width bits. */
	mask = width_mask(width);
	wrapped = value & mask;

	/* An unsigned value is zero-extended, which the mask has already done. */
	if (!is_signed)
		return wrapped;

	/* Copies the sign bit of the width upward when it is set. */
	top_bit = (uint64_t)1 << (width - 1);
	if ((wrapped & top_bit) != 0)
		wrapped = wrapped | ~mask;

	/* Succeeded: the value sign-extended from its width. */
	return wrapped;
}

/*
 * Computes left op right at width bits and stores the wrapped result.
 */
enum zc_int_status
zc_int_binary(
	enum zc_int_op op,
	uint64_t left,
	uint64_t right,
	unsigned width,
	int is_signed,
	uint64_t *result)
{
	enum zc_int_status status;
	uint64_t value;
	uint64_t wrapped_left;
	uint64_t wrapped_right;
	int overflowed;

	/* Operands that are not already wrapped at the width are a caller's bug. */
	wrapped_left = zc_int_wrap(left, width, is_signed);
	wrapped_right = zc_int_wrap(right, width, is_signed);
	if (wrapped_left != left || wrapped_right != right)
		zc_internal_error(__FILE__, __LINE__, "integer operand not wrapped");

	/* Computes the operation; status says whether C leaves it undefined. */
	status = ZC_INT_OK;
	value = 0;
	switch (op) {
	case ZC_INT_ADD:
		/* A sum wraps; a signed sum that leaves the width is undefined. */
		value = zc_int_wrap(left + right, width, is_signed);
		overflowed = 0;
		if (is_signed)
			overflowed = signed_add_overflows(left, right, width);
		if (overflowed)
			status = ZC_INT_OVERFLOW;
		break;
	case ZC_INT_SUB:
		/* A difference wraps; a signed one that leaves the width is undefined. */
		value = zc_int_wrap(left - right, width, is_signed);
		overflowed = 0;
		if (is_signed)
			overflowed = signed_sub_overflows(left, right, width);
		if (overflowed)
			status = ZC_INT_OVERFLOW;
		break;
	case ZC_INT_MUL:
		/* The low 64 bits of the product are right modulo any narrower width. */
		value = zc_int_wrap(left * right, width, is_signed);
		overflowed = 0;
		if (is_signed)
			overflowed = signed_mul_overflows(left, right, width);
		if (overflowed)
			status = ZC_INT_OVERFLOW;
		break;
	case ZC_INT_DIV:
	case ZC_INT_REM:
		/* Division truncates toward zero; the remainder takes the dividend's sign. */
		status = int_divide(op, left, right, width, is_signed, &value);
		break;
	case ZC_INT_AND:
		/* Operands are sign-extended consistently, so the 64-bit operation is right. */
		value = left & right;
		break;
	case ZC_INT_OR:
		/* Same as AND: the bit operation on the extended values. */
		value = left | right;
		break;
	case ZC_INT_XOR:
		/* Same as AND: the bit operation on the extended values. */
		value = left ^ right;
		break;
	case ZC_INT_SHL:
	case ZC_INT_SHR:
		/* Shifts are undefined when the count is not below the width. */
		status = int_shift(op, left, right, width, is_signed, &value);
		break;
	default:
		/* An operation code outside the enumeration is a caller's bug. */
		zc_internal_error(__FILE__, __LINE__, "unknown integer operation");
		break;
	}

	/* Stores the wrapped result even when the operation is undefined, so the caller can diagnose and go on. */
	*result = value;

	/* Reports why the operation is undefined. */
	if (status != ZC_INT_OK)
		return status;

	/* Succeeded: the result is defined. */
	return ZC_INT_OK;
}

/*
 * Compares two 64-bit values as signed or unsigned: -1, 0 or 1.
 */
int
zc_int_compare(
	uint64_t left,
	uint64_t right,
	int is_signed)
{
	int64_t signed_left;
	int64_t signed_right;

	/* Compares the two's-complement readings of the values. */
	if (is_signed) {
		signed_left = to_signed(left);
		signed_right = to_signed(right);
		if (signed_left < signed_right)
			return -1;
		if (signed_left > signed_right)
			return 1;
		return 0;
	}

	/* Compares the plain unsigned values. */
	if (left < right)
		return -1;
	if (left > right)
		return 1;

	/* Succeeded: the values are equal. */
	return 0;
}

/*
 * Truncates value to width bits, then sign- or zero-extends it to 128.
 */
void
zc_int128_wrap(
	struct zc_int128 *value,
	unsigned width,
	int is_signed)
{
	uint64_t high_part;

	/* A width outside 1 to 128 bits is a caller's bug, not an input error. */
	if (width < 1 || width > 128)
		zc_internal_error(__FILE__, __LINE__, "integer width out of range");

	/* A width of 64 bits or less wraps the low half and extends it into the high half. */
	if (width <= 64) {
		value->low = zc_int_wrap(value->low, width, is_signed);
		*value = wide_extend(value->low, is_signed && (value->low & NUM_SIGN_BIT) != 0);
		return;
	}

	/* A wider width keeps the low half and wraps the high half to the bits above 64. */
	high_part = zc_int_wrap(value->high, width - 64, is_signed);
	value->high = high_part;
}

/*
 * Computes left op right at width bits and stores the wrapped result.
 */
enum zc_int_status
zc_int128_binary(
	enum zc_int_op op,
	struct zc_int128 left,
	struct zc_int128 right,
	unsigned width,
	int is_signed,
	struct zc_int128 *result)
{
	enum zc_int_status status;
	struct zc_int128 value;
	struct zc_int128 wrapped_left;
	struct zc_int128 wrapped_right;
	struct zc_int128 high_part;
	struct zc_int128 low_part;
	uint64_t narrow;
	int overflowed;

	/* A width outside 1 to 128 bits is a caller's bug. */
	if (width < 1 || width > 128)
		zc_internal_error(__FILE__, __LINE__, "integer width out of range");

	/* Operands that are not already wrapped at the width are a caller's bug. */
	wrapped_left = left;
	wrapped_right = right;
	zc_int128_wrap(&wrapped_left, width, is_signed);
	zc_int128_wrap(&wrapped_right, width, is_signed);
	if (wrapped_left.low != left.low || wrapped_left.high != left.high)
		zc_internal_error(__FILE__, __LINE__, "integer operand not wrapped");

	if (wrapped_right.low != right.low || wrapped_right.high != right.high)
		zc_internal_error(__FILE__, __LINE__, "integer operand not wrapped");

	/* A width of 64 bits or less is the 64-bit operation, with the high half the extension of the result. */
	if (width <= 64) {
		status = zc_int_binary(op, left.low, right.low, width, is_signed, &narrow);
		*result = wide_extend(narrow, is_signed && (narrow & NUM_SIGN_BIT) != 0);
		return status;
	}

	/* Computes the operation; status says whether C leaves it undefined. */
	status = ZC_INT_OK;
	value = wide_make(0, 0);
	switch (op) {
	case ZC_INT_ADD:
		/* A sum wraps; a signed sum that leaves the width is undefined. */
		value = wide_add(left, right);
		overflowed = 0;
		if (is_signed)
			overflowed = wide_signed_add_overflows(left, right, width);
		if (overflowed)
			status = ZC_INT_OVERFLOW;
		zc_int128_wrap(&value, width, is_signed);
		break;
	case ZC_INT_SUB:
		/* A difference wraps; a signed one that leaves the width is undefined. */
		value = wide_sub(left, right);
		overflowed = 0;
		if (is_signed)
			overflowed = wide_signed_sub_overflows(left, right, width);
		if (overflowed)
			status = ZC_INT_OVERFLOW;
		zc_int128_wrap(&value, width, is_signed);
		break;
	case ZC_INT_MUL:
		/* The low 128 bits of the product are right modulo any narrower width. */
		wide_multiply(left, right, &high_part, &low_part);
		value = low_part;
		overflowed = 0;
		if (is_signed)
			overflowed = wide_signed_mul_overflows(left, right, width);
		if (overflowed)
			status = ZC_INT_OVERFLOW;
		zc_int128_wrap(&value, width, is_signed);
		break;
	case ZC_INT_DIV:
	case ZC_INT_REM:
		/* Division truncates toward zero; the remainder takes the dividend's sign. */
		status = wide_divide(op, left, right, width, is_signed, &value);
		break;
	case ZC_INT_AND:
		/* Operands are extended consistently, so the half-by-half operation is right. */
		value.low = left.low & right.low;
		value.high = left.high & right.high;
		break;
	case ZC_INT_OR:
		/* Same as AND: the bit operation on the extended values. */
		value.low = left.low | right.low;
		value.high = left.high | right.high;
		break;
	case ZC_INT_XOR:
		/* Same as AND: the bit operation on the extended values. */
		value.low = left.low ^ right.low;
		value.high = left.high ^ right.high;
		break;
	case ZC_INT_SHL:
	case ZC_INT_SHR:
		/* Shifts are undefined when the count is not below the width. */
		status = wide_shift(op, left, right, width, is_signed, &value);
		break;
	default:
		/* An operation code outside the enumeration is a caller's bug. */
		zc_internal_error(__FILE__, __LINE__, "unknown integer operation");
		break;
	}

	/* Stores the wrapped result even when the operation is undefined, so the caller can diagnose and go on. */
	*result = value;

	/* Reports why the operation is undefined. */
	if (status != ZC_INT_OK)
		return status;

	/* Succeeded: the result is defined. */
	return ZC_INT_OK;
}

/*
 * Compares two 128-bit values as signed or unsigned: -1, 0 or 1.
 */
int
zc_int128_compare(
	struct zc_int128 left,
	struct zc_int128 right,
	int is_signed)
{
	int left_negative;
	int right_negative;

	/* A signed comparison first separates the values by sign. */
	if (is_signed) {
		left_negative = wide_is_negative(left);
		right_negative = wide_is_negative(right);
		if (left_negative && !right_negative)
			return -1;
		if (!left_negative && right_negative)
			return 1;
	}

	/* Values of one sign order as their bit patterns do. */
	return wide_compare_unsigned(left, right);
}

/*
 * Converts length digits in base 8, 10 or 16 (no prefix, no suffix).
 */
int
zc_int_parse(
	const char *digits,
	size_t length,
	unsigned base,
	uint64_t *value)
{
	size_t index;
	int digit;
	uint64_t accumulated;
	uint64_t limit;

	/* Only the three bases of C integer constants are meaningful. */
	if (base != 8 && base != 10 && base != 16)
		zc_internal_error(__FILE__, __LINE__, "integer base is not 8, 10 or 16");

	/* A constant needs at least one digit. */
	if (length == 0)
		return EINVAL;

	/* Refuses any character that is not a digit of the base, before judging the size. */
	for (index = 0; index < length; index++) {
		digit = digit_value((unsigned char)digits[index]);
		if (digit < 0)
			return EINVAL;
		if ((unsigned)digit >= base)
			return EINVAL;
	}

	/* Accumulates the digits, refusing a value that passes UINT64_MAX. */
	accumulated = 0;
	for (index = 0; index < length; index++) {
		digit = digit_value((unsigned char)digits[index]);

		/* The largest accumulated value that can still take this digit. */
		limit = (UINT64_MAX - (uint64_t)digit) / (uint64_t)base;
		if (accumulated > limit)
			return ERANGE;

		accumulated = accumulated * (uint64_t)base + (uint64_t)digit;
	}

	/* Publishes the value. */
	*value = accumulated;

	/* Succeeded: the digits fit in 64 bits. */
	return 0;
}

/* Two's-complement reinterpretation without implementation-defined conversion. */
static int64_t
to_signed(
	uint64_t value)
{
	/* A value below 2^63 is the same number in both readings. */
	if (value < NUM_SIGN_BIT)
		return (int64_t)value;

	/* A value from 2^63 up is value - 2^64, computed from its complement. */
	return -(int64_t)(~value) - 1;
}

/* Returns a mask of the low width bits. */
static uint64_t
width_mask(
	unsigned width)
{
	/* All 64 bits cannot be made by a shift of 64, which C leaves undefined. */
	if (width >= 64)
		return ~(uint64_t)0;

	/* Succeeded: width ones. */
	return ((uint64_t)1 << width) - 1;
}

/* Tells whether a signed sum leaves the width. */
static int
signed_add_overflows(
	uint64_t left,
	uint64_t right,
	unsigned width)
{
	uint64_t wrapped;

	/* The sum, brought back into the width. */
	wrapped = zc_int_wrap(left + right, width, 1);

	/* Operands of different signs cannot overflow. */
	if (((left ^ right) & NUM_SIGN_BIT) != 0)
		return 0;

	/* Two operands of one sign overflowed when the sum has the other sign. */
	if (((left ^ wrapped) & NUM_SIGN_BIT) != 0)
		return 1;

	/* Succeeded: the sum fits. */
	return 0;
}

/* Tells whether a signed difference leaves the width. */
static int
signed_sub_overflows(
	uint64_t left,
	uint64_t right,
	unsigned width)
{
	uint64_t wrapped;

	/* The difference, brought back into the width. */
	wrapped = zc_int_wrap(left - right, width, 1);

	/* Operands of one sign cannot overflow when subtracted. */
	if (((left ^ right) & NUM_SIGN_BIT) == 0)
		return 0;

	/* Operands of different signs overflowed when the result left the sign of the minuend. */
	if (((left ^ wrapped) & NUM_SIGN_BIT) != 0)
		return 1;

	/* Succeeded: the difference fits. */
	return 0;
}

/* Tells whether a signed product leaves the width. */
static int
signed_mul_overflows(
	uint64_t left,
	uint64_t right,
	unsigned width)
{
	uint64_t high;
	uint64_t low;
	uint64_t limit;
	int negative;

	/* The full product of the magnitudes (the smallest value's magnitude is 2^63, which unsigned holds). */
	unsigned_mul_128(magnitude(left), magnitude(right), &high, &low);

	/* A product that needs more than 64 bits of magnitude is out of every width. */
	if (high != 0)
		return 1;

	/* The largest magnitude the width holds: 2^(w-1) when negative, 2^(w-1) - 1 when not. */
	negative = 0;
	if (((left ^ right) & NUM_SIGN_BIT) != 0)
		negative = 1;
	limit = (uint64_t)1 << (width - 1);
	if (!negative)
		limit = limit - 1;

	/* A magnitude above the limit overflowed. */
	if (low > limit)
		return 1;

	/* Succeeded: the product fits. */
	return 0;
}

/* Full product by 32-bit halves. */
static void
unsigned_mul_128(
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
	left_low = left & NUM_LOW_HALF;
	left_high = left >> 32;
	right_low = right & NUM_LOW_HALF;
	right_high = right >> 32;

	/* The four partial products, each below 2^64. */
	low_low = left_low * right_low;
	low_high = left_low * right_high;
	high_low = left_high * right_low;
	high_high = left_high * right_high;

	/* The column at bit 32: three terms below 2^32, so the sum is below 2^34. */
	middle = (low_low >> 32) + (low_high & NUM_LOW_HALF) + (high_low & NUM_LOW_HALF);

	/* Assembles the two halves of the product. */
	*low = (low_low & NUM_LOW_HALF) | (middle << 32);
	*high = high_high + (low_high >> 32) + (high_low >> 32) + (middle >> 32);
}

/* 0..15, or -1. */
static int
digit_value(
	int character)
{
	/* A decimal digit. */
	if (character >= '0' && character <= '9')
		return character - '0';

	/* A lower-case hexadecimal digit. */
	if (character >= 'a' && character <= 'f')
		return character - 'a' + 10;

	/* An upper-case hexadecimal digit. */
	if (character >= 'A' && character <= 'F')
		return character - 'A' + 10;

	/* Not a digit of any base. */
	return -1;
}

/* Returns the absolute value of a sign-extended value, as an unsigned number. */
static uint64_t
magnitude(
	uint64_t value)
{
	/* A negative value (sign bit set) is negated; the most negative one becomes 2^63. */
	if ((value & NUM_SIGN_BIT) != 0)
		return (uint64_t)0 - value;

	/* Succeeded: a nonnegative value is its own magnitude. */
	return value;
}

/* Computes a division or a remainder; the operands are wrapped. */
static enum zc_int_status
int_divide(
	enum zc_int_op op,
	uint64_t left,
	uint64_t right,
	unsigned width,
	int is_signed,
	uint64_t *value)
{
	uint64_t quotient;
	uint64_t remainder;
	uint64_t smallest;
	int signs_differ;
	int left_negative;

	/* A zero divisor is undefined; the result is 0. */
	if (right == 0) {
		*value = 0;
		return ZC_INT_DIVIDE_BY_ZERO;
	}

	/* Unsigned operands divide directly. */
	if (!is_signed) {
		quotient = left / right;
		remainder = left % right;
		if (op == ZC_INT_DIV)
			*value = quotient;
		else
			*value = remainder;
		return ZC_INT_OK;
	}

	/* The most negative value over -1 does not fit: its quotient is the value itself (wrapped), its remainder 0. */
	smallest = zc_int_wrap((uint64_t)1 << (width - 1), width, 1);
	if (left == smallest && right == ~(uint64_t)0) {
		if (op == ZC_INT_DIV)
			*value = smallest;
		else
			*value = 0;
		return ZC_INT_OVERFLOW;
	}

	/* Divides the magnitudes, then gives the quotient the sign of the exact quotient and the remainder the dividend's. */
	quotient = magnitude(left) / magnitude(right);
	remainder = magnitude(left) % magnitude(right);
	signs_differ = ((left ^ right) & NUM_SIGN_BIT) != 0;
	left_negative = (left & NUM_SIGN_BIT) != 0;
	if (signs_differ)
		quotient = (uint64_t)0 - quotient;
	if (left_negative)
		remainder = (uint64_t)0 - remainder;

	/* Brings the chosen result back into the width. */
	if (op == ZC_INT_DIV)
		*value = zc_int_wrap(quotient, width, 1);
	else
		*value = zc_int_wrap(remainder, width, 1);

	/* Succeeded: the division is defined. */
	return ZC_INT_OK;
}

/* Computes a left or right shift; the operands are wrapped. */
static enum zc_int_status
int_shift(
	enum zc_int_op op,
	uint64_t left,
	uint64_t right,
	unsigned width,
	int is_signed,
	uint64_t *value)
{
	uint64_t shifted;

	/* A count the width or more (a negative count reads as a huge unsigned one) is undefined; the result is 0. */
	if (right >= (uint64_t)width) {
		*value = 0;
		return ZC_INT_BAD_SHIFT;
	}

	/* A left shift moves the bits up and the width drops what overflows. */
	if (op == ZC_INT_SHL) {
		shifted = left << right;
		*value = zc_int_wrap(shifted, width, is_signed);
		return ZC_INT_OK;
	}

	/* A right shift of a negative signed value is arithmetic: ones come in from the top. */
	if (is_signed && (left & NUM_SIGN_BIT) != 0)
		shifted = ~((~left) >> right);
	else
		shifted = left >> right;
	*value = zc_int_wrap(shifted, width, is_signed);

	/* Succeeded: the shift is defined. */
	return ZC_INT_OK;
}

/* Builds a 128-bit value from its two halves. */
static struct zc_int128
wide_make(
	uint64_t high,
	uint64_t low)
{
	struct zc_int128 value;

	/* Fills both halves. */
	value.low = low;
	value.high = high;

	/* Succeeded: the assembled value. */
	return value;
}

/* Extends a 64-bit value to 128 bits: the high half is ones for a negative value and zeros otherwise. */
static struct zc_int128
wide_extend(
	uint64_t low,
	int negative)
{
	/* A negative value fills the high half with ones. */
	if (negative)
		return wide_make(~(uint64_t)0, low);

	/* Succeeded: a nonnegative value has a zero high half. */
	return wide_make(0, low);
}

/* Tells whether a 128-bit value is zero. */
static int
wide_is_zero(
	struct zc_int128 value)
{
	/* Both halves must be zero. */
	if (value.low != 0)
		return 0;

	if (value.high != 0)
		return 0;

	/* Succeeded: the value is zero. */
	return 1;
}

/* Tells whether the sign bit of a 128-bit value is set. */
static int
wide_is_negative(
	struct zc_int128 value)
{
	/* The sign bit is the top bit of the high half. */
	if ((value.high & NUM_SIGN_BIT) != 0)
		return 1;

	/* Succeeded: the sign bit is clear. */
	return 0;
}

/* Compares two 128-bit values as unsigned: -1, 0 or 1. */
static int
wide_compare_unsigned(
	struct zc_int128 left,
	struct zc_int128 right)
{
	/* The high halves decide unless they are equal. */
	if (left.high < right.high)
		return -1;
	if (left.high > right.high)
		return 1;

	/* Equal high halves are decided by the low halves. */
	if (left.low < right.low)
		return -1;
	if (left.low > right.low)
		return 1;

	/* Succeeded: the values are equal. */
	return 0;
}

/* Adds two 128-bit values modulo 2^128. */
static struct zc_int128
wide_add(
	struct zc_int128 left,
	struct zc_int128 right)
{
	struct zc_int128 sum;

	/* The low halves add first; a sum below an addend wrapped and carries into the high half. */
	sum.low = left.low + right.low;
	sum.high = left.high + right.high;
	if (sum.low < left.low)
		sum.high = sum.high + 1;

	/* Succeeded: the sum. */
	return sum;
}

/* Subtracts two 128-bit values modulo 2^128. */
static struct zc_int128
wide_sub(
	struct zc_int128 left,
	struct zc_int128 right)
{
	struct zc_int128 difference;

	/* The low halves subtract first; a minuend below the subtrahend borrows from the high half. */
	difference.low = left.low - right.low;
	difference.high = left.high - right.high;
	if (left.low < right.low)
		difference.high = difference.high - 1;

	/* Succeeded: the difference. */
	return difference;
}

/* Negates a 128-bit value modulo 2^128. */
static struct zc_int128
wide_negate(
	struct zc_int128 value)
{
	/* Zero minus the value. */
	return wide_sub(wide_make(0, 0), value);
}

/* Returns the absolute value of a sign-extended 128-bit value, as an unsigned number. */
static struct zc_int128
wide_magnitude(
	struct zc_int128 value)
{
	/* A negative value is negated; the most negative one becomes 2^127. */
	if (wide_is_negative(value))
		return wide_negate(value);

	/* Succeeded: a nonnegative value is its own magnitude. */
	return value;
}

/* Shifts a 128-bit value left by a count of 0 to 127. */
static struct zc_int128
wide_shift_left(
	struct zc_int128 value,
	unsigned count)
{
	struct zc_int128 shifted;

	/* A count of 0 leaves the value alone, which a 64-bit shift of 64 could not. */
	if (count == 0)
		return value;

	/* A count of 64 or more moves the low half into the high half. */
	if (count >= 64) {
		shifted.high = value.low << (count - 64);
		shifted.low = 0;
		return shifted;
	}

	/* A smaller count moves the top bits of the low half into the high half. */
	shifted.high = (value.high << count) | (value.low >> (64 - count));
	shifted.low = value.low << count;

	/* Succeeded: the shifted value. */
	return shifted;
}

/* Shifts a 128-bit value right by a count of 0 to 127, filling with zeros. */
static struct zc_int128
wide_shift_right(
	struct zc_int128 value,
	unsigned count)
{
	struct zc_int128 shifted;

	/* A count of 0 leaves the value alone. */
	if (count == 0)
		return value;

	/* A count of 64 or more moves the high half into the low half. */
	if (count >= 64) {
		shifted.low = value.high >> (count - 64);
		shifted.high = 0;
		return shifted;
	}

	/* A smaller count moves the bottom bits of the high half into the low half. */
	shifted.low = (value.low >> count) | (value.high << (64 - count));
	shifted.high = value.high >> count;

	/* Succeeded: the shifted value. */
	return shifted;
}

/* Multiplies two unsigned 128-bit values into the full 256-bit product (high 128 bits and low 128 bits). */
static void
wide_multiply(
	struct zc_int128 left,
	struct zc_int128 right,
	struct zc_int128 *product_high,
	struct zc_int128 *product_low)
{
	uint64_t left_limb[4];
	uint64_t right_limb[4];
	uint64_t column[8];
	uint64_t term;
	uint64_t carry;
	unsigned left_index;
	unsigned right_index;

	/* Splits both factors into four 32-bit limbs, least significant first. */
	left_limb[0] = left.low & NUM_LOW_HALF;
	left_limb[1] = left.low >> 32;
	left_limb[2] = left.high & NUM_LOW_HALF;
	left_limb[3] = left.high >> 32;
	right_limb[0] = right.low & NUM_LOW_HALF;
	right_limb[1] = right.low >> 32;
	right_limb[2] = right.high & NUM_LOW_HALF;
	right_limb[3] = right.high >> 32;

	/* Clears the eight limbs of the product. */
	for (left_index = 0; left_index < 8; left_index++)
		column[left_index] = 0;

	/* Adds each row of partial products; a term is at most 2^64 - 1, so it cannot overflow. */
	for (left_index = 0; left_index < 4; left_index++) {
		carry = 0;
		for (right_index = 0; right_index < 4; right_index++) {
			term = left_limb[left_index] * right_limb[right_index] + column[left_index + right_index] + carry;
			column[left_index + right_index] = term & NUM_LOW_HALF;
			carry = term >> 32;
		}

		column[left_index + 4] = carry;
	}

	/* Assembles the two 128-bit halves of the product from the limbs. */
	*product_low = wide_make((column[3] << 32) | column[2], (column[1] << 32) | column[0]);
	*product_high = wide_make((column[7] << 32) | column[6], (column[5] << 32) | column[4]);
}

/* Divides two unsigned 128-bit values by shifting and subtracting; the divisor is not zero. */
static void
wide_divide_unsigned(
	struct zc_int128 left,
	struct zc_int128 right,
	struct zc_int128 *quotient,
	struct zc_int128 *remainder)
{
	struct zc_int128 rest;
	struct zc_int128 quotient_bits;
	int bit;
	int top_bit_set;

	/* Brings the dividend's bits into the remainder from the top, one at a time. */
	rest = wide_make(0, 0);
	quotient_bits = wide_make(0, 0);
	for (bit = 127; bit >= 0; bit--) {
		/* The remainder may need a 129th bit, which the shift would drop. */
		top_bit_set = wide_is_negative(rest);
		rest = wide_shift_left(rest, 1);
		if (bit >= 64)
			rest.low = rest.low | ((left.high >> (bit - 64)) & 1);
		else
			rest.low = rest.low | ((left.low >> bit) & 1);

		/* Subtracts the divisor when the remainder reaches it, and records a quotient bit of 1. */
		if (top_bit_set || wide_compare_unsigned(rest, right) >= 0) {
			rest = wide_sub(rest, right);
			if (bit >= 64)
				quotient_bits.high = quotient_bits.high | ((uint64_t)1 << (bit - 64));
			else
				quotient_bits.low = quotient_bits.low | ((uint64_t)1 << bit);
		}
	}

	/* Publishes the quotient and the remainder. */
	*quotient = quotient_bits;
	*remainder = rest;
}

/* Returns the largest magnitude a signed value of width bits holds: 2^(width-1) when negative, 2^(width-1) - 1 when not. */
static struct zc_int128
wide_limit(
	unsigned width,
	int negative)
{
	struct zc_int128 limit;

	/* 2^(width-1), built by shifting a one. */
	limit = wide_shift_left(wide_make(0, 1), width - 1);

	/* The nonnegative side stops one short of it. */
	if (!negative)
		limit = wide_sub(limit, wide_make(0, 1));

	/* Succeeded: the limit. */
	return limit;
}

/* Tells whether a signed sum leaves the width (the operands are wrapped at width). */
static int
wide_signed_add_overflows(
	struct zc_int128 left,
	struct zc_int128 right,
	unsigned width)
{
	struct zc_int128 sum;
	struct zc_int128 wrapped;
	int left_negative;
	int right_negative;
	int sum_negative;

	/* The sum at 128 bits, and the same sum brought back into the width. */
	sum = wide_add(left, right);
	wrapped = sum;
	zc_int128_wrap(&wrapped, width, 1);

	/* A width below 128 cannot overflow the 128-bit sum, so a change by the wrap is the overflow. */
	if (width < 128) {
		if (wrapped.low != sum.low || wrapped.high != sum.high)
			return 1;

		return 0;
	}

	/* At 128 bits, operands of different signs cannot overflow. */
	left_negative = wide_is_negative(left);
	right_negative = wide_is_negative(right);
	if (left_negative != right_negative)
		return 0;

	/* Two operands of one sign overflowed when the sum has the other sign. */
	sum_negative = wide_is_negative(sum);
	if (sum_negative != left_negative)
		return 1;

	/* Succeeded: the sum fits. */
	return 0;
}

/* Tells whether a signed difference leaves the width (the operands are wrapped at width). */
static int
wide_signed_sub_overflows(
	struct zc_int128 left,
	struct zc_int128 right,
	unsigned width)
{
	struct zc_int128 difference;
	struct zc_int128 wrapped;
	int left_negative;
	int right_negative;
	int difference_negative;

	/* The difference at 128 bits, and the same difference brought back into the width. */
	difference = wide_sub(left, right);
	wrapped = difference;
	zc_int128_wrap(&wrapped, width, 1);

	/* A width below 128 cannot overflow the 128-bit difference, so a change by the wrap is the overflow. */
	if (width < 128) {
		if (wrapped.low != difference.low || wrapped.high != difference.high)
			return 1;

		return 0;
	}

	/* At 128 bits, operands of one sign cannot overflow when subtracted. */
	left_negative = wide_is_negative(left);
	right_negative = wide_is_negative(right);
	if (left_negative == right_negative)
		return 0;

	/* Operands of different signs overflowed when the result left the sign of the minuend. */
	difference_negative = wide_is_negative(difference);
	if (difference_negative != left_negative)
		return 1;

	/* Succeeded: the difference fits. */
	return 0;
}

/* Tells whether a signed product leaves the width (the operands are wrapped at width). */
static int
wide_signed_mul_overflows(
	struct zc_int128 left,
	struct zc_int128 right,
	unsigned width)
{
	struct zc_int128 high_part;
	struct zc_int128 low_part;
	struct zc_int128 limit;
	int negative;

	/* The full product of the magnitudes (the smallest value's magnitude is 2^127, which unsigned holds). */
	wide_multiply(wide_magnitude(left), wide_magnitude(right), &high_part, &low_part);

	/* A product that needs more than 128 bits of magnitude is out of every width. */
	if (!wide_is_zero(high_part))
		return 1;

	/* The largest magnitude the width holds depends on the sign of the product. */
	negative = 0;
	if (wide_is_negative(left) != wide_is_negative(right))
		negative = 1;
	limit = wide_limit(width, negative);

	/* A magnitude above the limit overflowed. */
	if (wide_compare_unsigned(low_part, limit) > 0)
		return 1;

	/* Succeeded: the product fits. */
	return 0;
}

/* Computes a division or a remainder; the operands are wrapped. */
static enum zc_int_status
wide_divide(
	enum zc_int_op op,
	struct zc_int128 left,
	struct zc_int128 right,
	unsigned width,
	int is_signed,
	struct zc_int128 *value)
{
	struct zc_int128 quotient;
	struct zc_int128 remainder;
	struct zc_int128 smallest;
	struct zc_int128 minus_one;
	int signs_differ;
	int left_negative;

	/* A zero divisor is undefined; the result is 0. */
	if (wide_is_zero(right)) {
		*value = wide_make(0, 0);
		return ZC_INT_DIVIDE_BY_ZERO;
	}

	/* Unsigned operands divide directly. */
	if (!is_signed) {
		wide_divide_unsigned(left, right, &quotient, &remainder);
		if (op == ZC_INT_DIV)
			*value = quotient;
		else
			*value = remainder;
		return ZC_INT_OK;
	}

	/* The most negative value over -1 does not fit: its quotient is the value itself (wrapped), its remainder 0. */
	smallest = wide_shift_left(wide_make(0, 1), width - 1);
	zc_int128_wrap(&smallest, width, 1);
	minus_one = wide_make(~(uint64_t)0, ~(uint64_t)0);
	if (wide_compare_unsigned(left, smallest) == 0 && wide_compare_unsigned(right, minus_one) == 0) {
		if (op == ZC_INT_DIV)
			*value = smallest;
		else
			*value = wide_make(0, 0);
		return ZC_INT_OVERFLOW;
	}

	/* Divides the magnitudes, then gives the quotient the sign of the exact quotient and the remainder the dividend's. */
	wide_divide_unsigned(wide_magnitude(left), wide_magnitude(right), &quotient, &remainder);
	left_negative = wide_is_negative(left);
	signs_differ = left_negative != wide_is_negative(right);
	if (signs_differ)
		quotient = wide_negate(quotient);
	if (left_negative)
		remainder = wide_negate(remainder);

	/* Brings the chosen result back into the width. */
	if (op == ZC_INT_DIV)
		*value = quotient;
	else
		*value = remainder;
	zc_int128_wrap(value, width, 1);

	/* Succeeded: the division is defined. */
	return ZC_INT_OK;
}

/* Computes a left or right shift; the operands are wrapped. */
static enum zc_int_status
wide_shift(
	enum zc_int_op op,
	struct zc_int128 left,
	struct zc_int128 right,
	unsigned width,
	int is_signed,
	struct zc_int128 *value)
{
	struct zc_int128 shifted;
	struct zc_int128 inverted;
	unsigned count;

	/* A count the width or more (a negative count reads as a huge unsigned one) is undefined; the result is 0. */
	if (right.high != 0 || right.low >= (uint64_t)width) {
		*value = wide_make(0, 0);
		return ZC_INT_BAD_SHIFT;
	}

	/* The count is now below 128. */
	count = (unsigned)right.low;

	/* A left shift moves the bits up and the width drops what overflows. */
	if (op == ZC_INT_SHL) {
		shifted = wide_shift_left(left, count);
		zc_int128_wrap(&shifted, width, is_signed);
		*value = shifted;
		return ZC_INT_OK;
	}

	/* A right shift of a negative signed value is arithmetic: ones come in from the top. */
	if (is_signed && wide_is_negative(left)) {
		inverted = wide_make(~left.high, ~left.low);
		inverted = wide_shift_right(inverted, count);
		shifted = wide_make(~inverted.high, ~inverted.low);
	} else {
		shifted = wide_shift_right(left, count);
	}

	zc_int128_wrap(&shifted, width, is_signed);
	*value = shifted;

	/* Succeeded: the shift is defined. */
	return ZC_INT_OK;
}
