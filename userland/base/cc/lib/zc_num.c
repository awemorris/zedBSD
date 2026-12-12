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
